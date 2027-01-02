/*
 * MIT License, Copyright (c) 2026 TheM14
 *
 * This file is compiled into mpv, so the resulting player is distributed under
 * mpv's own license (LGPL-2.1-or-later, or GPL-2.0-or-later when built with
 * -Dgpl=true).  mpv's license text is in LICENSE-mpv.
 */

/*
 * ad_joc.c — mpv audio decoder for E-AC-3 JOC and AC-4 A-JOC / IMS.
 *
 * Opt in with --ad=joc.  The demuxer hands us E-AC-3 access units; we decode
 * the bed with Dekophony and push each complete audio frame with its
 * matching PCM into dekophony_stream. What comes back is
 * the object-audio rendering (binaural or a speaker layout) as ordinary float
 * PCM, so mpv's resampler, filters, A/V sync and audio output apply unchanged.
 *
 * This is the "native track" integration: no second audio track, no loopback
 * endpoint, correct codec information in the track list.
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>

#include "config.h"

#include "mpv_talloc.h"
#include "osdep/timer.h"

#include "audio/aframe.h"
#include "audio/chmap.h"
#include "audio/format.h"
#include "common/av_common.h"
#include "common/msg.h"
#include "demux/packet.h"
#include "demux/stheader.h"
#include "filters/f_decoder_wrapper.h"
#include "filters/filter_internal.h"
#include "options/m_config.h"
#include "options/options.h"
#include "options/path.h"
#include "osdep/io.h"

#include "common/codecs.h"
#include "common/common.h"

#include "audio/decode/ad_joc.h"
#include "audio/decode/joc_ac4.h"
#include "audio/decode/joc_bed.h"
#include "audio/decode/joc_eac3.h"
#include "audio/decode/joc_layout.h"
#include <dekophony_stream.h>

#define OPT_BASE_STRUCT struct ad_joc_params

const struct m_sub_options ad_joc_conf = {
    .opts = (const m_option_t[]) {
        {"binaural", OPT_BOOL(binaural)},
        {"pcm", OPT_BOOL(pcm)},
        {"dialnorm", OPT_BOOL(dialnorm)},
        {"hrtf", OPT_STRING(hrtf), .flags = M_OPT_FILE},
        {"layout", OPT_STRING(layout), .flags = M_OPT_FILE},
        {"mode", OPT_CHOICE(binaural_mode,
                            {"near", 1}, {"far", 2}, {"mid", 3})},
        {"force-ajoc-mode", OPT_BOOL(force_ajoc_mode)},
        {"rosella-filterbank", OPT_CHOICE(rosella_filterbank,
            {"1", DEKOPHONY_ROSELLA_FILTERBANK_PUBLIC},
            {"public", DEKOPHONY_ROSELLA_FILTERBANK_PUBLIC},
            {"2", DEKOPHONY_ROSELLA_FILTERBANK_CAPTURED},
            {"captured", DEKOPHONY_ROSELLA_FILTERBANK_CAPTURED})},
        {"gain-db", OPT_DOUBLE(gain_db), M_RANGE(-60.0, 12.0)},
        {"int24", OPT_BOOL(int24)},
#if HAVE_JOC_IMS
        {"ims-bands", OPT_INT(ims_bands), M_RANGE(1, 64)},
#endif
        {0}
    },
    .size = sizeof(struct ad_joc_params),
    .defaults = &(const struct ad_joc_params){
        .binaural = true,
        .pcm = false,
        .dialnorm = false,
        .int24 = false,
        .ims_bands = 64,
        .hrtf = "",
        .layout = "7.1",
        .binaural_mode = 3,
        .force_ajoc_mode = false,
        .rosella_filterbank = DEKOPHONY_ROSELLA_FILTERBANK_PUBLIC,
        .gain_db = 0.0,
    },
};

#define PULL_BLOCK 4096

struct priv {
    struct mp_decoder public;
    struct joc_ac4 *ac4;
    struct joc_ac4_options ac4_opts;
    struct joc_ac4_info ac4_info;
    int ac4_skipped;
    struct joc_bed *bed;
    bool dialnorm;
    int joc_config;
    dekophony_stream *stream;
    dekophony_stream_config cfg;
    int out_channels;
    bool pcm;
    AVCodecContext *pcm_avctx;
    AVFrame *pcm_frame;
    AVPacket *pcm_pkt;
    struct SwrContext *swr;
    AVChannelLayout swr_in_layout;
    enum AVSampleFormat swr_in_format;
    int swr_in_rate;
    float *pcm_out;
    size_t pcm_out_cap;
    int pcm_out_channels;
    uint64_t pcm_input_samples;
    bool pcm_draining;
    struct mp_aframe *fmt;
    struct mp_aframe_pool *pool;
    uint8_t *carry;
    int carry_len;
    int carry_cap;
    uint64_t frames_in;      /* audio frames pushed to the renderer */
    uint64_t samples_out;    /* samples handed to mpv */
    uint64_t last_report;    /* heartbeat bookkeeping */
    double last_stall_log;   /* rate limits the "no output" warning */
    double next_pts;
    bool have_pts;
    bool eof;
    bool binaural;
    bool int24;
    enum { PATH_UNDECIDED, PATH_JOC, PATH_NATIVE, PATH_PCM } path;
    struct mp_decoder *native;
    struct mp_codec_params *codec;
    struct mp_frame *probe_packets;
    int num_probe_packets;
    int probe_packet_pos;
    struct mp_frame eof_frame;
    bool eof_pending;
};

static int append(struct priv *p, const uint8_t *data, int len)
{
    if (len <= 0)
        return 0;
    if (p->carry_len + len > p->carry_cap) {
        int cap = p->carry_cap ? p->carry_cap : 65536;
        while (cap < p->carry_len + len)
            cap *= 2;
        p->carry = talloc_realloc(p, p->carry, uint8_t, cap);
        p->carry_cap = cap;
    }
    memcpy(p->carry + p->carry_len, data, len);
    p->carry_len += len;
    return len;
}

static bool push_pcm(struct priv *p, const dekophony_stream_buffer *in);

static bool push_bed(struct priv *p, const uint8_t *data, size_t bytes)
{
    struct joc_bed_frame frame;
    int result = -1;
    if (joc_bed_push(p->bed, data, bytes)) {
        while ((result = joc_bed_next(p->bed, &frame)) > 0) {
            if (frame.warning)
                MP_WARN(p->public.f, "E-AC-3: %s\n", frame.warning);
            dekophony_stream_buffer in = {
                .struct_size = sizeof(in),
                .struct_version = DEKOPHONY_ABI_VERSION,
                .kind = DEKOPHONY_STREAM_IN_EAC3,
                .bytes = frame.bytes,
                .byte_count = (uint32_t)frame.size,
            };
            uint32_t consumed = 0;
            if (dekophony_stream_push(p->stream, &in, NULL, &consumed) != DEKOPHONY_OK ||
                consumed != in.byte_count) {
                MP_ERR(p->public.f, "renderer rejected E-AC-3: %s\n", dekophony_last_error_detail());
                return false;
            }
            dekophony_stream_buffer pcm = {
                .struct_size = sizeof(pcm),
                .struct_version = DEKOPHONY_ABI_VERSION,
                .kind = DEKOPHONY_STREAM_IN_CORE_PCM,
                .channels = frame.channels,
                .sample_rate = 48000,
                .sample_count = DEKOPHONY_FRAME_SAMPLES,
                .pcm = frame.pcm,
            };
            if (!push_pcm(p, &pcm)) {
                MP_ERR(p->public.f, "renderer rejected the bed: %s\n", dekophony_last_error_detail());
                return false;
            }
            p->frames_in++;
        }
    }
    if (result < 0)
        MP_ERR(p->public.f, "native E-AC-3: %s\n", joc_bed_error(p->bed));
    return result == 0;
}

static bool feed(struct priv *p, bool end_of_stream)
{
    if (!p->bed) {
        p->bed = joc_bed_create(p->joc_config, p->dialnorm);
        if (!p->bed) {
            MP_ERR(p->public.f, "cannot create native E-AC-3 decoder\n");
            return false;
        }
        MP_VERBOSE(p->public.f, "bed: native E-AC-3, joc_dmx_config_idx=%d\n", p->joc_config);
        if (p->dialnorm)
            MP_VERBOSE(p->public.f, "bed: Dialnorm target -31 dBFS\n");
    }
    size_t offset = 0;
    while (offset < (size_t)p->carry_len) {
        size_t bytes = joc_eac3_audio_frame_bytes(p->carry, p->carry_len, offset, end_of_stream);
        if (!bytes)
            break;
        if (!push_bed(p, p->carry + offset, bytes))
            return false;
        offset += bytes;
    }
    p->carry_len -= (int)offset;
    if (p->carry_len > 0 && offset)
        memmove(p->carry, p->carry + offset, p->carry_len);
    if (p->carry_len > 65536) {
        MP_ERR(p->public.f, "invalid or oversized E-AC-3 audio frame\n");
        return false;
    }
    return !end_of_stream || push_bed(p, NULL, 0);
}

static float quantize_int24(float v);

static bool emit(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (!p->stream || !mp_pin_in_needs_data(f->ppins[1]))
        return false;

    struct mp_aframe *frame = mp_aframe_new_ref(p->fmt);
    if (!frame)
        return false;
    if (mp_aframe_pool_allocate(p->pool, frame, PULL_BLOCK) < 0) {
        talloc_free(frame);
        return false;
    }
    uint8_t **data = mp_aframe_get_data_rw(frame);
    if (!data) {
        talloc_free(frame);
        return false;
    }

    dekophony_stream_buffer out;
    memset(&out, 0, sizeof(out));
    out.struct_size = sizeof(out);
    out.struct_version = DEKOPHONY_ABI_VERSION;
    out.kind = p->binaural ? DEKOPHONY_STREAM_OUT_BINAURAL : DEKOPHONY_STREAM_OUT_SPEAKER;
    out.channels = (uint32_t)p->out_channels;
    out.sample_rate = 48000;
    out.sample_count = PULL_BLOCK;
    out.out_pcm = (float *)data[0];
    uint32_t produced = 0;
    dekophony_error rc = dekophony_stream_pull(p->stream, &out, &produced);
    if (rc != DEKOPHONY_OK) {
        MP_ERR(f, "renderer pull failed: %s\n", dekophony_last_error_detail());
        talloc_free(frame);
        return false;
    }
    if (produced == 0) {
        const double now = mp_time_sec();
        dekophony_stream_status_info st = { .struct_size = sizeof(st), .struct_version = DEKOPHONY_ABI_VERSION };
        dekophony_stream_status(p->stream, &st);
        /* A frame still waiting in carry is normal: the renderer pulls only
         * what it has already rendered.  Only a dry renderer with nothing in
         * flight means the pipeline actually stopped. */
        if (p->carry_len == 0 && st.buffered_samples == 0 &&
            now - p->last_stall_log > 1.0) {
            p->last_stall_log = now;
            MP_WARN(f, "no output: frames_in=%llu frames_out=%llu samples_out=%llu "
                       "buffered=%llu carry=%d eof=%d state=%d\n",
                    (unsigned long long)st.frames_in,
                    (unsigned long long)st.frames_out,
                    (unsigned long long)p->samples_out,
                    (unsigned long long)st.buffered_samples,
                    p->carry_len, p->eof, (int)p->path);
        }
        talloc_free(frame);
        return false;
    }

    /* The renderer's room tail is not part of the file: stop at the sample the
     * last input frame ends on, exactly as the file frontends do. */
    uint64_t total = p->pcm ? p->pcm_input_samples
                            : p->frames_in * DEKOPHONY_FRAME_SAMPLES;
    uint64_t left = (p->samples_out < total) ? total - p->samples_out : 0;
    if ((uint64_t)produced > left)
        produced = (uint32_t)left;
    if (produced == 0) {
        talloc_free(frame);
        return false;
    }
    if (p->int24) {
        float *s = (float *)data[0];
        for (size_t i = 0; i < (size_t)produced * (size_t)p->out_channels; i++)
            s[i] = quantize_int24(s[i]);
    }
    mp_aframe_set_size(frame, (int)produced);
    mp_aframe_set_pts(frame, p->next_pts);
    p->next_pts += (double)produced / 48000.0;
    p->samples_out += produced;
    if (p->frames_in != p->last_report && p->frames_in % 128 == 0) {
        p->last_report = p->frames_in;
        dekophony_stream_status_info st = { .struct_size = sizeof(st), .struct_version = DEKOPHONY_ABI_VERSION };
        dekophony_stream_status(p->stream, &st);
        MP_VERBOSE(f, "frames_in=%llu samples_out=%llu buffered=%llu\n",
                   (unsigned long long)p->frames_in,
                   (unsigned long long)p->samples_out,
                   (unsigned long long)st.buffered_samples);
    }
    mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_AUDIO, frame));
    return true;
}

static void clear_probe_packets(struct priv *p)
{
    for (int i = p->probe_packet_pos; i < p->num_probe_packets; i++)
        mp_frame_unref(&p->probe_packets[i]);
    p->num_probe_packets = 0;
    p->probe_packet_pos = 0;
}

/* The track is not JOC: hand it to mpv's normal E-AC-3 decoder and replay the
 * packets that were kept while classifying, so the track still plays (and a
 * seek that happened first is transparent). */
static bool switch_to_native(struct mp_filter *f, struct priv *p)
{
    if (p->native)
        return true;

    struct mp_decoder_list *all = talloc_zero(NULL, struct mp_decoder_list);
    ad_lavc.add_decoders(all);
    struct mp_decoder_list *sel =
        mp_select_decoders(f->log, all, p->codec->codec, NULL);
    talloc_free(all);
    for (int i = 0; i < sel->num_entries && !p->native; i++)
        p->native = ad_lavc.create(f, p->codec, sel->entries[i].decoder);
    talloc_free(sel);
    if (!p->native) {
        MP_ERR(f, "no native E-AC-3 decoder to fall back to\n");
        return false;
    }

    MP_WARN(f, "this E-AC-3 stream carries no JOC metadata; decoding it with "
               "the default decoder instead\n");
    if (p->stream) {
        dekophony_stream_destroy(p->stream);
        p->stream = NULL;
    }
    p->path = PATH_NATIVE;
    return true;
}

/* Host mode: pump the native child — packets in, decoded frames out. */
static void process_host(struct mp_filter *f, struct priv *p)
{
    if (!switch_to_native(f, p)) {
        mp_filter_internal_mark_failed(f);
        return;
    }

    struct mp_pin *child_in = p->native->f->pins[0];
    struct mp_pin *child_out = p->native->f->pins[1];

    if (mp_pin_can_transfer_data(f->ppins[1], child_out)) {
        struct mp_frame frame = mp_pin_out_read(child_out);
        mp_pin_in_write(f->ppins[1], frame);
    }
    if (p->probe_packet_pos < p->num_probe_packets &&
        mp_pin_in_needs_data(child_in)) {
        struct mp_frame frame = p->probe_packets[p->probe_packet_pos];
        p->probe_packets[p->probe_packet_pos++] = MP_NO_FRAME;
        mp_pin_in_write(child_in, frame);
        if (p->probe_packet_pos == p->num_probe_packets) {
            p->num_probe_packets = 0;
            p->probe_packet_pos = 0;
        }
    } else if (p->eof_pending) {
        // The child can accept only one frame per request. Preserve EOF until
        // every retained probe packet has actually crossed the input pin.
        if (p->probe_packet_pos == p->num_probe_packets && mp_pin_in_needs_data(child_in)) {
            mp_pin_in_write(child_in, p->eof_frame);
            p->eof_frame = MP_NO_FRAME;
            p->eof_pending = false;
        }
    } else if (mp_pin_can_transfer_data(child_in, f->ppins[0])) {
        struct mp_frame frame = mp_pin_out_read(f->ppins[0]);
        mp_pin_in_write(child_in, frame);
    }
}

/* True when the renderer accepted these frames as JOC. A stream without any
 * EMDF metadata never produces output and counts every frame as missing. */
/* Probe compressed bytes before opening a decoder. Until the first JOC
 * payload, retain the original packets so ad_lavc can replay them unchanged. */
static bool select_joc(struct priv *p)
{
    p->joc_config = joc_eac3_config(p->carry, p->carry_len, dekophony_parse_eac3_frame);
    if (p->joc_config < 0)
        return false;
    p->path = PATH_JOC;
    clear_probe_packets(p);
    return true;
}

static bool push_pcm(struct priv *p, const dekophony_stream_buffer *in)
{
    uint32_t consumed = 0;
    return dekophony_stream_push(p->stream, in, &consumed, NULL) == DEKOPHONY_OK &&
           consumed == in->sample_count;
}

/* Feed one decoded PCM frame into the kernel's fixed-layout input.  mpv can
 * hand us any sample rate/format/channel count; the renderer needs interleaved
 * float32 at 48 kHz and one of 2/6/8 channels, so libswresample owns that
 * conversion.  Mono and the uncommon 3/4/5-channel layouts are folded to
 * stereo here; the kernel itself only accepts the three layouts it defines. */
static bool pcm_emit_frame(struct priv *p, AVFrame *frame)
{
    if (frame->nb_samples <= 0 || frame->ch_layout.nb_channels <= 0)
        return true;

    /* A seek can start with an undecodable packet. Anchor the rendered audio
     * to the first decoded frame, not to the packet that had to be dropped. */
    double pts = mp_pts_from_av(frame->pts, &p->pcm_avctx->pkt_timebase);
    if (!p->swr && pts != MP_NOPTS_VALUE) {
        p->next_pts = pts;
        p->have_pts = true;
    }

    int out_channels = frame->ch_layout.nb_channels;
    if (out_channels != 2 && out_channels != 6 && out_channels != 8)
        out_channels = 2;

    if (!p->swr || p->swr_in_format != frame->format ||
        p->swr_in_rate != frame->sample_rate ||
        av_channel_layout_compare(&p->swr_in_layout, &frame->ch_layout) != 0) {
        swr_free(&p->swr);
        av_channel_layout_uninit(&p->swr_in_layout);
        AVChannelLayout out_layout;
        av_channel_layout_default(&out_layout, out_channels);
        if (swr_alloc_set_opts2(&p->swr, &out_layout, AV_SAMPLE_FMT_FLT, 48000,
                                &frame->ch_layout, frame->format,
                                frame->sample_rate, 0, NULL) < 0 ||
            swr_init(p->swr) < 0) {
            MP_ERR(p->public.f, "cannot create the PCM resampler\n");
            av_channel_layout_uninit(&out_layout);
            swr_free(&p->swr);
            return false;
        }
        av_channel_layout_uninit(&out_layout);
        av_channel_layout_copy(&p->swr_in_layout, &frame->ch_layout);
        p->swr_in_format = frame->format;
        p->swr_in_rate = frame->sample_rate;
        p->pcm_out_channels = out_channels;
    }

    int out_max = swr_get_out_samples(p->swr, frame->nb_samples);
    if (out_max <= 0)
        return true;
    size_t need = (size_t)out_max * (size_t)out_channels;
    if (need > p->pcm_out_cap) {
        p->pcm_out = talloc_realloc(p, p->pcm_out, float, need);
        p->pcm_out_cap = need;
    }
    uint8_t *out_data[1] = {(uint8_t *)p->pcm_out};
    int got = swr_convert(p->swr, out_data, out_max,
                          (const uint8_t **)frame->extended_data,
                          frame->nb_samples);
    if (got < 0) {
        MP_ERR(p->public.f, "PCM resampling failed\n");
        return false;
    }
    int offset = 0;
    while (offset < got) {
        int count = got - offset;
        if (count > DEKOPHONY_FRAME_SAMPLES)
            count = DEKOPHONY_FRAME_SAMPLES;
        dekophony_stream_buffer in;
        memset(&in, 0, sizeof(in));
        in.struct_size = sizeof(in);
        in.struct_version = DEKOPHONY_ABI_VERSION;
        in.kind = DEKOPHONY_STREAM_IN_PCM_LAYOUT;
        in.channels = (uint32_t)out_channels;
        in.sample_rate = 48000;
        in.sample_count = (uint32_t)count;
        in.pcm = p->pcm_out + (size_t)offset * (size_t)out_channels;
        if (!push_pcm(p, &in)) {
            MP_ERR(p->public.f, "renderer refused PCM: %s\n",
                   dekophony_last_error_detail());
            return false;
        }
        p->pcm_input_samples += (uint64_t)count;
        offset += count;
    }
    return true;
}

static bool pcm_receive_frames(struct priv *p)
{
    int ret;
    while ((ret = avcodec_receive_frame(p->pcm_avctx, p->pcm_frame)) == 0) {
        bool ok = pcm_emit_frame(p, p->pcm_frame);
        av_frame_unref(p->pcm_frame);
        if (!ok)
            return false;
    }
    if (ret != AVERROR(EAGAIN) && ret != AVERROR_EOF)
        MP_WARN(p->public.f, "Error decoding PCM audio: %s\n", av_err2str(ret));
    return true;
}

static bool pcm_flush_decoder(struct priv *p)
{
    if (!p->pcm_avctx)
        return true;
    avcodec_send_packet(p->pcm_avctx, NULL);
    if (!pcm_receive_frames(p))
        return false;
    if (p->swr) {
        int out_max = swr_get_out_samples(p->swr, 0);
        if (out_max > 0) {
            size_t need = (size_t)out_max * (size_t)p->pcm_out_channels;
            if (need > p->pcm_out_cap) {
                p->pcm_out = talloc_realloc(p, p->pcm_out, float, need);
                p->pcm_out_cap = need;
            }
            uint8_t *out_data[1] = {(uint8_t *)p->pcm_out};
            int got = swr_convert(p->swr, out_data, out_max, NULL, 0);
            int offset = 0;
            while (got > 0 && offset < got) {
                int count = got - offset;
                if (count > DEKOPHONY_FRAME_SAMPLES)
                    count = DEKOPHONY_FRAME_SAMPLES;
                dekophony_stream_buffer in;
                memset(&in, 0, sizeof(in));
                in.struct_size = sizeof(in);
                in.struct_version = DEKOPHONY_ABI_VERSION;
                in.kind = DEKOPHONY_STREAM_IN_PCM_LAYOUT;
                in.channels = (uint32_t)p->pcm_out_channels;
                in.sample_rate = 48000;
                in.sample_count = (uint32_t)count;
                in.pcm = p->pcm_out + (size_t)offset * p->pcm_out_channels;
                if (!push_pcm(p, &in))
                    return false;
                p->pcm_input_samples += (uint64_t)count;
                offset += count;
            }
        }
    }
    return true;
}

static void process_pcm(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (!mp_pin_in_needs_data(f->ppins[1]))
        return;

    if (p->pcm_draining) {
        // Dekophony finalizes the partial PCM frame and drains buffered input
        // in flush(). Feeding extra silence changes the source timeline.
        p->pcm_draining = false;
        if (dekophony_stream_flush(p->stream) != DEKOPHONY_OK) {
            MP_ERR(f, "PCM renderer flush failed: %s\n", dekophony_last_error_detail());
            mp_filter_internal_mark_failed(f);
            return;
        }
    }

    if (p->eof_pending) {
        if (emit(f))
            return;
        struct mp_frame eof = p->eof_frame;
        p->eof_pending = false;
        p->eof_frame = MP_NO_FRAME;
        mp_pin_in_write(f->ppins[1], eof);
        return;
    }

    struct mp_frame in = mp_pin_out_read(f->ppins[0]);
    if (in.type == MP_FRAME_EOF) {
        if (!p->eof) {
            p->eof = true;
            if (!pcm_flush_decoder(p)) {
                MP_ERR(f, "PCM decoder flush failed\n");
                mp_filter_internal_mark_failed(f);
                return;
            }
            p->pcm_draining = true;
        }
        p->eof_frame = in;
        p->eof_pending = true;
        /* Reading EOF does not schedule us again.  No further input will
         * arrive, so explicitly resume the drain with output still requested. */
        mp_filter_internal_mark_progress(f);
        return;
    }
    if (in.type != MP_FRAME_PACKET) {
        if (in.type)
            MP_ERR(f, "unexpected frame type\n");
        return;
    }

    struct demux_packet *pkt = in.data;
    if (!p->have_pts && pkt->pts != MP_NOPTS_VALUE) {
        p->next_pts = pkt->pts;
        p->have_pts = true;
    }
    av_packet_unref(p->pcm_pkt);
    if (av_new_packet(p->pcm_pkt, pkt->len) < 0) {
        talloc_free(pkt);
        mp_filter_internal_mark_failed(f);
        return;
    }
    memcpy(p->pcm_pkt->data, pkt->buffer, pkt->len);
    p->pcm_pkt->pts = mp_pts_to_av(pkt->pts, &p->pcm_avctx->pkt_timebase);
    p->pcm_pkt->dts = mp_pts_to_av(pkt->dts, &p->pcm_avctx->pkt_timebase);

    int ret = avcodec_send_packet(p->pcm_avctx, p->pcm_pkt);
    av_packet_unref(p->pcm_pkt);
    if (ret == AVERROR(EAGAIN)) {
        // Drain buffered frames and retry the packet that was not accepted.
        mp_pin_out_unread(f->ppins[0], in);
    } else {
        talloc_free(pkt);
        /* Like ad_lavc, skip undecodable packets and keep feeding the decoder.
         * DTS-HD seeks can briefly lack the core needed by a residual frame. */
        if (ret < 0)
            MP_WARN(f, "Error decoding PCM audio: %s\n", av_err2str(ret));
    }
    if (!pcm_receive_frames(p)) {
        MP_ERR(f, "PCM decode failed\n");
        mp_filter_internal_mark_failed(f);
        return;
    }
    if (emit(f))
        return;
    mp_filter_internal_mark_progress(f);
}

static bool ac4_cancelled(void *ctx)
{
    struct mp_codec_params *codec = ctx;
    return atomic_load(&codec->joc_ac4_abort);
}

static bool configure_ac4_output(struct mp_filter *da);

static void fail_ac4(struct mp_filter *f)
{
    // The async decoder queue needs a terminal frame to wake the player
    // even when the first packet failed and no audio format was negotiated.
    struct priv *p = f->priv;
    p->eof = true;
    mp_filter_internal_mark_failed(f);
    mp_pin_in_write(f->ppins[1], MP_EOF_FRAME);
}

// A file read always produces a frame. A packet decoder may need more
// packets, or hold several output frames from a single Rosella block.
static bool emit_ac4(struct mp_filter *f, int frames)
{
    struct priv *p = f->priv;
    struct mp_aframe *frame = mp_aframe_new_ref(p->fmt);
    if (!frame || mp_aframe_pool_allocate(p->pool, frame, frames) < 0)
        goto fail;
    uint8_t **data = mp_aframe_get_data_rw(frame);
    if (!data || !data[0])
        goto fail;
    struct joc_ac4_error err = {0};
    float *samples = (float *)data[0];
    int count = joc_ac4_read(p->ac4, p->samples_out, samples, frames, ac4_cancelled, p->codec, &err);
    if (count == JOC_AC4_CANCELLED) {
        talloc_free(frame);
        return true; // A reset or teardown is already waiting for this worker.
    }
    if (!count && p->codec->joc_ac4_packets) {
        talloc_free(frame);
        return false;
    }
    if (count <= 0) {
        MP_ERR(f, "AC-4: %s\n", err.message);
        goto fail;
    }
    if (p->int24) {
        for (int i = 0; i < p->out_channels * count; i++)
            samples[i] = quantize_int24(samples[i]);
    }
    double pts = (double)p->samples_out / 48000;
    if (p->codec->joc_ac4_packets)
        pts += p->next_pts;
    p->samples_out += count;
    mp_aframe_set_size(frame, count);
    mp_aframe_set_pts(frame, pts);
    if (p->codec->joc_ac4_packets) {
        // lavf exposes MP4 edits as negative pre-roll and a presentation
        // duration. Decode the pre-roll but keep it off the output timeline.
        double end = p->codec->duration;
        if (end > 0 && end - pts < count / 48000.0)
            mp_aframe_set_size(frame, llround(MPMAX(0.0, end - pts) * 48000));
        if (pts < 0)
            mp_aframe_skip_samples(frame, llround(MPMIN(-pts * 48000, mp_aframe_get_size(frame))));
        if (!mp_aframe_get_size(frame)) {
            talloc_free(frame);
            mp_filter_internal_mark_progress(f);
            return true;
        }
    }
    mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_AUDIO, frame));
    return true;
fail:
    talloc_free(frame);
    fail_ac4(f);
    return true;
}

static void process_ac4_packets(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->have_pts && emit_ac4(f, 2048))
        return;
    if (p->eof_pending) {
        mp_pin_in_write(f->ppins[1], p->eof_frame);
        p->eof_frame = MP_NO_FRAME;
        p->eof_pending = false;
        return;
    }

    struct mp_frame in = mp_pin_out_read(f->ppins[0]);
    struct joc_ac4_error err = {0};
    bool ok;
    if (in.type == MP_FRAME_PACKET) {
        struct demux_packet *pkt = in.data;
        if (!pkt->len) {
            mp_frame_unref(&in);
            mp_filter_internal_mark_progress(f);
            return;
        }
        if (!p->ac4) {
            // The container identifies AC-4, not its presentation. Opening
            // consumes this packet, including any PCM it already produced.
            p->ac4 = joc_ac4_open_packets(pkt->buffer, pkt->len, &p->ac4_opts,
                                          &p->ac4_info, &err);
            ok = p->ac4 != NULL;
            if (ok && !configure_ac4_output(f)) {
                joc_ac4_close(p->ac4);
                p->ac4 = NULL;
                mp_frame_unref(&in);
                fail_ac4(f);
                return;
            }
        } else {
            ok = joc_ac4_feed(p->ac4, pkt->buffer, pkt->len, !p->have_pts, &err);
        }
        double pts = pkt->pts != MP_NOPTS_VALUE ? pkt->pts : pkt->dts;
        // Container sync flags do not guarantee an independent IMS update.
        // Only resync within the seek pre-roll, before accepting any PCM.
        // A retry resets the decoder and uses the new packet's own timestamp.
        if (!ok && err.ims_packet && !p->have_pts && pts > 0 &&
            (p->ac4_skipped + 1) * 2048 < JOC_AC4_PREROLL * 48000) {
            if (!p->ac4_skipped)
                MP_VERBOSE(f, "AC-4 IMS: waiting for independent frame: %s\n", err.message);
            p->ac4_skipped++;
            mp_frame_unref(&in);
            mp_filter_internal_mark_progress(f);
            return;
        }
        if (ok && !p->have_pts) {
            p->next_pts = pts != MP_NOPTS_VALUE && isfinite(pts) ? pts : 0;
            MP_VERBOSE(f, "AC-4 %s: packet input at %.6f s\n",
                       p->ac4_info.ajoc ? "A-JOC" : "IMS", p->next_pts);
            p->have_pts = true;
        }
        mp_frame_unref(&in);
    } else if (in.type == MP_FRAME_EOF && p->have_pts) {
        p->eof_frame = in;
        p->eof_pending = true;
        ok = joc_ac4_feed(p->ac4, NULL, 0, false, &err);
    } else {
        if (in.type)
            mp_pin_in_write(f->ppins[1], in);
        return;
    }
    if (!ok) {
        MP_ERR(f, "AC-4 packet: %s\n", err.message);
        fail_ac4(f);
        return;
    }
    mp_filter_internal_mark_progress(f);
}

/* mpv controls packet flow and supplies the first timestamp after each seek.
 * The file decoder owns the index, presentation edits, delay and pre-roll.
 * Keep it alive across ad_joc_reset(). */
static void process_ac4(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->eof || !mp_pin_in_needs_data(f->ppins[1]))
        return;
    if (p->codec->joc_ac4_packets) {
        process_ac4_packets(f);
        return;
    }
    struct mp_frame in = mp_pin_out_read(f->ppins[0]);
    int frames = 2048;
    if (in.type == MP_FRAME_PACKET) {
        struct demux_packet *pkt = in.data;
        if (!p->have_pts) {
            double pts = pkt->pts != MP_NOPTS_VALUE ? pkt->pts : pkt->dts;
            double end = (double)p->ac4_info.samples / 48000;
            p->samples_out = llround(MPCLAMP(pts, 0.0, end) * 48000);
            p->have_pts = true;
            if (p->ac4_info.ajoc) {
                bool complete;
                int error;
                uint64_t covered = joc_ac4_indexed(p->ac4, &complete, &error);
                MP_VERBOSE(f, "AC-4 A-JOC: start sample %" PRIu64 ", indexed %" PRIu64
                              " samples, complete=%d error=%d\n",
                           p->samples_out, covered, complete, error);
            } else {
                MP_VERBOSE(f, "AC-4 IMS: start sample %" PRIu64 "\n", p->samples_out);
            }
        }
        if (p->ac4_info.ajoc && pkt->duration > 0 && pkt->duration <= 2048.0 / 48000)
            frames = MPMAX(1, (int)llround(pkt->duration * 48000));
        mp_frame_unref(&in);
        if (p->samples_out >= p->ac4_info.samples) {
            mp_filter_internal_mark_progress(f);
            return;
        }
    } else if (in.type == MP_FRAME_EOF && p->ac4_info.ajoc && p->have_pts &&
               p->samples_out < p->ac4_info.samples) {
        // The final container packet may be shortened by an edit.
        mp_pin_out_unread(f->ppins[0], in);
    } else {
        if (in.type)
            mp_pin_in_write(f->ppins[1], in);
        return;
    }
    emit_ac4(f, frames);
}

static void ad_joc_process(struct mp_filter *f)
{
    struct priv *p = f->priv;

    if (p->ac4 || p->codec->joc_ac4_packets) {
        process_ac4(f);
        return;
    }
    if (p->path == PATH_NATIVE) {
        process_host(f, p);
        return;
    }
    if (p->path == PATH_PCM) {
        process_pcm(f);
        return;
    }
    if (!mp_pin_in_needs_data(f->ppins[1]))
        return;

    /* End of stream: the renderer still holds its tail, and the EOF frame is
     * only forwarded once that tail has been handed out.  Draining has to
     * happen before touching the input pin, which stays empty from here on. */
    if (p->eof_pending) {
        if (emit(f))
            return;
        struct mp_frame eof = p->eof_frame;
        p->eof_pending = false;
        p->eof_frame = MP_NO_FRAME;
        mp_pin_in_write(f->ppins[1], eof);
        return;
    }

    struct mp_frame in = mp_pin_out_read(f->ppins[0]);
    if (in.type == MP_FRAME_EOF) {
        if (!p->eof) {
            p->eof = true;
            if (p->path == PATH_UNDECIDED && !select_joc(p)) {
                p->eof_frame = in;
                p->eof_pending = true;
                process_host(f, p);
                return;
            }
            if (!feed(p, true)) {
                mp_filter_internal_mark_failed(f);
                return;
            }
            if (dekophony_stream_flush(p->stream) != DEKOPHONY_OK) {
                MP_ERR(f, "renderer flush failed: %s\n", dekophony_last_error_detail());
                mp_filter_internal_mark_failed(f);
                return;
            }
        }
        p->eof_frame = in;
        p->eof_pending = true;
        if (emit(f))
            return;
        /* Nothing buffered: forward EOF immediately. */
        struct mp_frame eof = p->eof_frame;
        p->eof_pending = false;
        p->eof_frame = MP_NO_FRAME;
        mp_pin_in_write(f->ppins[1], eof);
        return;
    }
    if (in.type != MP_FRAME_PACKET) {
        if (in.type)
            MP_ERR(f, "unexpected frame type\n");
        return;
    }

    struct demux_packet *pkt = in.data;
    if (!p->have_pts && pkt->pts != MP_NOPTS_VALUE) {
        p->next_pts = pkt->pts;
        p->have_pts = true;
    }
    append(p, pkt->buffer, pkt->len);
    if (p->path == PATH_UNDECIDED) {
        MP_TARRAY_APPEND(p, p->probe_packets, p->num_probe_packets, in);
        if (!select_joc(p)) {
            if (p->num_probe_packets == 16)
                process_host(f, p);
            else
                mp_filter_internal_mark_progress(f);
            return;
        }
    } else {
        talloc_free(pkt);
    }
    if (!feed(p, false)) {
        mp_filter_internal_mark_failed(f);
        return;
    }

    if (emit(f))
        return;
    mp_filter_internal_mark_progress(f);
}

static void ad_joc_reset(struct mp_filter *f)
{
    struct priv *p = f->priv;
    clear_probe_packets(p);
    /* mpv restarts the packet stream at the seek target without pre-roll, so
     * the renderer cannot be carried across the discontinuity: whatever it
     * buffered belongs to the old position and would be emitted as if it were
     * the new one.  Restart it instead; the missing history costs a short
     * convergence, the stale tail would be audible for about a second. */
    if (p->stream) {
        dekophony_stream_destroy(p->stream);
        p->stream = NULL;
        if (dekophony_stream_create(&p->cfg, &p->stream) != DEKOPHONY_OK) {
            MP_ERR(f, "cannot restart the renderer after a seek: %s\n",
                   dekophony_last_error_detail());
            p->stream = NULL;
            mp_filter_internal_mark_failed(f);
            return;
        }
    }
    p->frames_in = 0;
    p->ac4_skipped = 0;
    p->samples_out = 0;
    p->pcm_input_samples = 0;
    p->pcm_draining = false;
    joc_bed_destroy(p->bed);
    p->bed = NULL;
    if (p->pcm_avctx) {
        avcodec_flush_buffers(p->pcm_avctx);
        av_frame_unref(p->pcm_frame);
        av_packet_unref(p->pcm_pkt);
    }
    if (p->eof_pending) {
        mp_frame_unref(&p->eof_frame);
        p->eof_pending = false;
    }
    p->eof_frame = MP_NO_FRAME;
    if (p->swr) {
        swr_free(&p->swr);
        av_channel_layout_uninit(&p->swr_in_layout);
        p->swr_in_format = AV_SAMPLE_FMT_NONE;
        p->swr_in_rate = 0;
        p->pcm_out_channels = 0;
    }
    p->carry_len = 0;
    p->have_pts = false;
    p->eof = false;
}

static void ad_joc_destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    joc_ac4_close(p->ac4);
    clear_probe_packets(p);
    talloc_free(p->fmt);
    if (p->eof_pending)
        mp_frame_unref(&p->eof_frame);
    if (p->stream) {
        dekophony_stream_destroy(p->stream);
        p->stream = NULL;
    }
    joc_bed_destroy(p->bed);
    if (p->pcm_avctx)
        avcodec_free_context(&p->pcm_avctx);
    av_frame_free(&p->pcm_frame);
    av_packet_free(&p->pcm_pkt);
    if (p->swr) {
        swr_free(&p->swr);
        av_channel_layout_uninit(&p->swr_in_layout);
    }
}

static const struct mp_filter_info ad_joc_filter = {
    .name = "ad_joc",
    .priv_size = sizeof(struct priv),
    .process = ad_joc_process,
    .reset = ad_joc_reset,
    .destroy = ad_joc_destroy,
};

/* The renderer's int24 rule (the core's wav_writer to_int32):
 * clip, scale by 8388607, truncate toward zero, keep the low 24 bits, and read
 * back the value the host sees: n / 2^23. */
static float quantize_int24(float v)
{
    if (!isfinite(v))
        return 0.0f;
    if (v > 1.0f)
        v = 1.0f;
    else if (v < -1.0f)
        v = -1.0f;
    int32_t scaled = (int32_t)(v * 8388607.0f);
    int32_t written = scaled & 0xFFFFFF;
    if (written & 0x800000)
        written -= 0x1000000;
    return (float)written / 8388608.0f;
}

enum hrtf_kind { HRTF_UNKNOWN, HRTF_ROSELLA };

static bool file_exists(const char *path)
{
    if (!path || !path[0])
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    fclose(fp);
    return true;
}


static bool contains(const void *hay, size_t n, const char *needle)
{
    size_t m = strlen(needle);
    if (n < m)
        return false;
    for (size_t i = 0; i + m <= n; i++) {
        if (memcmp((const unsigned char *)hay + i, needle, m) == 0)
            return true;
    }
    return false;
}

/* Recognize a Rosella personalized headphone model. */
static enum hrtf_kind hrtf_kind_of(const char *path)
{
    if (!path || !path[0])
        return HRTF_UNKNOWN;

    unsigned char head[4096];
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return HRTF_UNKNOWN;
    size_t n = fread(head, 1, sizeof(head), fp);
    fclose(fp);

    for (size_t i = 0; i < n; i++) {
        if (head[i] == ' ' || head[i] == '\t' || head[i] == '\r' || head[i] == '\n')
            continue;
        if (head[i] == '{' && contains(head, n, "\"personalized_hrtf\""))
            return HRTF_ROSELLA;
        break;
    }
    return HRTF_UNKNOWN;
}

static char *exe_dir(void *ta)
{
#ifdef _WIN32
    wchar_t wpath[MP_PATH_MAX];
    DWORD len = GetModuleFileNameW(NULL, wpath, MP_PATH_MAX);
    while (len > 0 && wpath[len - 1] != L'\\' && wpath[len - 1] != L'/')
        len--;
    if (len > 0)
        wpath[len - 1] = 0;
    return mp_to_utf8(ta, wpath);
#else
    return NULL;
#endif
}

/* Explicit --ad-joc-hrtf wins; otherwise look where the standalone renderer
 * looks: HRTF/binaural.personalized_headphone next to
 * mpv.exe, then the same names under the mpv config directory. */
static char *find_hrtf(struct mp_filter *da, struct ad_joc_params *opts)
{
    struct priv *p = da->priv;
    if (opts->hrtf && opts->hrtf[0]) {
        char *path = mp_get_user_path(p, da->global, opts->hrtf);
        if (file_exists(path))
            return path;
        MP_ERR(da, "HRTF file not found: %s\n", path);
        return NULL;
    }

    static const char *const names[] = {
        "HRTF/binaural.personalized_headphone",
        "joc-hrtf/binaural.personalized_headphone",
    };
    char *dir = exe_dir(p);
    for (int i = 0; i < MP_ARRAY_SIZE(names); i++) {
        char *cand = dir ? mp_path_join(p, dir, names[i]) : NULL;
        if (file_exists(cand))
            return cand;
        cand = mp_find_config_file(p, da->global, names[i]);
        if (file_exists(cand))
            return cand;
    }
    return NULL;
}

static void init_output(struct mp_filter *da, struct mp_chmap *channels)
{
    struct priv *p = da->priv;
    p->fmt = mp_aframe_create();
    mp_aframe_set_format(p->fmt, AF_FORMAT_FLOAT);
    mp_aframe_set_chmap(p->fmt, channels);
    mp_aframe_set_rate(p->fmt, 48000);
    p->pool = mp_aframe_pool_create(p);
    p->out_channels = channels->num;
}

static bool configure_ac4_output(struct mp_filter *da)
{
    struct priv *p = da->priv;
    const struct joc_ac4_options *opts = &p->ac4_opts;
    struct mp_chmap channels;
    p->binaural = opts->profile != NULL;
    if (p->ac4_info.ajoc && !p->binaural) {
        const char *map = p->ac4_info.speakers.mpv;
        if (!mp_chmap_from_str(&channels, bstr0(map)) || channels.num != p->ac4_info.channels) {
            MP_ERR(da, "cannot map A-JOC layout '%s'\n", opts->layout);
            return false;
        }
        MP_VERBOSE(da, "speaker map: %s\n", map);
    } else {
        mp_chmap_from_channels(&channels, 2);
    }
    init_output(da, &channels);
    const char *format = p->int24 ? "int24" : "float32";
    if (p->ac4_info.ajoc) {
        p->codec->codec_desc = "AC-4 A-JOC (Dekophony)";
        MP_INFO(da, "AC-4 A-JOC: %s, 48000 Hz, %s, %.2f dB, dialnorm %s\n",
                p->binaural ? "binaural" : opts->layout, format, opts->gain_db,
                opts->dialnorm ? "on" : "off");
    } else {
        p->codec->codec_desc = "AC-4 IMS (AC-4-IMS-Deko)";
        MP_INFO(da, "AC-4 IMS: %s, 48000 Hz, %s, %.2f dB, %d bands, dialnorm %s\n",
                p->binaural ? "binaural" : "stereo", format, opts->gain_db, opts->ims_bands,
                opts->dialnorm ? "on" : "off");
    }
    return true;
}

static struct mp_decoder *create(struct mp_filter *parent,
                                 struct mp_codec_params *codec,
                                 const char *decoder)
{
    if (!codec->codec)
        return NULL;
    const bool is_eac3 = strcmp(codec->codec, "eac3") == 0;
    const bool is_ac4 = codec->joc_ac4_path || codec->joc_ac4_packets;
    struct ad_joc_params *opts = mp_get_config_group(parent, parent->global, &ad_joc_conf);
    if (!is_eac3 && !is_ac4 && !opts->pcm) {
        /* ad=joc may be selected for every audio track.  Without ad-joc-pcm the
         * component must not take PCM over: hand it straight to libavcodec. */
        extern const struct mp_decoder_fns ad_lavc;
        return ad_lavc.create(parent, codec, codec->codec);
    }

    if (dekophony_abi_version() != DEKOPHONY_ABI_VERSION) {
        MP_ERR(parent, "Dekophony ABI mismatch\n");
        return NULL;
    }
    struct mp_filter *da = mp_filter_create(parent, &ad_joc_filter);
    if (!da)
        return NULL;
    mp_filter_add_pin(da, MP_PIN_IN, "in");
    mp_filter_add_pin(da, MP_PIN_OUT, "out");
    da->log = mp_log_new(da, parent->log, NULL);

    (void)decoder;
    struct priv *p = da->priv;
    p->public.f = da;
    p->pcm = !is_eac3 && !is_ac4;
    p->int24 = opts->int24;
    p->codec = codec;
    bool binaural = opts->binaural;
    /* The layout name the core is asked for. */
    const char *layout = opts->layout;
    char *hrtf_path = NULL;
    enum hrtf_kind hrtf_kind = HRTF_UNKNOWN;
    if (binaural)
        hrtf_path = find_hrtf(da, opts);
    if (is_ac4) {
        if (binaural && opts->hrtf && opts->hrtf[0] && !hrtf_path) {
            talloc_free(da);
            return NULL;
        }
        if (binaural && !hrtf_path)
            MP_WARN(da, "AC-4: no HRTF found, using speaker output or IMS stereo\n");
        p->ac4_opts = (struct joc_ac4_options){
            .profile = hrtf_path, .layout = layout,
            .gain_db = opts->gain_db, .tail_seconds = 5.0,
            .mode = opts->binaural_mode, .filterbank = opts->rosella_filterbank,
            .ims_bands = opts->ims_bands, .dialnorm = opts->dialnorm,
            .playback = !codec->joc_ac4_packets,
            .force_ajoc_mode = opts->force_ajoc_mode,
        };
        atomic_store(&codec->joc_ac4_abort, false);
        if (codec->joc_ac4_packets)
            return &p->public;
        struct joc_ac4_error err = {0};
        p->ac4 = joc_ac4_open(codec->joc_ac4_path, &p->ac4_opts, &p->ac4_info, &err);
        if (!p->ac4 || !configure_ac4_output(da)) {
            if (!p->ac4)
                MP_ERR(da, "AC-4: %s\n", err.message);
            talloc_free(da);
            return NULL;
        }
        return &p->public;
    }
    if (binaural) {
        hrtf_kind = hrtf_kind_of(hrtf_path);
        if (hrtf_kind == HRTF_UNKNOWN) {
            MP_WARN(da, "no usable HRTF found%s%s; rendering the speaker layout "
                        "instead (mpv downmixes it to stereo). Place "
                        "HRTF/binaural.personalized_headphone next to mpv.exe or set --ad-joc-hrtf.\n",
                    hrtf_path ? ": " : "", hrtf_path ? hrtf_path : "");
            binaural = false;
        }
    }

    p->dialnorm = opts->dialnorm;
    if (!is_eac3) {
        const AVCodec *pcm_lavc = NULL;
        if (codec->lav_codecpar)
            pcm_lavc = avcodec_find_decoder(codec->lav_codecpar->codec_id);
        if (!pcm_lavc)
            pcm_lavc = avcodec_find_decoder_by_name(codec->codec);
        if (!pcm_lavc) {
            MP_ERR(da, "libavcodec has no decoder for '%s'\n", codec->codec);
            talloc_free(da);
            return NULL;
        }
        p->pcm_avctx = avcodec_alloc_context3(pcm_lavc);
        p->pcm_frame = av_frame_alloc();
        p->pcm_pkt = av_packet_alloc();
        if (!p->pcm_avctx || !p->pcm_frame || !p->pcm_pkt) {
            talloc_free(da);
            return NULL;
        }
        /* Native demuxers (e.g. Matroska) supply mpv codec parameters rather
         * than lav_codecpar.  Use the same conversion as ad_lavc for both. */
        if (mp_set_avctx_codec_headers(p->pcm_avctx, codec) < 0) {
            MP_ERR(da, "cannot set the '%s' decoder parameters\n", codec->codec);
            talloc_free(da);
            return NULL;
        }
        p->pcm_avctx->pkt_timebase = (AVRational){1, 48000};
        if (avcodec_open2(p->pcm_avctx, pcm_lavc, NULL) < 0) {
            MP_ERR(da, "cannot open the '%s' decoder\n", codec->codec);
            talloc_free(da);
            return NULL;
        }
    }

    dekophony_stream_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = sizeof(cfg);
    cfg.struct_version = DEKOPHONY_ABI_VERSION;
    cfg.input = p->pcm ? DEKOPHONY_STREAM_IN_PCM_LAYOUT : DEKOPHONY_STREAM_IN_EAC3;
    if (p->pcm)
        cfg.pcm_layout = "auto";
    cfg.output = binaural ? DEKOPHONY_STREAM_OUT_BINAURAL : DEKOPHONY_STREAM_OUT_SPEAKER;
    cfg.binaural_mode = (uint32_t)opts->binaural_mode;
    cfg.rosella_filterbank = (uint32_t)opts->rosella_filterbank;
    if (binaural)
        MP_VERBOSE(da, "rosella filterbank: %s\n",
                   opts->rosella_filterbank == DEKOPHONY_ROSELLA_FILTERBANK_CAPTURED
                       ? "captured" : "public");
    cfg.gain_db = opts->gain_db;
    cfg.object_delay_samples = 1473; // Retain the previous explicit delay for both input modes.
    if (binaural) {
        cfg.personalized_headphone_path = hrtf_path;
    } else {
        cfg.speaker_layout_name = layout;
    }
    p->cfg = cfg;
    if (dekophony_stream_create(&cfg, &p->stream) != DEKOPHONY_OK) {
        MP_ERR(da, "cannot create the renderer stream: %s\n", dekophony_last_error_detail());
        talloc_free(da);
        return NULL;
    }

    dekophony_stream_status_info status;
    memset(&status, 0, sizeof(status));
    status.struct_size = sizeof(status);
    status.struct_version = DEKOPHONY_ABI_VERSION;
    struct mp_chmap chmap;
    if (binaural) {
        mp_chmap_from_channels(&chmap, 2);
    } else {
        struct joc_speaker_map map;
        unsigned count = joc_map_speakers(layout, &map);
        if (!count || !mp_chmap_from_str(&chmap, bstr0(map.mpv)) || chmap.num != count) {
            MP_ERR(da, "cannot map Dekophony speaker layout '%s'\n", layout);
            talloc_free(da);
            return NULL;
        }
        MP_VERBOSE(da, "speaker map: %s\n", map.mpv);
    }
    if (dekophony_stream_status(p->stream, &status) != DEKOPHONY_OK ||
        status.output_channels != chmap.num) {
        MP_ERR(da, "renderer output does not match the channel map\n");
        talloc_free(da);
        return NULL;
    }
    init_output(da, &chmap);
    p->binaural = binaural;
    p->path = p->pcm ? PATH_PCM : PATH_UNDECIDED;
    codec->codec_desc = p->pcm ? "PCM (dekophony_core binaural takeover)"
                               : "E-AC-3 JOC (dekophony_core renderer)";
    MP_VERBOSE(da, "renderer: %s, %d channel(s)%s%s\n",
               binaural ? "binaural" : layout, p->out_channels,
               binaural ? ", hrtf: " : "", binaural ? hrtf_path : "");
    if (p->int24)
        MP_INFO(da, "int24: quantising the output to the renderer's 24-bit rule\n");
    return &p->public;
}

static void add_decoders(struct mp_decoder_list *list)
{
    mp_add_decoder(list, "eac3", "joc",
                   "E-AC-3 JOC object renderer (dekophony_core)");
    static const char *const pcm_codecs[] = {
        "flac", "mp3", "aac", "ac3", "truehd", "dts", "alac", "vorbis",
        "opus", "wavpack", "ape", "tta", "mpc", "pcm_s16le", "pcm_s24le",
        "pcm_s32le", "pcm_f32le", "pcm_f64le", "pcm_s16be", "pcm_s24be",
        "pcm_s32be", "pcm_u8", "pcm_alaw", "pcm_mulaw",
    };
    for (size_t i = 0; i < MP_ARRAY_SIZE(pcm_codecs); i++) {
        mp_add_decoder(list, pcm_codecs[i], "joc",
                       "PCM/audio takeover through dekophony_core");
    }
}

const struct mp_decoder_fns ad_joc = {
    .create = create,
    .add_decoders = add_decoders,
};
