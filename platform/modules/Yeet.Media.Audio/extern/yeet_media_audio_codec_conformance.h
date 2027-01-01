// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
// yeet_media_audio_codec_conformance.h — a reusable, header-only conformance kit for the
// audio-codec provider ABI (yeet_media_audio_codec.h). A codec wad includes this in its own
// test and calls yeet_media_audio_codec_conformance(&my_descriptor) to check its descriptor
// against the contract every provider must satisfy, independent of the Yeet.Media.Audio views.
//
// It needs only the ABI header — no registry, no ALSA, no Yeet runtime — so it drops into any
// wad's C++ test. For an encode-capable codec it generates its own PCM, encodes it, and (if the
// codec also decodes) round-trips it, so no external fixture is required. For a decode-only or
// frame-only codec, pass a small sample stream in this codec so decode/frame can be exercised.
//
// ABI v1. Pure C++17. The kit never throws; it returns a report with a per-check log.
#ifndef YEET_MEDIA_AUDIO_CODEC_CONFORMANCE_H
#define YEET_MEDIA_AUDIO_CODEC_CONFORMANCE_H

#include "yeet_media_audio_codec.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

struct yeet_media_audio_conformance_report {
    int         checks = 0;
    int         failures = 0;
    std::string log;                       // one line per check, "PASS"/"FAIL — reason"
    bool ok() const { return failures == 0; }
};

namespace yeet_media_audio_conformance_detail {

inline void note(yeet_media_audio_conformance_report& r, bool pass, const std::string& what, const std::string& why = "") {
    ++r.checks;
    if (!pass) ++r.failures;
    r.log += (pass ? "PASS  " : "FAIL  ");
    r.log += what;
    if (!pass && !why.empty()) { r.log += " — "; r.log += why; }
    r.log += "\n";
}

inline bool id_charset_ok(const char* s) {
    if (!s || !*s) return false;
    for (const char* p = s; *p; ++p) {
        char c = *p;
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// Decode a whole compressed buffer, feeding it in chunks of `chunk` bytes (0 = all at once).
// Returns interleaved S16 and reports the format of the first non-empty read.
inline std::vector<int16_t> decode_chunked(const yeet_media_audio_codec_v1* d, const std::vector<uint8_t>& in,
                                           int64_t chunk, int32_t* rate, int32_t* channels, bool* err) {
    *err = false; *rate = 0; *channels = 0;
    std::vector<int16_t> pcm;
    void* dec = d->decoder_open(nullptr);
    if (!dec) { *err = true; return pcm; }
    std::vector<int16_t> tmp((size_t)4608 * 8);
    auto drain = [&]() {
        for (;;) {
            yeet_media_audio_pcm_info info{};
            int64_t n = d->decoder_read(dec, tmp.data(), 4608, &info);
            if (n < 0) { *err = true; return; }
            if (n == 0) break;
            if (*rate == 0) { *rate = info.sample_rate; *channels = info.channels; }
            pcm.insert(pcm.end(), tmp.begin(), tmp.begin() + (size_t)n * (info.channels > 0 ? info.channels : 0));
        }
    };
    int64_t step = chunk > 0 ? chunk : (int64_t)in.size();
    for (int64_t off = 0; off < (int64_t)in.size(); off += step) {
        int64_t len = (int64_t)in.size() - off; if (len > step) len = step;
        if (d->decoder_feed(dec, in.data() + off, len) < 0) { *err = true; d->decoder_close(dec); return pcm; }
        drain();
        if (*err) { d->decoder_close(dec); return pcm; }
    }
    d->decoder_finish(dec);
    drain();
    d->decoder_close(dec);
    return pcm;
}

// Encode `pcm` (interleaved S16, `frames` frames of `channels`) at `rate`, draining with `cap`-byte reads.
inline std::vector<uint8_t> encode_all(const yeet_media_audio_codec_v1* d, const std::vector<int16_t>& pcm,
                                       int32_t rate, int32_t channels, int64_t cap, bool* err) {
    *err = false;
    std::vector<uint8_t> out;
    yeet_media_audio_encoder_config cfg{};
    cfg.sample_rate = rate; cfg.channels = channels; cfg.bitrate_kbps = 0; cfg.quality = -1; cfg.options = nullptr;
    void* enc = d->encoder_open(&cfg);
    if (!enc) { *err = true; return out; }
    int64_t frames = channels ? (int64_t)pcm.size() / channels : 0;
    if (frames > 0 && d->encoder_write(enc, pcm.data(), frames) < 0) { *err = true; d->encoder_close(enc); return out; }
    if (d->encoder_finish(enc) < 0) { *err = true; d->encoder_close(enc); return out; }
    std::vector<uint8_t> buf((size_t)(cap > 0 ? cap : 65536));
    for (;;) {
        int64_t n = d->encoder_read(enc, buf.data(), (int64_t)buf.size());
        if (n < 0) { *err = true; break; }
        if (n == 0) break;
        out.insert(out.end(), buf.begin(), buf.begin() + (size_t)n);
    }
    d->encoder_close(enc);
    return out;
}

}  // namespace yeet_media_audio_conformance_detail

// Run the full battery against `d`. See the file header for `sample`/`sample_len`.
inline yeet_media_audio_conformance_report
yeet_media_audio_codec_conformance(const yeet_media_audio_codec_v1* d,
                                   const uint8_t* sample = nullptr, int64_t sample_len = 0) {
    using namespace yeet_media_audio_conformance_detail;
    yeet_media_audio_conformance_report r;
    if (!d) { note(r, false, "descriptor is non-null"); return r; }

    // ── ABI + required fields ──────────────────────────────────────────────
    note(r, d->abi_version == YEET_MEDIA_AUDIO_CODEC_ABI, "abi_version matches this header");
    note(r, d->struct_size >= sizeof(yeet_media_audio_codec_v1), "struct_size is at least sizeof(v1)");
    note(r, id_charset_ok(d->id), "id is non-empty lowercase [a-z0-9_-]+");
    note(r, d->display_name && *d->display_name, "display_name is set");
    note(r, d->version && *d->version, "version is set");
    note(r, d->mime_types && *d->mime_types, "mime_types is set");
    note(r, d->extensions && *d->extensions, "extensions is set");
    note(r, d->license && *d->license, "license (SPDX) is set");
    note(r, d->patent_note != nullptr, "patent_note is non-null (may be empty)");
    note(r, d->probe != nullptr, "probe is set");
    note(r, d->last_error != nullptr, "last_error is set");

    const uint32_t caps = d->capabilities;
    const bool canDec = (caps & YEET_MEDIA_AUDIO_CODEC_CAN_DECODE) != 0;
    const bool canEnc = (caps & YEET_MEDIA_AUDIO_CODEC_CAN_ENCODE) != 0;
    const bool canFrm = (caps & YEET_MEDIA_AUDIO_CODEC_CAN_FRAME) != 0;
    note(r, canDec || canEnc || canFrm, "declares at least one capability");

    // ── Capability completeness (every fn a declared capability needs) ──────
    if (canDec) note(r, d->decoder_open && d->decoder_feed && d->decoder_read && d->decoder_finish && d->decoder_close,
                     "CAN_DECODE: decoder_open/feed/read/finish/close all set");
    if (canEnc) note(r, d->encoder_open && d->encoder_write && d->encoder_read && d->encoder_finish && d->encoder_close,
                     "CAN_ENCODE: encoder_open/write/read/finish/close all set");
    if (canFrm) note(r, d->framer_open && d->framer_scan && d->framer_close,
                     "CAN_FRAME: framer_open/scan/close all set");

    // ── probe is safe on degenerate input and deterministic ─────────────────
    if (d->probe) {
        int32_t a = d->probe(nullptr, 0);
        int32_t b = d->probe(reinterpret_cast<const uint8_t*>("RIFF"), 4);
        note(r, a >= 0 && a <= 100 && b >= 0 && b <= 100, "probe returns 0..100 on empty and short input");
        if (sample && sample_len > 0) {
            int32_t p1 = d->probe(sample, sample_len), p2 = d->probe(sample, sample_len);
            note(r, p1 == p2 && p1 >= 0 && p1 <= 100, "probe is deterministic on the sample");
        }
    }

    // ── Build a PCM fixture; derive an encoded sample if the codec can encode ─
    const int32_t RATE = 44100, CH = 2, FRAMES = 2048;
    std::vector<int16_t> pcm0((size_t)FRAMES * CH);
    for (int i = 0; i < FRAMES; ++i) {
        int16_t s = (int16_t)((i * 37) % 4000 - 2000);     // a deterministic, non-trivial waveform
        pcm0[(size_t)i * 2] = s; pcm0[(size_t)i * 2 + 1] = (int16_t)(-s);
    }
    std::vector<uint8_t> encoded;
    if (sample && sample_len > 0) encoded.assign(sample, sample + sample_len);

    // ── Encoder ─────────────────────────────────────────────────────────────
    if (canEnc && d->encoder_open) {
        bool e1 = false, e2 = false;
        std::vector<uint8_t> whole = encode_all(d, pcm0, RATE, CH, 0, &e1);
        std::vector<uint8_t> tiny  = encode_all(d, pcm0, RATE, CH, 7, &e2);     // read-side chunk invariance
        note(r, !e1 && !whole.empty(), "encoder: open→write→finish→read drains non-empty output");
        note(r, !e2 && tiny == whole, "encoder: draining in 7-byte reads yields the same bytes");
        if (encoded.empty()) encoded = whole;                                   // feed the round-trip / framer below
        // bad call order is rejected, close(NULL) is safe
        yeet_media_audio_encoder_config cfg2{};
        cfg2.sample_rate = RATE; cfg2.channels = CH; cfg2.bitrate_kbps = 0; cfg2.quality = -1; cfg2.options = nullptr;
        void* enc = d->encoder_open(&cfg2);
        if (enc) {
            d->encoder_finish(enc);
            int32_t after = d->encoder_write(enc, pcm0.data(), 1);
            note(r, after == YEET_MEDIA_AUDIO_CODEC_E_STATE || after < 0, "encoder: write after finish is refused");
            d->encoder_close(enc);
        }
        d->encoder_close(nullptr);
        note(r, true, "encoder_close(nullptr) is safe");
    }

    // ── Decoder: chunk-size invariance, and round-trip of encoded output ─────
    if (canDec && d->decoder_open && !encoded.empty()) {
        int32_t rW = 0, cW = 0, rP = 0, cP = 0; bool eW = false, eP = false;
        std::vector<int16_t> whole = decode_chunked(d, encoded, 0, &rW, &cW, &eW);
        std::vector<int16_t> piece = decode_chunked(d, encoded, 1, &rP, &cP, &eP);
        note(r, !eW && !eP, "decoder: no error decoding whole or 1-byte-at-a-time");
        note(r, whole == piece && rW == rP && cW == cP, "decoder: 1-byte feeds decode identically to one feed (chunk-size invariance)");
        note(r, rW > 0 && cW > 0, "decoder: reports a positive sample rate and channel count");
        if (canEnc) {
            note(r, rW == RATE && cW == CH, "round-trip: decoded format matches the encoded format");
            note(r, !whole.empty(), "round-trip: decoded output is non-empty");
        }
        d->decoder_close(nullptr);
        note(r, true, "decoder_close(nullptr) is safe");
    }

    // ── Framer: scans units without decoding; never loops on junk ────────────
    if (canFrm && d->framer_open && !encoded.empty()) {
        void* fr = d->framer_open();
        note(r, fr != nullptr, "framer_open returns an instance");
        if (fr) {
            int units = 0; int64_t pos = 0; bool bad = false;
            const uint8_t* base = encoded.data();
            int64_t remain = (int64_t)encoded.size();
            for (int guard = 0; guard < 100000 && remain > 0; ++guard) {
                yeet_media_audio_frame_info info{};
                int64_t off = d->framer_scan(fr, base + pos, remain, &info);
                if (off < 0) break;                                // needs more input
                if (off < 0 || info.frame_bytes <= 0) { bad = true; break; }
                int64_t end = off + info.frame_bytes;
                if (end > remain) { bad = true; break; }
                ++units; pos += end; remain -= end;
            }
            note(r, !bad, "framer: every unit has a non-negative offset and positive length");
            note(r, units > 0, "framer: found at least one unit in the sample");
            d->framer_close(fr);
        }
        d->framer_close(nullptr);
        note(r, true, "framer_close(nullptr) is safe");
    }

    return r;
}

#endif  // YEET_MEDIA_AUDIO_CODEC_CONFORMANCE_H
