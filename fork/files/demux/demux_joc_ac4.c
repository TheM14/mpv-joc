/* MIT License, Copyright (c) 2026 TheM14
 * Local AC-4 sync streams have no container timestamps. Index complete AC40
 * and AC41 packets so mpv can seek, cache and report the correct duration.
 * MP4/M4A/MOV stay with lavf. Enabled only with --ad=joc. */
#include <math.h>
#include <stdint.h>
#include <libavutil/intreadwrite.h>

#include "audio/decode/ad_joc.h"
#include "common/common.h"
#include "demux.h"
#include "stheader.h"
#include "stream/stream.h"

struct ac4_index {
    struct sh_stream *sh;
    int64_t *offsets;
    int count, next;
    int samples;
};

/* Version 2 TOC: sequence counter, optional wait frames, fs_index and
 * frame_rate_index. Indices 1 and 4 use the decoder's 25:24 output clock. */
static int packet_samples(const uint8_t *payload)
{
    static const int lengths[] = {1920, 2000, 2048, 1536, 1600, 960, 960,
                                  1024, 768, 768, 512, 384, 384, 2048};
    uint32_t bits = AV_RB32(payload);
    if (bits >> 30 != 2)
        return 0;
    bits <<= 12;
    if (bits >> 31)
        bits <<= (bits & 0x70000000) ? 6 : 4;
    else
        bits <<= 1;
    unsigned rate = (bits >> 27) & 15;
    return (bits >> 31) && rate < MP_ARRAY_SIZE(lengths) ? lengths[rate] : 0;
}

static int packet_size(struct stream *s, int *samples)
{
    uint8_t h[11];
    int got = stream_read_peek(s, h, sizeof(h));
    if (got < 4 || h[0] != 0xac || (h[1] & 0xfe) != 0x40)
        return 0;
    int size = h[2] * 256 + h[3];
    bool extended = size == 0xffff;
    if (extended) {
        if (got < 7)
            return 0;
        size = (h[4] << 16) | (h[5] << 8) | h[6];
    }
    int header = extended ? 7 : 4;
    if (samples) {
        if (size < 4 || got < header + 4)
            return 0;
        *samples = packet_samples(h + header);
        if (!*samples)
            return 0;
    }
    return size ? size + header + 2 * (h[1] & 1) : 0;
}

static int ac4_open(struct demuxer *d, enum demux_check check)
{
    struct stream *s = d->stream;
    int samples;
    if (!s->is_local_fs || !s->is_regular || !s->seekable || !s->path ||
        !packet_size(s, &samples) || !ad_joc_requested(d->global))
        return -1;

    struct ac4_index *idx = talloc_zero(d, struct ac4_index);
    idx->samples = samples;
    int64_t end = stream_get_size(s);
    for (int64_t pos = 0; pos < end;) {
        int length = packet_size(s, NULL);
        if (!length || length > end - pos || idx->count >= (1 << 26))
            return -1;
        MP_TARRAY_APPEND(idx, idx->offsets, idx->count, pos);
        pos += length;
        if (pos < end && !stream_seek_skip(s, pos))
            return -1;
    }
    if (!idx->count || !stream_seek(s, 0))
        return -1;
    MP_TARRAY_APPEND(idx, idx->offsets, idx->count, end);
    d->priv = idx;
    d->duration = (idx->count - 1) * (double)samples / 48000;
    idx->sh = demux_alloc_sh_stream(STREAM_AUDIO);
    struct mp_codec_params *c = idx->sh->codec;
    c->codec = "ac4";
    c->joc_ac4_path = talloc_strdup(c, s->path);
    c->samplerate = 48000;
    c->native_tb_num = 1;
    c->native_tb_den = 48000;
    c->duration = d->duration;
    mp_chmap_from_channels(&c->channels, 2);
    demux_add_sh_stream(d, idx->sh);
    return 0;
}

static bool ac4_read(struct demuxer *d, struct demux_packet **out)
{
    struct ac4_index *idx = d->priv;
    int n = idx->next;
    if (n >= idx->count - 1)
        return false;
    int length = idx->offsets[n + 1] - idx->offsets[n];
    struct demux_packet *pkt = new_demux_packet(d->packet_pool, length);
    if (!pkt || stream_read(d->stream, pkt->buffer, length) != length) {
        talloc_free(pkt);
        return false;
    }
    pkt->pos = idx->offsets[n];
    pkt->pts = pkt->dts = n * (double)idx->samples / 48000;
    pkt->duration = idx->samples / 48000.0;
    pkt->keyframe = true;
    pkt->stream = idx->sh->index;
    *out = pkt;
    idx->next++;
    return true;
}

static void ac4_seek(struct demuxer *d, double pts, int flags)
{
    struct ac4_index *idx = d->priv;
    if (flags & SEEK_FACTOR)
        pts *= d->duration;
    double target = MPCLAMP(pts, 0.0, d->duration) * 48000 / idx->samples;
    int frame = (flags & SEEK_FORWARD) ? ceil(target) : floor(target);
    idx->next = MPMIN(frame, idx->count - 1);
    if (!stream_seek(d->stream, idx->offsets[idx->next]))
        idx->next = idx->count - 1;
}

const demuxer_desc_t demuxer_desc_joc_ac4 = {
    .name = "ac4-ims",
    .desc = "AC-4 A-JOC / IMS sync stream",
    .open = ac4_open,
    .read_packet = ac4_read,
    .seek = ac4_seek,
};
