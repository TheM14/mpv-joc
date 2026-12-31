#!/usr/bin/env python3
"""Apply the ad_joc integration to an mpv source tree by anchors.

Validate the integration anchors before updating the private mpv build copy.
The decoder overlay is applied together with the upstream file edits.

Usage: apply_edits.py <mpv-source-dir>
"""
import os
import sys
from pathlib import Path

MESON_OPTION = ("option('dekophony-dir', type: 'string', value: '', "
                "description: 'Dekophony SDK prefix for ad_joc')")

MESON_BLOCK = """# Link only the library from the same SDK as the public headers.
deko_dir = get_option('dekophony-dir')
joc_ims = false
if deko_dir != ''
    joc_ims = import('fs').is_file(deko_dir / 'include' / 'joc_ims.h')
    sources += files('demux/demux_joc_ac4.c')
    joc_libs = []
    foreach lib : ['dekophony_core', 'mpv_joc_eac3']
        path = deko_dir / 'lib' / (host_machine.system() == 'windows' ? lib + '.lib' : 'lib' + lib + '.so')
        if not import('fs').is_file(path)
            error('Missing ad_joc library: ' + path)
        endif
        joc_libs += path
    endforeach
    dependencies += declare_dependency(include_directories: include_directories(deko_dir / 'include'),
                                       link_args: joc_libs)
    sources += files('audio/decode/ad_joc.c', 'audio/decode/joc_eac3.c')
    joc_enabled = 1
else
    joc_enabled = 0
endif"""

WRAPPER_HELPER = """static bool decoder_name_listed(const char *list, const char *name)
{
    if (!list)
        return false;
    bstr sel = bstr0(list);
    while (sel.len) {
        bstr item;
        bstr_split_tok(sel, ",", &item, &sel);
        if (bstr_equals0(item, name))
            return true;
    }
    return false;
}

bool ad_joc_requested(struct mpv_global *global)
{
    struct dec_wrapper_opts *opts = mp_get_config_group(NULL, global, &dec_wrapper_conf);
    bool requested = opts && decoder_name_listed(opts->audio_decoders, "joc");
    talloc_free(opts);
    return requested;
}"""

WRAPPER_BLOCK = """#if HAVE_JOC
        /* E-AC-3 JOC through the Dekophony core: --ad=joc renders the
         * objects (binaural or a speaker layout) instead of letting FFmpeg
         * downmix.  Opt-in, so default playback is untouched. */
        bool joc_pcm = false;
        if (p->decf) {
            struct ad_joc_params *joc_opts =
                mp_get_config_group(NULL, p->decf->global, &ad_joc_conf);
            joc_pcm = joc_opts && joc_opts->pcm;
            if (joc_opts)
                talloc_free(joc_opts);
        }
        bool joc_ac4 = p->codec->joc_ac4_path || p->codec->joc_ac4_packets;
        if (driver == &ad_lavc && p->codec->codec &&
            (strcmp(p->codec->codec, "eac3") == 0 || joc_ac4 || joc_pcm) &&
            decoder_name_listed(user_list, "joc"))
        {
            struct mp_decoder_list *joc_list =
                talloc_zero(NULL, struct mp_decoder_list);
            if (joc_ac4)
                mp_add_decoder(joc_list, "ac4", "joc", "AC-4 (mpv-joc)");
            else
                ad_joc.add_decoders(joc_list);
            if (joc_list->num_entries) {
                driver = &ad_joc;
                list = joc_list;
            } else {
                talloc_free(joc_list);
            }
        }
#endif"""


class Tree:
    def __init__(self, root):
        self.root = root
        self.orig = {}
        self.text = {}

    def read(self, rel):
        path = os.path.join(self.root, rel)
        # Universal newlines: the tool works on LF and writes LF back, which is
        # what the mpv tree uses; git normalises the rest.
        with open(path, "r", encoding="utf-8") as f:
            s = f.read()
        self.orig[rel] = s
        self.text[rel] = s
        return s

    def put(self, rel, s):
        self.text[rel] = s

    def write_all(self):
        for rel, s in self.text.items():
            if s != self.orig.get(rel):
                with open(os.path.join(self.root, rel), "w", encoding="utf-8", newline="\n") as f:
                    f.write(s)


def eol_of(s):
    return "\r\n" if "\r\n" in s[:2000] else "\n"


def add_after(tree, rel, anchor, block, what):
    s = tree.text[rel]
    if block.strip() in s:
        return
    i = s.find(anchor)
    if s.count(anchor) != 1:
        raise SystemExit("%s: missing or ambiguous anchor for %s" % (rel, what))
    eol = eol_of(s)
    j = i + len(anchor)
    tree.put(rel, s[:j] + eol + block.replace("\n", eol) + s[j:])


def add_before(tree, rel, anchor, block, what):
    s = tree.text[rel]
    if block.strip() in s:
        return
    i = s.find(anchor)
    if s.count(anchor) != 1:
        raise SystemExit("%s: missing or ambiguous anchor for %s" % (rel, what))
    eol = eol_of(s)
    tree.put(rel, s[:i] + block.replace("\n", eol) + eol + s[i:])


def main():
    if len(sys.argv) != 2:
        raise SystemExit("expected a private mpv source directory")
    root = sys.argv[1]
    tree = Tree(root)

    for rel in ("meson.options", "meson.build", "filters/f_decoder_wrapper.c",
                "filters/f_decoder_wrapper.h", "options/options.c", "options/options.h",
                "demux/stheader.h", "demux/demux_lavf.c", "demux/demux.c", "player/audio.c",
                "player/main.c"):
        tree.read(rel)

    add_after(tree, "meson.options",
              "option('gpl', type: 'boolean', value: true, description: 'GPL (version 2 or later) build')",
              MESON_OPTION, "gpl option")
    add_before(tree, "meson.build", "# Set config.h", MESON_BLOCK, "config.h marker")
    add_after(tree, "meson.build",
              "conf_data.set_quoted('DEFAULT_OPTICAL_DEVICE', optical_device)",
              "conf_data.set('HAVE_JOC', joc_enabled)\nconf_data.set10('HAVE_JOC_IMS', joc_ims)", "conf_data")

    # A Windows launcher can pass --include="C:\...\mpv.conf" as one argv
    # element, leaving the quotes in the actual filename.
    add_after(tree, "player/main.c",
              "    char *fname = mp_get_user_path(NULL, mpctx->global, filename);",
              r"""#if HAVE_JOC && defined(_WIN32)
    size_t len = strlen(fname);
    if ((flags & M_SETOPT_FROM_CMDLINE) && len > 5 &&
        fname[0] == '"' && fname[len - 1] == '"' && fname[2] == ':' &&
        (fname[3] == '\\' || fname[3] == '/')) {
        memmove(fname, fname + 1, len - 2);
        fname[len - 2] = 0;
    }
#endif""", "quoted Windows config path")

    # Preserve lavf's timing, metadata, artwork and track selection. Only the
    # local file decoder needs a second handle for exact pre-roll after seeks.
    add_after(tree, "demux/stheader.h", "struct mp_codec_params {",
              "    const char *joc_ac4_path;\n    bool joc_ac4_packets;\n    atomic_bool joc_ac4_abort;",
              "AC-4 input source")
    add_after(tree, "demux/demux_lavf.c", '#include "stheader.h"',
              '#if HAVE_JOC\n#include "audio/decode/ad_joc.h"\n#endif', "AC-4 decoder selection")
    add_after(tree, "demux/demux_lavf.c", "        sh->codec->codec_tag = codec->codec_tag;",
              """#if HAVE_JOC
        if (priv->stream && sh->codec->codec && strcmp(sh->codec->codec, "ac4") == 0 &&
            matches_avinputformat_name(priv, "mov")) {
            struct stream *s = priv->stream;
            if (s->is_local_fs && s->is_regular) {
                sh->codec->joc_ac4_path = talloc_strdup(sh->codec, s->path);
            } else if (s->url && (av_stristart(s->url, "http://", NULL) ||
                                  av_stristart(s->url, "https://", NULL)) &&
                       ad_joc_requested(demuxer->global)) {
                // Read the existing HTTP stream through lavf, including its
                // authentication and cache. Warm up A-JOC and Rosella on seek.
                sh->codec->joc_ac4_packets = true;
                sh->seek_preroll = MPMAX(sh->seek_preroll, 2.0);
                priv->seek_delay = MPMAX(priv->seek_delay, sh->seek_preroll);
            }
        }
#endif""", "AC-4 file and packet inputs")
    add_before(tree, "demux/demux.c", "extern const demuxer_desc_t demuxer_desc_lavf;",
               "#if HAVE_JOC\nextern const demuxer_desc_t demuxer_desc_joc_ac4;\n#endif",
               "AC-4 demuxer declaration")
    add_before(tree, "demux/demux.c", "    &demuxer_desc_lavf,",
               "#if HAVE_JOC\n    &demuxer_desc_joc_ac4,\n#endif", "AC-4 demuxer registration")

    # mp_aframe_clip_timestamps truncates fractional samples. An exact
    # presentation boundary can land just below an integer after PTS arithmetic.
    add_before(tree, "player/audio.c", "        mp_aframe_clip_timestamps(af, startpts, endpts);",
               """#if HAVE_JOC
        if (ao_c->track && ao_c->track->stream &&
            (ao_c->track->stream->codec->joc_ac4_path ||
             ao_c->track->stream->codec->joc_ac4_packets) && mpctx->play_dir > 0 &&
            mp_aframe_get_effective_rate(af) == 48000 && mp_aframe_get_pts(af) != MP_NOPTS_VALUE) {
            double keep = (endpts - mp_aframe_get_pts(af)) * 48000;
            if (endpts != MP_NOPTS_VALUE && keep > 0 && keep <= mp_aframe_get_size(af) &&
                fabs(keep - round(keep)) < 0.0001) {
                mp_aframe_set_size(af, (int)round(keep));
                endpts = MP_NOPTS_VALUE;
            }
            double skip = (startpts - mp_aframe_get_pts(af)) * 48000;
            if (startpts != MP_NOPTS_VALUE && skip > 0 && skip <= mp_aframe_get_size(af) &&
                fabs(skip - round(skip)) < 0.0001) {
                mp_aframe_skip_samples(af, (int)round(skip));
                startpts = MP_NOPTS_VALUE;
            }
        }
#endif""", "AC-4 sample-aligned seek")

    # Decoding and Rosella pre-roll can take longer than a player filter
    # iteration. Use mpv's audio worker and its configured queue limits.
    add_after(tree, "filters/f_decoder_wrapper.c", "        p->queue_opts = p->opts->adec_queue_opts;",
              """#if HAVE_JOC
        if (p->queue_opts && (src->codec->joc_ac4_path || src->codec->joc_ac4_packets) &&
            decoder_name_listed(p->opts->audio_decoders, "joc"))
            p->queue_opts->use_queue = true;
#endif""", "AC-4 decoder queue")

    # Interrupt long seeks before the main thread waits on the decoder queue.
    # The header stays valid across reset and until the decoder thread exits.
    add_before(tree, "filters/f_decoder_wrapper.c", "        mp_async_queue_reset(p->queue);",
               """#if HAVE_JOC
        if (p->header->codec->joc_ac4_path)
            atomic_store(&p->header->codec->joc_ac4_abort, true);
#endif""", "cancel AC-4 seek")
    add_after(tree, "filters/f_decoder_wrapper.c", "        mp_filter_reset(p->dec_root_filter);",
              """#if HAVE_JOC
        if (p->header->codec->joc_ac4_path)
            atomic_store(&p->header->codec->joc_ac4_abort, false);
#endif""", "resume AC-4 playback")
    add_before(tree, "filters/f_decoder_wrapper.c", "        mp_assert(p->dec_dispatch);",
               """#if HAVE_JOC
        // Stop decoding before joining the worker.
        if (p->header->codec->joc_ac4_path)
            atomic_store(&p->header->codec->joc_ac4_abort, true);
#endif""", "stop AC-4 playback")

    add_after(tree, "filters/f_decoder_wrapper.c", '#include "common/msg.h"',
              '#include "misc/bstr.h"', "bstr include")
    add_before(tree, "filters/f_decoder_wrapper.c",
               "static bool reinit_decoder(struct priv *p)", WRAPPER_HELPER, "reinit_decoder")
    s = tree.text["filters/f_decoder_wrapper.c"]
    i = s.find("static bool reinit_decoder(struct priv *p)")
    j = s.find("\n    if (!driver)", i)
    if j < 0:
        raise SystemExit("filters/f_decoder_wrapper.c: if (!driver) not found")
    if WRAPPER_BLOCK.strip() not in s:
        eol = eol_of(s)
        # Insert inside the audio branch: the last "    }" before if (!driver)
        # closes it, and the block belongs before that brace.
        k = s.rfind("\n    }", i, j)
        if k < 0:
            raise SystemExit("filters/f_decoder_wrapper.c: audio branch brace not found")
        pos = k + 1
        tree.put("filters/f_decoder_wrapper.c",
                 s[:pos] + WRAPPER_BLOCK.replace("\n", eol) + eol + s[pos:])

    add_after(tree, "filters/f_decoder_wrapper.c",
              '#include "options/options.h"',
              '#include "audio/decode/ad_joc.h"', "ad_joc params include")
    add_after(tree, "filters/f_decoder_wrapper.h",
              "extern const struct mp_decoder_fns ad_dsd;",
              "extern const struct mp_decoder_fns ad_joc;", "ad_dsd extern")
    add_after(tree, "options/options.c",
              "extern const struct m_sub_options ad_lavc_conf;",
              "extern const struct m_sub_options ad_joc_conf;", "ad_lavc_conf extern")
    s = tree.text["options/options.c"]
    if '"ad-joc", OPT_SUBSTRUCT' not in s:
        eol = eol_of(s)
        anchor = '    {"ad-lavc", OPT_SUBSTRUCT(ad_lavc_params, ad_lavc_conf)},'
        i = s.find(anchor)
        if i < 0:
            raise SystemExit("options/options.c: ad-lavc option not found")
        block = "#if HAVE_JOC" + eol + '    {"ad-joc", OPT_SUBSTRUCT(ad_joc_params, ad_joc_conf)},' + eol + "#endif"
        tree.put("options/options.c", s[:i + len(anchor)] + eol + block + s[i + len(anchor):])
    add_after(tree, "options/options.h",
              "    struct ad_lavc_params *ad_lavc_params;",
              "    struct ad_joc_params *ad_joc_params;", "ad_lavc field")

    overlay = Path(__file__).resolve().parents[1] / "files"
    for rel in ("audio/decode/ad_joc.c", "audio/decode/ad_joc.h", "audio/decode/joc_eac3.c",
                "audio/decode/joc_eac3.h", "audio/decode/joc_bed.h", "audio/decode/joc_layout.h",
                "audio/decode/joc_ac4.h", "demux/demux_joc_ac4.c"):
        if (Path(root) / rel).exists():
            tree.read(rel)
        tree.put(rel, (overlay / rel).read_text(encoding="utf-8"))
    tree.write_all()
    print("apply_edits: mpv tree updated")


if __name__ == "__main__":
    main()
