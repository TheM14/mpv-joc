/* MIT License, Copyright (c) 2026 TheM14
 * Local IMS sync streams have no container timestamps. Index complete AC40
 * and AC41 packets so mpv can seek, cache and report the correct duration.
 * MP4/M4A/MOV stay with lavf. Enabled only with --ad=joc. */
#include <math.h>
#include <stdint.h>

#include "audio/decode/ad_joc.h"
#include "common/common.h"
#include "demux.h"
#include "stheader.h"
#include "stream/stream.h"

struct ims_index {
    struct sh_stream *sh;
    int64_t *offsets;
    int count, next;
};

static int packet_size(struct stream *s)
{
    uint8_t h[7];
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
    return size ? size + (extended ? 7 : 4) + 2 * (h[1] & 1) : 0;
}

static int ims_open(struct demuxer *d, enum demux_check check)
{
    struct stream *s = d->stream;
    if (!s->is_local_fs || !s->is_regular || !s->seekable || !s->path ||
        !packet_size(s) || !ad_joc_requested(d->global))
        return -1;

    struct ims_index *idx = talloc_zero(d, struct ims_index);
    int64_t end = stream_get_size(s);
    for (int64_t pos = 0; pos < end;) {
        int length = packet_size(s);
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
    d->duration = (idx->count - 1) * 2048.0 / 48000;
    idx->sh = demux_alloc_sh_stream(STREAM_AUDIO);
    struct mp_codec_params *c = idx->sh->codec;
    c->codec = "ac4";
    c->joc_ims_path = talloc_strdup(c, s->path);
    c->samplerate = 48000;
    c->native_tb_num = 1;
    c->native_tb_den = 48000;
    c->duration = d->duration;
    mp_chmap_from_channels(&c->channels, 2);
    demux_add_sh_stream(d, idx->sh);
    return 0;
}

static bool ims_read(struct demuxer *d, struct demux_packet **out)
{
    struct ims_index *idx = d->priv;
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
    pkt->pts = pkt->dts = n * 2048.0 / 48000;
    pkt->duration = 2048.0 / 48000;
    pkt->keyframe = true;
    pkt->stream = idx->sh->index;
    *out = pkt;
    idx->next++;
    return true;
}

static void ims_seek(struct demuxer *d, double pts, int flags)
{
    struct ims_index *idx = d->priv;
    if (flags & SEEK_FACTOR)
        pts *= d->duration;
    double target = MPCLAMP(pts, 0.0, d->duration) * 48000 / 2048;
    int frame = (flags & SEEK_FORWARD) ? ceil(target) : floor(target);
    idx->next = MPMIN(frame, idx->count - 1);
    if (!stream_seek(d->stream, idx->offsets[idx->next]))
        idx->next = idx->count - 1;
}

const demuxer_desc_t demuxer_desc_ims = {
    .name = "ac4-ims",
    .desc = "AC-4 IMS sync stream",
    .open = ims_open,
    .read_packet = ims_read,
    .seek = ims_seek,
};
