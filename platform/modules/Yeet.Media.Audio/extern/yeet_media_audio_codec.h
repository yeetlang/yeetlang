// yeet_media_audio_codec.h — Yeet.Media.Audio: the audio codec provider interface (DRAFT, ABI v1).
//
// A codec is not part of the platform. It ships in a wad (or an app's own extern/) as a
// native module that fills in one `yeet_media_audio_codec_v1` descriptor and registers it
// with yeet_media_audio_codec_register(). The platform's generic Yeet types
// (AudioDecoder, AudioEncoder, AudioFramer, AudioCodecs, AudioClip fromFile:) then use
// every registered codec without knowing its name.
//
// This header is plain C (C99 / C++11): fixed-width integers, const char* (UTF-8),
// buffer + length, opaque void* instances and function pointers whose signatures use only
// those types (contract R2 + the proposed R2.spi amendment, AUDIO-CODECS-design.md §8).
// No C++ type and no exception crosses it. It compiles on its own.
//
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ── Versioning ───────────────────────────────────────────────────────────────
// A provider sets abi_version = YEET_MEDIA_AUDIO_CODEC_ABI and struct_size =
// sizeof(yeet_media_audio_codec_v1) as compiled against this header. The registry
// accepts any abi_version it knows (1 today) and any struct_size >= the v1 size;
// later versions only append fields, so an older provider keeps working.
#define YEET_MEDIA_AUDIO_CODEC_ABI 1

// ── Capabilities (descriptor.capabilities, a bit mask) ───────────────────────
#define YEET_MEDIA_AUDIO_CODEC_CAN_DECODE 0x1u   // decoder_* are set
#define YEET_MEDIA_AUDIO_CODEC_CAN_ENCODE 0x2u   // encoder_* are set
#define YEET_MEDIA_AUDIO_CODEC_CAN_FRAME  0x4u   // framer_* are set (split a stream into units without decoding)

// ── Status codes ─────────────────────────────────────────────────────────────
// Every int32_t/int64_t result is >= 0 on success (a count where documented) and one of
// these on failure. A provider puts a human-readable reason in last_error(instance).
#define YEET_MEDIA_AUDIO_CODEC_OK            0
#define YEET_MEDIA_AUDIO_CODEC_E_INVALID    (-1)   // a bad argument (null, out of range, wrong order of calls)
#define YEET_MEDIA_AUDIO_CODEC_E_UNSUPPORTED (-2)  // valid but not supported (a sample rate, a stream variant)
#define YEET_MEDIA_AUDIO_CODEC_E_CORRUPT    (-3)   // unrecoverable corrupt input (recoverable corruption is skipped, not reported)
#define YEET_MEDIA_AUDIO_CODEC_E_NOMEM      (-4)   // allocation failed
#define YEET_MEDIA_AUDIO_CODEC_E_STATE      (-5)   // the instance is finished or failed; only close is valid
#define YEET_MEDIA_AUDIO_CODEC_E_FULL       (-6)   // input buffer limit reached: read before feeding more

// ── Registry results ─────────────────────────────────────────────────────────
#define YEET_MEDIA_AUDIO_CODEC_REG_OK         0
#define YEET_MEDIA_AUDIO_CODEC_REG_ALREADY    1    // the same descriptor was registered before (harmless)
#define YEET_MEDIA_AUDIO_CODEC_REG_E_ABI     (-1)  // unknown abi_version or struct_size too small
#define YEET_MEDIA_AUDIO_CODEC_REG_E_INVALID (-2)  // a required field is missing or inconsistent with capabilities
#define YEET_MEDIA_AUDIO_CODEC_REG_E_ID      (-3)  // another descriptor already owns this id

// ── Records passed by pointer (caller-owned) ─────────────────────────────────

// The format of the PCM a decoder_read returned. PCM is always interleaved signed
// 16-bit little-endian in ABI v1.
typedef struct yeet_media_audio_pcm_info {
    int32_t sample_rate;    // Hz
    int32_t channels;       // 1 or 2 in practice; up to 8 allowed
} yeet_media_audio_pcm_info;

// Settings for encoder_open. Zero / -1 means "the codec's default".
typedef struct yeet_media_audio_encoder_config {
    int32_t     sample_rate;    // Hz of the PCM that will be written (required)
    int32_t     channels;       // of the PCM that will be written (required)
    int32_t     bitrate_kbps;   // target bitrate; 0 = codec default
    int32_t     quality;        // codec-defined scale; -1 = codec default
    const char* options;        // codec-specific "key=value;key=value", or NULL / ""
} yeet_media_audio_encoder_config;

// One unit found by framer_scan: an MP3 frame, an Ogg page, a FLAC frame...
#define YEET_MEDIA_AUDIO_FRAME_IS_HEADER 0x1u   // carries stream headers, no audio; a late joiner needs it first
typedef struct yeet_media_audio_frame_info {
    int64_t  frame_bytes;     // length of the unit, starting at the returned offset
    int64_t  samples;         // PCM frames (per channel) it plays for; 0 for a header unit
    int32_t  sample_rate;     // Hz; 0 if a header unit doesn't say
    int32_t  channels;        // 0 if a header unit doesn't say
    int32_t  bitrate_kbps;    // nominal, 0 if unknown
    uint32_t flags;           // YEET_MEDIA_AUDIO_FRAME_*
} yeet_media_audio_frame_info;

// ── The descriptor ───────────────────────────────────────────────────────────
// One per codec, static storage duration (it must outlive the program's use of it:
// the registry keeps the pointer and never copies or frees it). All strings are
// static UTF-8. Function pointers not covered by `capabilities` may be NULL.
//
// Instances (decoders, encoders, framers) are single-owner: one thread at a time,
// never concurrently. Different instances may be used on different threads at once,
// so a provider keeps no unsynchronised global mutable state. The close functions
// accept NULL, never fail, and may run on any thread.
typedef struct yeet_media_audio_codec_v1 {
    uint32_t    abi_version;     // YEET_MEDIA_AUDIO_CODEC_ABI
    uint32_t    struct_size;     // sizeof(yeet_media_audio_codec_v1)

    const char* id;              // unique, lowercase [a-z0-9_-]+, e.g. "mp3", "vorbis", "flac", "wav"
    const char* display_name;    // "MPEG-1/2 Audio Layer III"
    const char* version;         // the provider's version, e.g. "0.1.0"
    const char* mime_types;      // comma-separated, first is canonical: "audio/mpeg,audio/mp3"
    const char* extensions;      // comma-separated, no dot, lowercase: "mp3"
    const char* license;         // SPDX expression covering the provider's code, e.g. "MIT AND CC0-1.0"
    const char* patent_note;     // one line, or "": "MP3 patents expired 2017"
    uint32_t    capabilities;    // YEET_MEDIA_AUDIO_CODEC_CAN_*

    // How likely `data` (the first `len` bytes of a stream, at least 64 if the stream has
    // them) is this codec: 0 = no, 100 = certain. Pure function, never allocates, never
    // reads past len. Required.
    int32_t     (*probe)(const uint8_t* data, int64_t len);

    // Text for the last failure on this instance, or "" (never NULL). Valid until the
    // next call on the instance. Required.
    const char* (*last_error)(void* instance);

    // ── Decoder (CAN_DECODE) ─────────────────────────────────────────────────
    // open: NULL on failure. options: codec-specific "key=value;..." or NULL.
    void*       (*decoder_open)(const char* options);
    // Copy `len` bytes of compressed input. Any split of the stream into feeds must
    // decode to exactly the same PCM as one feed of the whole. Returns OK, E_FULL
    // (internal limit reached: read first), or an error.
    int32_t     (*decoder_feed)(void* dec, const uint8_t* data, int64_t len);
    // Decode into `out` (room for max_frames * channels samples; callers pass room for
    // at least 4608 frames * 8 channels). Returns frames written (0 = needs more input
    // or finished), or an error. Fills *info for a non-zero return. One call never mixes
    // formats: a sample-rate or channel change starts a new read. Recoverable corruption
    // is skipped (counted in skipped_bytes), never returned as an error.
    int64_t     (*decoder_read)(void* dec, int16_t* out, int64_t max_frames, yeet_media_audio_pcm_info* info);
    // No more input will come: later reads drain what is buffered, then return 0.
    int32_t     (*decoder_finish)(void* dec);
    // The next metadata tag found in the stream since the last call (ID3, Vorbis comment...),
    // as a Vorbis-comment-style key (uppercase: TITLE, ARTIST, ALBUM, DATE, TRACKNUMBER,
    // GENRE, COMMENT, or the codec's own) and value. Returns 1 and sets the pointers (valid
    // until the next call on dec), or 0 when there is none. May be NULL (no tags).
    int32_t     (*decoder_next_tag)(void* dec, const char** key, const char** value);
    // Input bytes skipped as junk or corrupt so far. May be NULL.
    int64_t     (*decoder_skipped_bytes)(void* dec);
    void        (*decoder_close)(void* dec);

    // ── Encoder (CAN_ENCODE) ─────────────────────────────────────────────────
    // open: NULL on failure (last_error(NULL) may explain an open failure).
    void*       (*encoder_open)(const yeet_media_audio_encoder_config* config);
    // Before the first write: a tag to embed, if the format carries tags. May be NULL.
    int32_t     (*encoder_set_tag)(void* enc, const char* key, const char* value);
    // Queue `frames` frames of interleaved S16 PCM in the opened format. Returns OK or an error.
    int32_t     (*encoder_write)(void* enc, const int16_t* pcm, int64_t frames);
    // Move up to `cap` bytes of finished output into `out`. Returns bytes written; 0 = none ready.
    // Output is always cut at unit boundaries when the codec has units (whole MP3 frames).
    int64_t     (*encoder_read)(void* enc, uint8_t* out, int64_t cap);
    // No more PCM: flush the tail (padding the last unit) so reads drain everything.
    int32_t     (*encoder_finish)(void* enc);
    // The bytes a listener joining mid-stream must receive before any unit (Ogg/Vorbis
    // header pages); written into out up to cap. Returns the full length (call again with
    // a larger buffer if it exceeds cap), 0 when the format needs none (MP3). May be NULL.
    int64_t     (*encoder_stream_header)(void* enc, uint8_t* out, int64_t cap);
    void        (*encoder_close)(void* enc);

    // ── Framer (CAN_FRAME) ───────────────────────────────────────────────────
    // Splits a compressed stream into its units without decoding: what a server needs to
    // pace a stream in real time and to start a late joiner at a unit boundary.
    void*       (*framer_open)(void);
    // Look for the next complete unit in data[0, len). Returns its offset (the bytes before
    // it are junk to drop) with *info filled, or -1 when no complete unit is in the buffer
    // yet (keep the bytes, add more, call again). A framer never fails on bad input: junk
    // shows up as a larger offset. It may keep state between calls (Ogg granule positions);
    // the caller always passes the buffer starting where the previous unit ended.
    int64_t     (*framer_scan)(void* fr, const uint8_t* data, int64_t len, yeet_media_audio_frame_info* info);
    // Forget state, e.g. at a new file. May be NULL.
    void        (*framer_reset)(void* fr);
    void        (*framer_close)(void* fr);
} yeet_media_audio_codec_v1;

// ── The registry (implemented by Yeet.Media.Audio) ───────────────────────────
// Thread-safe. `descriptor` points at a static yeet_media_audio_codec_v1 (passed as an
// opaque pointer so the ABI stays R2-shaped). Returns a YEET_MEDIA_AUDIO_CODEC_REG_* code.
int32_t     yeet_media_audio_codec_register(const void* descriptor);
// The descriptor registered under `id`, or NULL. For providers that build on another codec.
const void* yeet_media_audio_codec_find(const char* id);

#ifdef __cplusplus
}  // extern "C"
#endif
