// yeet_media_audio.cpp — DEV-4 audio playback (Linux).
//
// WAV decode is a self-contained RIFF parser with no third-party dependency; all
// supported sample formats are normalised to interleaved signed 16-bit. Playback
// uses ALSA (libasound) writing to the "default" PCM, which on a PipeWire/Pulse
// desktop is the compatibility device, so no higher-level client library is needed.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#include "yeet_media_audio.h"

#include <cerrno>
#include <cstring>
#include <cmath>
#include <new>
#include <mutex>
#include <cctype>
#include <thread>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <alsa/asoundlib.h>

namespace Yeet::Media::Audio {

// ── little-endian readers over a byte buffer ─────────────────────────────────
namespace {

uint16_t rd_u16(const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd_u32(const unsigned char* p) {
    return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24));
}

int16_t clamp_s16(int v) { return (int16_t)(v < -32768 ? -32768 : (v > 32767 ? 32767 : v)); }
// clamp BEFORE converting. A float sample may hold anything —
// 1e30, an infinity, a NaN — and converting a double that does not fit an int is undefined
// behaviour; on x86 it gave INT_MIN, so the loudest positive sample (and +infinity) came
// out as full-scale NEGATIVE. Out-of-range samples clip to full scale with their own sign;
// a NaN is silence.
int16_t float_to_s16(double f) {
    if (f != f) return 0;
    double s = f * 32767.0;
    if (s >= 32767.0)  return 32767;
    if (s <= -32768.0) return -32768;
    return clamp_s16((int)(s < 0 ? s - 0.5 : s + 0.5));
}

// Decode one source sample at byte offset `o` of width `bytes`, given the WAV
// audio format (1 = integer PCM, 3 = IEEE float), into S16.
int16_t sample_to_s16(const unsigned char* d, size_t o, int bytes, uint16_t fmt) {
    if (fmt == 3) {  // IEEE float
        if (bytes == 4) { float f;  ::std::memcpy(&f, d + o, 4); return float_to_s16(f); }
        if (bytes == 8) { double f; ::std::memcpy(&f, d + o, 8); return float_to_s16(f); }
        return 0;
    }
    // integer PCM
    switch (bytes) {
        case 1: return clamp_s16(((int)d[o] - 128) * 256);           // 8-bit is unsigned (multiply: << on a negative value is undefined before C++20)
        case 2: return (int16_t)rd_u16(d + o);                       // already S16 LE
        case 3: {                                                    // 24-bit signed LE
            int32_t v = d[o] | (d[o+1] << 8) | (d[o+2] << 16);
            if (v & 0x800000) v |= ~0xFFFFFF;                        // sign-extend
            return (int16_t)(v >> 8);
        }
        case 4: {                                                    // 32-bit signed LE
            int32_t v = (int32_t)rd_u32(d + o);
            return (int16_t)(v >> 16);
        }
        default: return 0;
    }
}

// read a whole file, and only a file. The decoders used an
// ifstream and "read until the end":
//   - a device or pipe has no end ("/dev/zero" read until memory was gone);
//   - a directory opens, then fails to read with a native std::ios_base::failure that no
//     typed Yeet catch sees;
//   - a NUL in the path named the file before the NUL (std::string -> C string).
// `who` is the selector, for the message. `limit` > 0 reads at most that many bytes.
::std::vector<unsigned char> read_regular_file(const ::std::string& path, const char* who, size_t limit = 0) {
    const ::std::string where = ::std::string("Audio.") + who + ": ";
    if (path.find('\0') != ::std::string::npos)
        throw ::Yeet::Core::Exception(where + "the path has a NUL byte in it");
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) throw ::Yeet::Core::Exception(where + "cannot open '" + path + "' (" + ::std::strerror(errno) + ")");
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        throw ::Yeet::Core::Exception(where + "'" + path + "' is not a regular file");
    }
    size_t want = static_cast<size_t>(st.st_size);
    if (limit && want > limit) want = limit;
    ::std::vector<unsigned char> buf;
    try { buf.resize(want); }
    catch (const ::std::bad_alloc&) {
        ::close(fd);
        throw ::Yeet::Core::Exception(where + "'" + path + "' is too large to load (" + ::std::to_string(want) + " bytes)");
    }
    size_t got = 0;
    while (got < want) {
        ssize_t r = ::read(fd, buf.data() + got, want - got);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { int e = errno; ::close(fd); throw ::Yeet::Core::Exception(where + "cannot read '" + path + "' (" + ::std::strerror(e) + ")"); }
        if (r == 0) break;                       // the file shrank meanwhile: use what is there
        got += static_cast<size_t>(r);
    }
    ::close(fd);
    buf.resize(got);
    return buf;
}

}  // namespace

// ── WAV parsing ──────────────────────────────────────────────────────────────
// NonNull (null-safety A): both decoders throw on failure, never return null.
::Yeet::Core::NonNull<AudioClip> AudioClip::fromWavFile(const ::std::string& path) {
    ::std::vector<unsigned char> buf = read_regular_file(path, "fromWavFile");
    if (buf.size() < 12 ||
        ::std::memcmp(buf.data(), "RIFF", 4) != 0 ||
        ::std::memcmp(buf.data() + 8, "WAVE", 4) != 0)
        throw ::Yeet::Core::Exception("Audio.fromWavFile: not a RIFF/WAVE file");

    uint16_t fmt = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    const unsigned char* dataPtr = nullptr;
    size_t dataLen = 0;
    bool haveFmt = false;

    // Walk sub-chunks: 4-byte id, 4-byte size, then payload (padded to even).
    size_t pos = 12;
    while (pos + 8 <= buf.size()) {
        const unsigned char* ch = buf.data() + pos;
        uint32_t sz = rd_u32(ch + 4);
        size_t body = pos + 8;
        if (body + sz > buf.size()) sz = (uint32_t)(buf.size() - body);  // tolerate truncation
        if (::std::memcmp(ch, "fmt ", 4) == 0 && sz >= 16) {
            const unsigned char* f = buf.data() + body;
            fmt = rd_u16(f); channels = rd_u16(f + 2); rate = rd_u32(f + 4); bits = rd_u16(f + 14);
            haveFmt = true;
            if (fmt == 0xFFFE && sz >= 26)   // WAVE_FORMAT_EXTENSIBLE: real format in the GUID's first word
                fmt = rd_u16(f + 24);
        } else if (::std::memcmp(ch, "data", 4) == 0) {
            dataPtr = buf.data() + body; dataLen = sz;
        }
        pos = body + sz + (sz & 1);   // chunks are word-aligned
    }

    if (!haveFmt || !dataPtr) throw ::Yeet::Core::Exception("Audio.fromWavFile: missing fmt/data chunk");
    if (channels == 0 || rate == 0)  throw ::Yeet::Core::Exception("Audio.fromWavFile: invalid format");
    if (fmt != 1 && fmt != 3)        throw ::Yeet::Core::Exception("Audio.fromWavFile: unsupported (compressed) WAV format");
    // only the sample sizes the decoder has a rule for. The check
    // used to be "1 to 8 bytes", and the rest decoded to something: 12-bit samples were read
    // as 8-bit (noise), 40-bit integers and 16-bit floats as silence — a clip of the right
    // length with the wrong sound, and no error.
    const bool depth_ok = (fmt == 1) ? (bits == 8 || bits == 16 || bits == 24 || bits == 32)
                                     : (bits == 32 || bits == 64);
    if (!depth_ok)
        throw ::Yeet::Core::Exception("Audio.fromWavFile: unsupported bit depth (" + ::std::to_string(bits) + "-bit "
                                      + (fmt == 1 ? "integer" : "float") + " samples)");
    // A-5: the rate is kept as an int; one that does not fit came out negative.
    if (rate > 0x7FFFFFFFu) throw ::Yeet::Core::Exception("Audio.fromWavFile: invalid format (sample rate " + ::std::to_string(rate) + ")");
    int bytesPer = bits / 8;

    size_t frameBytes = (size_t)bytesPer * channels;
    if (frameBytes == 0) throw ::Yeet::Core::Exception("Audio.fromWavFile: invalid block alignment");
    size_t frames = dataLen / frameBytes;

    const size_t N = frames * channels;
    ::std::vector<int16_t> out;
    try { out.resize(N); }
    catch (const ::std::bad_alloc&) {
        throw ::Yeet::Core::Exception("Audio.fromWavFile: '" + path + "' is too large to decode (" + ::std::to_string(N) + " samples)");
    }
    // Samples are contiguous (o = (fr*channels + c) * bytesPer), so decode as one flat run of N
    // samples and dispatch on the format ONCE rather than re-branching inside sample_to_s16 for
    // every sample. Same per-sample math, same output; just hoisted out of the hot loop.
    int16_t* o = out.data();
    const unsigned char* p = dataPtr;
    const size_t step = (size_t)bytesPer;
    if (fmt == 1 && bytesPer == 2) {
        for (size_t i = 0; i < N; ++i, p += step) o[i] = (int16_t)rd_u16(p);
    } else if (fmt == 1 && bytesPer == 3) {
        for (size_t i = 0; i < N; ++i, p += step) { int32_t v = p[0] | (p[1] << 8) | (p[2] << 16); if (v & 0x800000) v |= ~0xFFFFFF; o[i] = (int16_t)(v >> 8); }
    } else if (fmt == 1 && bytesPer == 4) {
        for (size_t i = 0; i < N; ++i, p += step) o[i] = (int16_t)((int32_t)rd_u32(p) >> 16);
    } else if (fmt == 1 && bytesPer == 1) {
        for (size_t i = 0; i < N; ++i, p += step) o[i] = clamp_s16(((int)p[0] - 128) * 256);
    } else {  // IEEE float (fmt == 3): 32- or 64-bit
        for (size_t i = 0; i < N; ++i) o[i] = sample_to_s16(dataPtr, i * step, bytesPer, fmt);
    }
    return ::std::make_shared<AudioClip>((int)rate, (int)channels, ::std::move(out));
}

::Yeet::Core::NonNull<AudioClip> AudioClip::fromFile(const ::std::string& path) {
    // Sniff and decode through the codec registry (the built-in "wav" plus any installed wad).
    ::std::vector<unsigned char> buf = read_regular_file(path, "fromFile");
    return fromBytes(buf);   // std::vector<unsigned char> is std::vector<uint8_t>
}

// ── ALSA playback ────────────────────────────────────────────────────────────
bool AudioClip::play() const {
    if (_samples.empty() || _channels <= 0) return false;

    snd_pcm_t* pcm = nullptr;
    if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0)
        return false;                          // no audio device — degrade quietly

    bool ok = false;
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    unsigned rate = (unsigned)_rate;
    if (snd_pcm_hw_params_any(pcm, hw) >= 0 &&
        snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) >= 0 &&
        snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) >= 0 &&
        snd_pcm_hw_params_set_channels(pcm, hw, (unsigned)_channels) >= 0 &&
        snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, 0) >= 0 &&
        snd_pcm_hw_params(pcm, hw) >= 0) {

        const int16_t* data = _samples.data();
        snd_pcm_uframes_t total = _samples.size() / (size_t)_channels;
        snd_pcm_uframes_t off = 0;
        ok = true;
        while (off < total) {
            snd_pcm_sframes_t n = snd_pcm_writei(pcm, data + off * _channels, total - off);
            if (n < 0) {
                n = snd_pcm_recover(pcm, (int)n, 1);   // recover from underrun
                if (n < 0) { ok = false; break; }
            } else {
                off += (snd_pcm_uframes_t)n;
            }
        }
        if (ok) snd_pcm_drain(pcm);
    }
    snd_pcm_close(pcm);
    return ok;
}

// ═══════════════════════════════════════════════════════════════════════════════
// Audio codec registry + built-in "wav" provider (AUDIO-CODECS-design.md §3–§5).
// Codecs are not part of the platform; this is the plumbing a codec wad plugs into.
// "wav" is built in as the reference provider so the platform's own tests need no wad.
// Drop 1: the wav provider decodes and frames (encode is drop 3).
// ═══════════════════════════════════════════════════════════════════════════════
namespace {

// ---- registry storage (anonymous: internal to this TU, reachable by the named
// reg_* functions and the views below) ----
::std::mutex&                                       reg_mutex() { static ::std::mutex m;  return m; }
::std::vector<const yeet_media_audio_codec_v1*>&    reg_list()  { static ::std::vector<const yeet_media_audio_codec_v1*> v; return v; }

bool id_ok(const char* id) {
    if (!id || !*id) return false;
    for (const char* p = id; *p; ++p) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return true;
}

// case-insensitive: does the comma-separated `list` contain `want` (trimmed, ';'-params dropped)?
bool csv_contains_ci(const char* list, const ::std::string& want) {
    if (!list) return false;
    ::std::string w;
    for (char c : want) { if (c == ';') break; if (c == ' ') continue; w += (char)::std::tolower((unsigned char)c); }
    if (w.empty()) return false;
    ::std::string cur;
    auto match = [&]{ return !cur.empty() && cur == w; };
    for (const char* p = list; ; ++p) {
        if (*p == ',' || *p == '\0') { if (match()) return true; cur.clear(); if (*p == '\0') break; }
        else if (*p != ' ') cur += (char)::std::tolower((unsigned char)*p);
    }
    return false;
}

void ensure_builtins();   // registers "wav" on first registry use (defined after the provider)

// Validate + store a descriptor. Caller holds reg_mutex().
int32_t reg_store_locked(const yeet_media_audio_codec_v1* d) {
    if (!d) return YEET_MEDIA_AUDIO_CODEC_REG_E_INVALID;
    if (d->abi_version != YEET_MEDIA_AUDIO_CODEC_ABI ||
        d->struct_size  <  sizeof(yeet_media_audio_codec_v1))
        return YEET_MEDIA_AUDIO_CODEC_REG_E_ABI;
    if (!id_ok(d->id) || !d->display_name || !d->version || !d->probe || !d->last_error)
        return YEET_MEDIA_AUDIO_CODEC_REG_E_INVALID;
    // a declared capability must have its functions
    if ((d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_DECODE) && (!d->decoder_open || !d->decoder_feed || !d->decoder_read || !d->decoder_finish || !d->decoder_close))
        return YEET_MEDIA_AUDIO_CODEC_REG_E_INVALID;
    if ((d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_ENCODE) && (!d->encoder_open || !d->encoder_write || !d->encoder_read || !d->encoder_finish || !d->encoder_close))
        return YEET_MEDIA_AUDIO_CODEC_REG_E_INVALID;
    if ((d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_FRAME) && (!d->framer_open || !d->framer_scan || !d->framer_close))
        return YEET_MEDIA_AUDIO_CODEC_REG_E_INVALID;
    for (const auto* e : reg_list()) {
        if (e == d) return YEET_MEDIA_AUDIO_CODEC_REG_ALREADY;              // same descriptor again
        if (::std::strcmp(e->id, d->id) == 0) return YEET_MEDIA_AUDIO_CODEC_REG_E_ID;  // id taken
    }
    reg_list().push_back(d);
    return YEET_MEDIA_AUDIO_CODEC_REG_OK;
}

// Lookups used by the views. Each takes the lock and ensures the built-ins are present.
const yeet_media_audio_codec_v1* find_by_id(const ::std::string& id) {
    ::std::lock_guard<::std::mutex> g(reg_mutex()); ensure_builtins();
    for (const auto* e : reg_list()) if (id == e->id) return e;
    return nullptr;
}
const yeet_media_audio_codec_v1* find_by_mime(const ::std::string& mime) {
    ::std::lock_guard<::std::mutex> g(reg_mutex()); ensure_builtins();
    for (const auto* e : reg_list()) if (csv_contains_ci(e->mime_types, mime)) return e;
    return nullptr;
}
const yeet_media_audio_codec_v1* find_by_ext(const ::std::string& ext) {
    ::std::string e2 = (!ext.empty() && ext[0] == '.') ? ext.substr(1) : ext;
    ::std::lock_guard<::std::mutex> g(reg_mutex()); ensure_builtins();
    for (const auto* e : reg_list()) if (csv_contains_ci(e->extensions, e2)) return e;
    return nullptr;
}
const yeet_media_audio_codec_v1* find_by_sniff(const uint8_t* data, int64_t len) {
    ::std::lock_guard<::std::mutex> g(reg_mutex()); ensure_builtins();
    const yeet_media_audio_codec_v1* best = nullptr; int32_t bestScore = 49;   // need >= 50
    for (const auto* e : reg_list()) {
        int32_t s = e->probe ? e->probe(data, len) : 0;
        if (s > bestScore) { bestScore = s; best = e; }                        // ties keep the earlier registration
    }
    return best;
}

// ── built-in "wav" provider ──────────────────────────────────────────────────
// All functions are static (file-internal): the descriptor is the only thing the
// registry holds. last_error reads a common first member, so it works for a decoder
// or a framer instance alike.
struct WavInst { ::std::string err; };   // common base, offset 0

struct WavFmt { uint16_t fmt = 0, channels = 0, bits = 0; uint32_t rate = 0; int bytesPer = 0; int64_t dataStart = -1; };

// Parse buf[0,len) far enough to locate the data chunk. 1 = parsed, 0 = need more, -1 = bad.
int wav_try_parse(const uint8_t* buf, int64_t len, WavFmt* out, const char** err) {
    if (len < 12) return 0;
    if (::std::memcmp(buf, "RIFF", 4) != 0 || ::std::memcmp(buf + 8, "WAVE", 4) != 0) { *err = "not a RIFF/WAVE stream"; return -1; }
    bool haveFmt = false; WavFmt f;
    int64_t pos = 12;
    for (;;) {
        if (pos + 8 > len) return 0;
        const uint8_t* ch = buf + pos;
        uint32_t sz = rd_u32(ch + 4);
        int64_t body = pos + 8;
        if (::std::memcmp(ch, "fmt ", 4) == 0) {
            if (sz < 16) { *err = "short fmt chunk"; return -1; }
            if (body + 16 > len) return 0;
            const uint8_t* p = buf + body;
            f.fmt = rd_u16(p); f.channels = rd_u16(p + 2); f.rate = rd_u32(p + 4); f.bits = rd_u16(p + 14);
            if (f.fmt == 0xFFFE) { if (body + 26 > len) return 0; f.fmt = rd_u16(p + 24); }
            haveFmt = true;
        } else if (::std::memcmp(ch, "data", 4) == 0) {
            if (!haveFmt) { *err = "data chunk before fmt"; return -1; }
            // the ABI caps decoded PCM at 8 channels and callers size a
            // fixed max_frames*8 output buffer accordingly; channels came straight from the fmt
            // chunk with only a non-zero check, so a crafted WAV (e.g. 65535 channels) made
            // wav_dec_read write n*channels samples past that buffer — an attacker-controlled heap
            // overflow reachable from fromFile:/fromBytes:. Refuse >8 here (matches fromPcm/open/encode).
            if (f.channels == 0 || f.channels > 8 || f.rate == 0 || f.rate > 0x7FFFFFFFu) { *err = "invalid WAV format"; return -1; }
            bool depth_ok = (f.fmt == 1) ? (f.bits == 8 || f.bits == 16 || f.bits == 24 || f.bits == 32)
                          : (f.fmt == 3) ? (f.bits == 32 || f.bits == 64) : false;
            if (!depth_ok) { *err = "unsupported WAV sample format"; return -1; }
            f.bytesPer = f.bits / 8; f.dataStart = body; *out = f; return 1;
        }
        int64_t next = body + sz + (sz & 1);
        if (next <= pos) { *err = "malformed WAV chunk"; return -1; }   // 0-size / overflow guard
        pos = next;
    }
}

// decoder
struct WavDec : WavInst {
    ::std::vector<uint8_t> buf; int64_t readPos = 0;
    bool parsed = false, failed = false; WavFmt f;
};
int32_t wav_probe(const uint8_t* d, int64_t len) {
    if (len >= 12 && ::std::memcmp(d, "RIFF", 4) == 0 && ::std::memcmp(d + 8, "WAVE", 4) == 0) return 100;
    return 0;
}
const char* wav_last_error(void* inst) { WavInst* w = (WavInst*)inst; return (w && !w->err.empty()) ? w->err.c_str() : ""; }
void* wav_dec_open(const char*) { return new (::std::nothrow) WavDec(); }
int32_t wav_dec_feed(void* v, const uint8_t* data, int64_t len) {
    WavDec* d = (WavDec*)v; if (!d || len < 0) return YEET_MEDIA_AUDIO_CODEC_E_INVALID;
    if (d->failed) return YEET_MEDIA_AUDIO_CODEC_E_STATE;
    if (len > 0 && data) d->buf.insert(d->buf.end(), data, data + len);
    return YEET_MEDIA_AUDIO_CODEC_OK;
}
int64_t wav_dec_read(void* v, int16_t* out, int64_t max_frames, yeet_media_audio_pcm_info* info) {
    WavDec* d = (WavDec*)v; if (!d || !out || max_frames <= 0) return YEET_MEDIA_AUDIO_CODEC_E_INVALID;
    if (d->failed) return YEET_MEDIA_AUDIO_CODEC_E_STATE;
    if (!d->parsed) {
        const char* e = "bad WAV";
        int r = wav_try_parse(d->buf.data(), (int64_t)d->buf.size(), &d->f, &e);
        if (r < 0) { d->failed = true; d->err = e; return YEET_MEDIA_AUDIO_CODEC_E_CORRUPT; }
        if (r == 0) return 0;
        d->parsed = true; d->readPos = d->f.dataStart;
    }
    int64_t frameBytes = (int64_t)d->f.bytesPer * d->f.channels;
    if (frameBytes <= 0) { d->failed = true; d->err = "invalid WAV frame size"; return YEET_MEDIA_AUDIO_CODEC_E_CORRUPT; }
    int64_t avail = ((int64_t)d->buf.size() - d->readPos) / frameBytes;
    if (avail <= 0) return 0;
    int64_t n = avail < max_frames ? avail : max_frames;
    for (int64_t fr = 0; fr < n; ++fr)
        for (int c = 0; c < d->f.channels; ++c) {
            int64_t o = d->readPos + fr * frameBytes + (int64_t)c * d->f.bytesPer;
            out[fr * d->f.channels + c] = sample_to_s16(d->buf.data(), (size_t)o, d->f.bytesPer, d->f.fmt);
        }
    d->readPos += n * frameBytes;
    if (info) { info->sample_rate = (int32_t)d->f.rate; info->channels = (int32_t)d->f.channels; }
    if (d->readPos > (1 << 20)) { d->buf.erase(d->buf.begin(), d->buf.begin() + d->readPos); d->readPos = 0; }  // bound memory
    return n;
}
int32_t wav_dec_finish(void*) { return YEET_MEDIA_AUDIO_CODEC_OK; }   // reads already drain what is buffered
void    wav_dec_close(void* v) { delete (WavDec*)v; }

// framer: a header unit, then PCM units of up to UNIT_FRAMES frames each.
struct WavFramer : WavInst { bool headerDone = false; WavFmt f; };
void* wav_fr_open(void) { return new (::std::nothrow) WavFramer(); }
int64_t wav_fr_scan(void* v, const uint8_t* data, int64_t len, yeet_media_audio_frame_info* info) {
    WavFramer* fr = (WavFramer*)v; if (!fr || !info || len < 0) return -1;
    if (!fr->headerDone) {
        const char* e = "bad WAV";
        int r = wav_try_parse(data, len, &fr->f, &e);
        if (r <= 0) return -1;                         // need more (or bad: a framer never errors, just waits)
        info->frame_bytes = fr->f.dataStart; info->samples = 0;
        info->sample_rate = (int32_t)fr->f.rate; info->channels = (int32_t)fr->f.channels;
        info->bitrate_kbps = 0; info->flags = YEET_MEDIA_AUDIO_FRAME_IS_HEADER;
        fr->headerDone = true;
        return 0;                                      // the header unit starts at offset 0
    }
    int64_t frameBytes = (int64_t)fr->f.bytesPer * fr->f.channels;
    if (frameBytes <= 0) return -1;
    const int64_t UNIT_FRAMES = 1152;
    int64_t avail = len / frameBytes;
    if (avail <= 0) return -1;
    int64_t n = avail < UNIT_FRAMES ? avail : UNIT_FRAMES;
    info->frame_bytes = n * frameBytes; info->samples = n;
    info->sample_rate = (int32_t)fr->f.rate; info->channels = (int32_t)fr->f.channels;
    info->bitrate_kbps = 0; info->flags = 0;
    return 0;
}
void wav_fr_reset(void* v) { WavFramer* fr = (WavFramer*)v; if (fr) { fr->headerDone = false; fr->f = WavFmt{}; } }
void wav_fr_close(void* v) { delete (WavFramer*)v; }

// encoder: accumulate interleaved S16 PCM, emit a RIFF/WAVE PCM file. WAV carries the data
// size in its header, so the reference encoder buffers until finish() and only then can reads
// drain a correctly-sized file (a live stream wants a framed codec, not WAV). Reads after
// finish are chunk-size invariant: the full file is built once and copied out in any slices.
struct WavEnc : WavInst {
    int rate = 0, channels = 0;
    ::std::vector<uint8_t> data;     // raw interleaved S16LE PCM
    ::std::vector<uint8_t> out;      // the whole RIFF/WAVE file, built at finish
    size_t outPos = 0;
    bool finished = false, failed = false;
};
void* wav_enc_open(const yeet_media_audio_encoder_config* c) {
    if (!c || c->sample_rate <= 0 || c->channels <= 0 || c->channels > 8) return nullptr;
    WavEnc* e = new (::std::nothrow) WavEnc();
    if (e) { e->rate = c->sample_rate; e->channels = c->channels; }
    return e;
}
int32_t wav_enc_write(void* v, const int16_t* pcm, int64_t frames) {
    WavEnc* e = (WavEnc*)v; if (!e || frames < 0 || (frames > 0 && !pcm)) return YEET_MEDIA_AUDIO_CODEC_E_INVALID;
    if (e->failed || e->finished) return YEET_MEDIA_AUDIO_CODEC_E_STATE;
    size_t n = (size_t)frames * (size_t)e->channels;
    size_t base = e->data.size();
    e->data.resize(base + n * 2);
    for (size_t i = 0; i < n; ++i) { uint16_t s = (uint16_t)pcm[i]; e->data[base + 2 * i] = (uint8_t)(s & 0xFF); e->data[base + 2 * i + 1] = (uint8_t)(s >> 8); }
    return YEET_MEDIA_AUDIO_CODEC_OK;
}
void wav_enc_build(WavEnc* e) {
    uint32_t dataSize = (uint32_t)e->data.size();
    uint32_t byteRate = (uint32_t)e->rate * (uint32_t)e->channels * 2u;
    uint16_t blockAlign = (uint16_t)(e->channels * 2);
    e->out.clear(); e->out.reserve(44 + (size_t)dataSize);
    auto p8  = [&](uint8_t b) { e->out.push_back(b); };
    auto p16 = [&](uint16_t v) { p8((uint8_t)(v & 0xFF)); p8((uint8_t)(v >> 8)); };
    auto p32 = [&](uint32_t v) { p8((uint8_t)(v & 0xFF)); p8((uint8_t)((v >> 8) & 0xFF)); p8((uint8_t)((v >> 16) & 0xFF)); p8((uint8_t)((v >> 24) & 0xFF)); };
    auto ps  = [&](const char* s) { for (int i = 0; i < 4; ++i) p8((uint8_t)s[i]); };
    ps("RIFF"); p32(36u + dataSize); ps("WAVE");
    ps("fmt "); p32(16u); p16(1); p16((uint16_t)e->channels); p32((uint32_t)e->rate); p32(byteRate); p16(blockAlign); p16(16);
    ps("data"); p32(dataSize);
    e->out.insert(e->out.end(), e->data.begin(), e->data.end());
}
int32_t wav_enc_finish(void* v) {
    WavEnc* e = (WavEnc*)v; if (!e) return YEET_MEDIA_AUDIO_CODEC_E_INVALID;
    if (e->failed) return YEET_MEDIA_AUDIO_CODEC_E_STATE;
    if (!e->finished) { wav_enc_build(e); e->finished = true; }
    return YEET_MEDIA_AUDIO_CODEC_OK;
}
int64_t wav_enc_read(void* v, uint8_t* out, int64_t cap) {
    WavEnc* e = (WavEnc*)v; if (!e || !out || cap < 0) return YEET_MEDIA_AUDIO_CODEC_E_INVALID;
    if (e->failed) return YEET_MEDIA_AUDIO_CODEC_E_STATE;
    if (!e->finished) return 0;                          // nothing until the final sizes are known
    int64_t remain = (int64_t)e->out.size() - (int64_t)e->outPos;
    if (remain <= 0) return 0;
    int64_t n = remain < cap ? remain : cap;
    if (n > 0) ::std::memcpy(out, e->out.data() + e->outPos, (size_t)n);
    e->outPos += (size_t)n;
    return n;
}
void wav_enc_close(void* v) { delete (WavEnc*)v; }

const yeet_media_audio_codec_v1 g_wav_codec = {
    /* abi_version */ YEET_MEDIA_AUDIO_CODEC_ABI,
    /* struct_size */ (uint32_t)sizeof(yeet_media_audio_codec_v1),
    /* id          */ "wav",
    /* display_name*/ "Waveform Audio (RIFF/PCM)",
    /* version     */ "1.0.0",
    /* mime_types  */ "audio/wav,audio/x-wav,audio/wave",
    /* extensions  */ "wav,wave",
    /* license     */ "GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0",
    /* patent_note */ "",
    /* capabilities*/ YEET_MEDIA_AUDIO_CODEC_CAN_DECODE | YEET_MEDIA_AUDIO_CODEC_CAN_ENCODE | YEET_MEDIA_AUDIO_CODEC_CAN_FRAME,
    /* probe       */ wav_probe,
    /* last_error  */ wav_last_error,
    /* decoder_open*/ wav_dec_open,
    /* decoder_feed*/ wav_dec_feed,
    /* decoder_read*/ wav_dec_read,
    /* decoder_finish*/ wav_dec_finish,
    /* decoder_next_tag*/ nullptr,
    /* decoder_skipped_bytes*/ nullptr,
    /* decoder_close*/ wav_dec_close,
    /* encoder_open*/ wav_enc_open, /* encoder_set_tag*/ nullptr, /* encoder_write*/ wav_enc_write,
    /* encoder_read*/ wav_enc_read, /* encoder_finish*/ wav_enc_finish, /* encoder_stream_header*/ nullptr, /* encoder_close*/ wav_enc_close,
    /* framer_open */ wav_fr_open,
    /* framer_scan */ wav_fr_scan,
    /* framer_reset*/ wav_fr_reset,
    /* framer_close*/ wav_fr_close,
};

void ensure_builtins() {   // caller holds reg_mutex()
    static bool done = false;
    if (done) return;
    done = true;                       // set first: reg_store_locked must not recurse via ensure
    reg_store_locked(&g_wav_codec);
}

}  // anonymous namespace

// ---- registry entry points (named; used by the extern "C" wrappers below) ----
int32_t reg_do_register(const void* descriptor) {
    ::std::lock_guard<::std::mutex> g(reg_mutex());
    ensure_builtins();
    return reg_store_locked((const yeet_media_audio_codec_v1*)descriptor);
}
const void* reg_do_find(const char* id) {
    if (!id) return nullptr;
    ::std::lock_guard<::std::mutex> g(reg_mutex());
    ensure_builtins();
    for (const auto* e : reg_list()) if (::std::strcmp(e->id, id) == 0) return e;
    return nullptr;
}

// ═══════════════════════════════════════════════════════════════════════════════
// Yeet surface: AudioCodecs / AudioDecoder / AudioFramer
// ═══════════════════════════════════════════════════════════════════════════════
namespace {
const yeet_media_audio_codec_v1* as_codec(const void* p) { return (const yeet_media_audio_codec_v1*)p; }
}

::std::vector<::std::string> AudioCodecs::installed() {
    ::std::lock_guard<::std::mutex> g(reg_mutex()); ensure_builtins();
    ::std::vector<::std::string> ids; for (const auto* e : reg_list()) ids.push_back(e->id); return ids;
}
bool AudioCodecs::canDecode(const ::std::string& id) { auto* d = find_by_id(id); return d && (d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_DECODE); }
bool AudioCodecs::canEncode(const ::std::string& id) { auto* d = find_by_id(id); return d && (d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_ENCODE); }
bool AudioCodecs::canFrame (const ::std::string& id) { auto* d = find_by_id(id); return d && (d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_FRAME); }
::std::string AudioCodecs::idForMimeType(const ::std::string& mime) { auto* d = find_by_mime(mime); return d ? d->id : ""; }
::std::string AudioCodecs::idForExtension(const ::std::string& ext) { auto* d = find_by_ext(ext); return d ? d->id : ""; }
::std::string AudioCodecs::sniff(const ::Yeet::Core::Bytes& head_bytes) { const ::std::vector<uint8_t>& head = head_bytes._buf; auto* d = find_by_sniff(head.data(), (int64_t)head.size()); return d ? d->id : ""; }
::std::string AudioCodecs::nameOf(const ::std::string& id)      { auto* d = find_by_id(id); return (d && d->display_name) ? d->display_name : ""; }
::std::string AudioCodecs::mimeTypeOf(const ::std::string& id)  { auto* d = find_by_id(id); if (!d || !d->mime_types) return ""; const char* c = d->mime_types; const char* comma = ::std::strchr(c, ','); return comma ? ::std::string(c, comma - c) : ::std::string(c); }
::std::string AudioCodecs::licenseOf(const ::std::string& id)   { auto* d = find_by_id(id); return (d && d->license) ? d->license : ""; }
::std::string AudioCodecs::patentNoteOf(const ::std::string& id){ auto* d = find_by_id(id); return (d && d->patent_note) ? d->patent_note : ""; }

// ---- AudioDecoder ----
::Yeet::Core::NonNull<AudioDecoder> AudioDecoder::openFor(const ::std::string& id) { return openForOptions(id, ""); }
::Yeet::Core::NonNull<AudioDecoder> AudioDecoder::openForOptions(const ::std::string& id, const ::std::string& options) {
    const auto* d = find_by_id(id);
    if (!d) throw AudioCodecException("AudioDecoder.openFor: no codec '" + id + "' is installed");
    if (!(d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_DECODE)) throw AudioCodecException("AudioDecoder.openFor: codec '" + id + "' cannot decode");
    void* inst = d->decoder_open(options.empty() ? nullptr : options.c_str());
    if (!inst) throw AudioCodecException("AudioDecoder.openFor: codec '" + id + "' failed to open");
    auto dec = ::std::make_shared<AudioDecoder>(); dec->_inst = inst; dec->_desc = d; return dec;
}
void AudioDecoder::feed(const ::Yeet::Core::Bytes& data_bytes) { const ::std::vector<uint8_t>& data = data_bytes._buf;
    if (!_inst) throw AudioCodecException("AudioDecoder.feed: the decoder is closed");
    const auto* d = as_codec(_desc);
    int32_t r = d->decoder_feed(_inst, data.data(), (int64_t)data.size());
    if (r == YEET_MEDIA_AUDIO_CODEC_E_FULL) throw AudioCodecException("AudioDecoder.feed: input buffer full — read before feeding more");
    if (r < 0) throw AudioCodecException(::std::string("AudioDecoder.feed: ") + d->last_error(_inst));
}
::Yeet::Core::Bytes AudioDecoder::read() {
    if (!_inst) throw AudioCodecException("AudioDecoder.read: the decoder is closed");
    const auto* d = as_codec(_desc);
    const int64_t MAXF = 4608;                                   // ABI: caller gives room for >= 4608 frames * 8 ch
    // Reused per-thread scratch: fixed size, so this allocates+zeroes once per thread instead
    // of ~72 KiB on every read. Only the first `samples` are copied into the returned Bytes, so
    // stale contents past that never matter.
    static thread_local ::std::vector<int16_t> tmp((size_t)MAXF * 8);
    yeet_media_audio_pcm_info info{};
    int64_t n = d->decoder_read(_inst, tmp.data(), MAXF, &info);
    if (n < 0) throw AudioCodecException(::std::string("AudioDecoder.read: ") + d->last_error(_inst));
    if (n == 0) return {};
    _rate = info.sample_rate; _channels = info.channels;
    size_t samples = (size_t)n * (info.channels > 0 ? info.channels : 0);
    ::std::vector<uint8_t> out(samples * sizeof(int16_t));
    if (samples) ::std::memcpy(out.data(), tmp.data(), samples * sizeof(int16_t));
    return out;
}
void AudioDecoder::finish() { if (_inst) { as_codec(_desc)->decoder_finish(_inst); _finished = true; } }
::std::string AudioDecoder::takeTag() {
    if (!_inst) return "";
    const auto* d = as_codec(_desc); if (!d->decoder_next_tag) return "";
    const char* k = nullptr; const char* v = nullptr;
    if (d->decoder_next_tag(_inst, &k, &v) == 1 && k && v) return ::std::string(k) + "=" + v;
    return "";
}
int64_t AudioDecoder::skippedBytes() const { if (!_inst) return 0; const auto* d = as_codec(_desc); return d->decoder_skipped_bytes ? d->decoder_skipped_bytes(_inst) : 0; }
void AudioDecoder::close() { if (_inst) { as_codec(_desc)->decoder_close(_inst); _inst = nullptr; } }
AudioDecoder::~AudioDecoder() { close(); }

// ---- AudioFramer ----
::Yeet::Core::NonNull<AudioFramer> AudioFramer::openFor(const ::std::string& id) {
    const auto* d = find_by_id(id);
    if (!d) throw AudioCodecException("AudioFramer.openFor: no codec '" + id + "' is installed");
    if (!(d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_FRAME)) throw AudioCodecException("AudioFramer.openFor: codec '" + id + "' cannot frame");
    void* inst = d->framer_open();
    if (!inst) throw AudioCodecException("AudioFramer.openFor: codec '" + id + "' failed to open");
    auto fr = ::std::make_shared<AudioFramer>(); fr->_inst = inst; fr->_desc = d; return fr;
}
void AudioFramer::feed(const ::Yeet::Core::Bytes& data_bytes) { const ::std::vector<uint8_t>& data = data_bytes._buf;
    if (!_inst) throw AudioCodecException("AudioFramer.feed: the framer is closed");
    if (!data.empty()) _tail.insert(_tail.end(), data.begin(), data.end());
}
::Yeet::Core::Bytes AudioFramer::next() {
    if (!_inst) throw AudioCodecException("AudioFramer.next: the framer is closed");
    const auto* d = as_codec(_desc);
    yeet_media_audio_frame_info info{};
    // Scan from the read cursor, not the vector's front: consuming a unit only advances
    // _tailRd, so pulling N units out of one fed buffer is O(total) rather than O(N*total)
    // (the old _tail.erase(begin,...) shifted the whole remaining tail on every unit).
    const uint8_t* base = _tail.data() + _tailRd;
    int64_t avail = (int64_t)_tail.size() - (int64_t)_tailRd;
    int64_t off = d->framer_scan(_inst, base, avail, &info);
    if (off < 0) return {};                                   // no complete unit yet
    if (info.frame_bytes <= 0) return {};
    int64_t end = off + info.frame_bytes;
    if (end > avail) return {};                               // defensive: unit not fully buffered
    if (off > 0) _skipped += off;                             // junk before the unit is dropped
    ::std::vector<uint8_t> unit(base + off, base + end);
    _last = info;
    _tailRd += (size_t)end;                                   // consume through the unit (no shifting)
    // Amortised compaction: reclaim the consumed front once it grows past ~1 MiB, so one
    // shift covers many units instead of one shift per unit. Keeps memory bounded as before.
    if (_tailRd > (size_t(1) << 20)) { _tail.erase(_tail.begin(), _tail.begin() + _tailRd); _tailRd = 0; }
    return unit;
}
void AudioFramer::reset() { if (_inst) { const auto* d = as_codec(_desc); if (d->framer_reset) d->framer_reset(_inst); } _tail.clear(); _tailRd = 0; _last = yeet_media_audio_frame_info{}; _skipped = 0; }
void AudioFramer::close() { if (_inst) { as_codec(_desc)->framer_close(_inst); _inst = nullptr; } }
AudioFramer::~AudioFramer() { close(); }

// ---- AudioEncoder ----
::Yeet::Core::NonNull<AudioEncoder> AudioEncoder::openFor(const ::std::string& id, int64_t sampleRate, int64_t channels) {
    return openForBitrate(id, sampleRate, channels, 0);
}
::Yeet::Core::NonNull<AudioEncoder> AudioEncoder::openForBitrate(const ::std::string& id, int64_t sampleRate, int64_t channels, int64_t bitrateKbps) {
    const auto* d = find_by_id(id);
    if (!d) throw AudioCodecException("AudioEncoder.openFor: no codec '" + id + "' is installed");
    if (!(d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_ENCODE)) throw AudioCodecException("AudioEncoder.openFor: codec '" + id + "' cannot encode");
    yeet_media_audio_encoder_config cfg{};
    cfg.sample_rate  = ::Yeet::Core::yeet_narrow_int(sampleRate, "AudioEncoder.openFor: sampleRate");
    cfg.channels     = ::Yeet::Core::yeet_narrow_int(channels, "AudioEncoder.openFor: channels");
    cfg.bitrate_kbps = ::Yeet::Core::yeet_narrow_int(bitrateKbps, "AudioEncoder.openFor: bitrateKbps");
    cfg.quality = -1; cfg.options = nullptr;
    if (cfg.sample_rate <= 0 || cfg.channels <= 0) throw AudioCodecException("AudioEncoder.openFor: sample rate and channel count must be positive");
    void* inst = d->encoder_open(&cfg);
    if (!inst) throw AudioCodecException("AudioEncoder.openFor: codec '" + id + "' failed to open the encoder");
    auto e = ::std::make_shared<AudioEncoder>(); e->_inst = inst; e->_desc = d; e->_channels = (int)cfg.channels; return e;
}
void AudioEncoder::setTag(const ::std::string& key, const ::std::string& value) {
    if (!_inst) throw AudioCodecException("AudioEncoder.setTag: the encoder is closed");
    const auto* d = as_codec(_desc);
    if (d->encoder_set_tag) d->encoder_set_tag(_inst, key.c_str(), value.c_str());
}
void AudioEncoder::write(const ::Yeet::Core::Bytes& pcm_bytes) { const ::std::vector<uint8_t>& pcm = pcm_bytes._buf;
    if (!_inst) throw AudioCodecException("AudioEncoder.write: the encoder is closed");
    if (_finished) throw AudioCodecException("AudioEncoder.write: write after finish");
    const auto* d = as_codec(_desc);
    size_t frameBytes = (size_t)(_channels > 0 ? _channels : 1) * sizeof(int16_t);
    if (_channels <= 0 || (pcm.size() % frameBytes) != 0) throw AudioCodecException("AudioEncoder.write: PCM is not a whole number of frames");
    int64_t frames = (int64_t)(pcm.size() / frameBytes);
    int32_t r = d->encoder_write(_inst, reinterpret_cast<const int16_t*>(pcm.data()), frames);
    if (r < 0) throw AudioCodecException(::std::string("AudioEncoder.write: ") + d->last_error(_inst));
}
::Yeet::Core::Bytes AudioEncoder::read() {
    if (!_inst) throw AudioCodecException("AudioEncoder.read: the encoder is closed");
    const auto* d = as_codec(_desc);
    // Reused per-thread scratch for the provider read: avoids allocating and zero-filling 64 KiB
    // on every call. The returned Bytes still owns a tight copy of just the n bytes produced
    // (the old code moved out a 64 KiB-capacity buffer even when n was tiny).
    static thread_local ::std::vector<uint8_t> scratch;
    if (scratch.size() < 65536) scratch.resize(65536);
    int64_t n = d->encoder_read(_inst, scratch.data(), (int64_t)scratch.size());
    if (n < 0) throw AudioCodecException(::std::string("AudioEncoder.read: ") + d->last_error(_inst));
    if (n <= 0) return {};
    return ::std::vector<uint8_t>(scratch.data(), scratch.data() + n);
}
void AudioEncoder::finish() {
    if (!_inst) throw AudioCodecException("AudioEncoder.finish: the encoder is closed");
    const auto* d = as_codec(_desc);
    if (d->encoder_finish(_inst) < 0) throw AudioCodecException(::std::string("AudioEncoder.finish: ") + d->last_error(_inst));
    _finished = true;
}
::Yeet::Core::Bytes AudioEncoder::streamHeader() {
    if (!_inst) throw AudioCodecException("AudioEncoder.streamHeader: the encoder is closed");
    const auto* d = as_codec(_desc);
    if (!d->encoder_stream_header) return {};
    int64_t need = d->encoder_stream_header(_inst, nullptr, 0);
    if (need <= 0) return {};
    ::std::vector<uint8_t> h((size_t)need);
    int64_t got = d->encoder_stream_header(_inst, h.data(), need);
    if (got < 0) throw AudioCodecException(::std::string("AudioEncoder.streamHeader: ") + d->last_error(_inst));
    h.resize((size_t)(got > 0 ? got : 0));
    return h;
}
void AudioEncoder::close() { if (_inst) { as_codec(_desc)->encoder_close(_inst); _inst = nullptr; } }
AudioEncoder::~AudioEncoder() { close(); }

// ---- AudioClip registry-backed factories ----
namespace {
// Decode a whole compressed buffer through the registry (sniff → decoder → drain).
::Yeet::Core::NonNull<AudioClip> decode_all(const ::std::vector<uint8_t>& data, const char* who) {
    const ::std::string where = ::std::string("Audio.") + who + ": ";
    const auto* d = find_by_sniff(data.data(), (int64_t)data.size());
    if (!d) {
        ::std::string ids; { ::std::lock_guard<::std::mutex> g(reg_mutex()); ensure_builtins(); for (const auto* e : reg_list()) { if (!ids.empty()) ids += ", "; ids += e->id; } }
        throw AudioCodecException(where + "unrecognised audio: no installed codec recognises it (installed: " + ids + ")");
    }
    void* inst = d->decoder_open(nullptr);
    if (!inst) throw AudioCodecException(where + "codec '" + d->id + "' failed to open");
    ::std::vector<int16_t> pcm; int rate = 0, ch = 0;
    int32_t fr = d->decoder_feed(inst, data.data(), (int64_t)data.size());
    if (fr < 0) { ::std::string e = d->last_error(inst); d->decoder_close(inst); throw AudioCodecException(where + e); }
    d->decoder_finish(inst);
    ::std::vector<int16_t> tmp((size_t)4608 * 8);
    for (;;) {
        yeet_media_audio_pcm_info info{};
        int64_t n = d->decoder_read(inst, tmp.data(), 4608, &info);
        if (n < 0) { ::std::string e = d->last_error(inst); d->decoder_close(inst); throw AudioCodecException(where + e); }
        if (n == 0) break;
        if (rate == 0) { rate = info.sample_rate; ch = info.channels; }
        pcm.insert(pcm.end(), tmp.begin(), tmp.begin() + (size_t)n * info.channels);
    }
    d->decoder_close(inst);
    if (ch == 0 || rate == 0) throw AudioCodecException(where + "codec '" + d->id + "' produced no audio");
    return ::std::make_shared<AudioClip>(rate, ch, ::std::move(pcm));
}
}  // anon

::Yeet::Core::NonNull<AudioClip> AudioClip::fromBytes(const ::Yeet::Core::Bytes& data_bytes) { const ::std::vector<uint8_t>& data = data_bytes._buf; return decode_all(data, "fromBytes"); }
::Yeet::Core::NonNull<AudioClip> AudioClip::fromPcm(const ::Yeet::Core::Bytes& pcm_bytes, int64_t sampleRate, int64_t channels) {
    const ::std::vector<uint8_t>& pcm = pcm_bytes._buf;
    if (sampleRate <= 0 || channels <= 0) throw AudioCodecException("Audio.fromPcm: sample rate and channel count must be positive");
    if (sampleRate > 1000000 || channels > 8) throw AudioCodecException("Audio.fromPcm: sample rate above 1000000 Hz or more than 8 channels");
    if ((pcm.size() % ((size_t)channels * sizeof(int16_t))) != 0) throw AudioCodecException("Audio.fromPcm: the byte count is not a whole number of frames (2 bytes x channels)");
    ::std::vector<int16_t> samples(pcm.size() / sizeof(int16_t));
    for (size_t i = 0; i < samples.size(); ++i)   // S16LE, independent of host byte order
        samples[i] = (int16_t)(uint16_t)(pcm[2 * i] | ((uint16_t)pcm[2 * i + 1] << 8));
    return ::std::make_shared<AudioClip>(static_cast<int>(sampleRate), static_cast<int>(channels), ::std::move(samples));
}
::Yeet::Core::Bytes AudioClip::pcm() const {
    ::std::vector<uint8_t> out(_samples.size() * sizeof(int16_t));
    if (!_samples.empty()) ::std::memcpy(out.data(), _samples.data(), out.size());
    return out;
}
::Yeet::Core::Bytes AudioClip::encodeWith(const ::std::string& codecId) const {
    const auto* d = find_by_id(codecId);
    if (!d) throw AudioCodecException("AudioClip.encodeWith: no codec '" + codecId + "' is installed");
    if (!(d->capabilities & YEET_MEDIA_AUDIO_CODEC_CAN_ENCODE)) throw AudioCodecException("AudioClip.encodeWith: codec '" + codecId + "' cannot encode");
    yeet_media_audio_encoder_config cfg{}; cfg.sample_rate = _rate; cfg.channels = _channels; cfg.bitrate_kbps = 0; cfg.quality = -1; cfg.options = nullptr;
    void* enc = d->encoder_open(&cfg);
    if (!enc) throw AudioCodecException("AudioClip.encodeWith: codec '" + codecId + "' failed to open the encoder");
    ::std::vector<uint8_t> out;
    int64_t frames = _channels ? (int64_t)_samples.size() / _channels : 0;
    int32_t w = (frames > 0) ? d->encoder_write(enc, _samples.data(), frames) : YEET_MEDIA_AUDIO_CODEC_OK;
    if (w < 0) { ::std::string e = d->last_error(enc); d->encoder_close(enc); throw AudioCodecException("AudioClip.encodeWith: " + e); }
    if (d->encoder_finish(enc) < 0) { ::std::string e = d->last_error(enc); d->encoder_close(enc); throw AudioCodecException("AudioClip.encodeWith: " + e); }
    if (d->encoder_stream_header) {
        int64_t need = d->encoder_stream_header(enc, nullptr, 0);
        if (need > 0) { ::std::vector<uint8_t> h((size_t)need); int64_t got = d->encoder_stream_header(enc, h.data(), need); if (got > 0) out.insert(out.end(), h.begin(), h.begin() + (size_t)got); }
    }
    ::std::vector<uint8_t> buf(65536);
    for (;;) {
        int64_t n = d->encoder_read(enc, buf.data(), (int64_t)buf.size());
        if (n < 0) { ::std::string e = d->last_error(enc); d->encoder_close(enc); throw AudioCodecException("AudioClip.encodeWith: " + e); }
        if (n == 0) break;
        out.insert(out.end(), buf.begin(), buf.begin() + (size_t)n);
    }
    d->encoder_close(enc);
    return out;
}

// ═══════════════════════════════════════════════════════════════════════════════
// AudioOutput — streaming playback (AUDIO-CODECS-design.md §6). A writer thread paces a
// ring buffer of interleaved S16 to an ALSA device. All public methods lock (or touch
// atomics), so the class is @lane service.
// ═══════════════════════════════════════════════════════════════════════════════
struct AudioOutput::Impl {
    snd_pcm_t*               pcm = nullptr;
    int                      rate = 0, channels = 0;
    size_t                   cap_frames = 0, period_frames = 0;
    ::std::vector<int16_t>   ring;                 // cap_frames * channels, circular (frame units)
    size_t                   head = 0, count = 0;  // head frame index, queued frame count
    ::std::mutex             mtx;
    ::std::condition_variable cv;
    ::std::thread            writer;
    bool                     running = false, paused = false, finishing = false, started = false;
    ::std::atomic<int64_t>   frames_played{0};
    ::std::atomic<int64_t>   underrun_count{0};
    ::std::atomic<int64_t>   device_delay{0};      // frames written to the device, not yet heard (writer-updated)
    ::std::atomic<int>       gain_q{256};          // 0..256 fixed-point (256 = unity)
    ::std::string            last_error;           // guarded by mtx

    void note_delay() {                                   // writer thread only
        snd_pcm_sframes_t dl = 0;
        device_delay.store(snd_pcm_delay(pcm, &dl) == 0 && dl > 0 ? (int64_t)dl : 0, ::std::memory_order_relaxed);
    }

    // Moves queued frames to the device a period at a time. snd_pcm_writei blocks while the
    // device buffer (a few periods, set at open) is full, which is what paces this thread
    // to the device clock. With nothing queued it writes nothing: the device plays out its
    // buffer, and if it runs dry the next write reports -EPIPE, counted as an underrun.
    void writer_loop() {
        ::std::vector<int16_t> buf(period_frames * (size_t)channels);
        for (;;) {
            size_t n = 0;
            {
                ::std::unique_lock<::std::mutex> lk(mtx);
                if (paused) { cv.wait(lk, [&]{ return !running || !paused; }); if (!running) break; continue; }
                cv.wait_for(lk, ::std::chrono::milliseconds(20), [&]{ return !running || count > 0 || paused; });
                if (!running) break;
                if (paused) continue;
                n = count < period_frames ? count : period_frames;
                if (n > 0) {
                    int g = gain_q.load(::std::memory_order_relaxed);
                    const size_t ch = (size_t)channels;
                    // Copy as up to two contiguous spans (to the ring's end, then the wrap) instead
                    // of a per-frame modulo. At unity gain (the default) the samples are untouched,
                    // so it's a straight memcpy; only a non-unity gain walks sample by sample.
                    size_t first = n < (cap_frames - head) ? n : (cap_frames - head);
                    size_t second = n - first;
                    if (g == 256) {
                        ::std::memcpy(buf.data(), ring.data() + head * ch, first * ch * sizeof(int16_t));
                        if (second) ::std::memcpy(buf.data() + first * ch, ring.data(), second * ch * sizeof(int16_t));
                    } else {
                        size_t idx = 0;
                        for (size_t f = 0; f < first;  ++f) for (size_t c = 0; c < ch; ++c) { int32_t s = ring[(head + f) * ch + c]; buf[idx++] = (int16_t)((s * g) >> 8); }
                        for (size_t f = 0; f < second; ++f) for (size_t c = 0; c < ch; ++c) { int32_t s = ring[f * ch + c];          buf[idx++] = (int16_t)((s * g) >> 8); }
                    }
                    head = (head + n) % cap_frames; count -= n;
                }
            }
            size_t off = 0;
            while (off < n) {
                snd_pcm_sframes_t w = snd_pcm_writei(pcm, buf.data() + off * (size_t)channels, n - off);
                if (w == -EPIPE && !finishing) underrun_count.fetch_add(1, ::std::memory_order_relaxed);
                if (w < 0) {
                    if (snd_pcm_recover(pcm, (int)w, 1) < 0) {
                        ::std::lock_guard<::std::mutex> lk(mtx); last_error = "audio device write failed"; break;
                    }
                    continue;                                     // recovered: write the rest
                }
                off += (size_t)w;
                frames_played.fetch_add((int64_t)w, ::std::memory_order_relaxed);
            }
            note_delay();
        }
    }
};

namespace {
::std::shared_ptr<AudioOutput::Impl> open_output(const ::std::string& dev, int rate, int ch, int cap_ms, ::std::string& err) {
    if (rate <= 0 || ch <= 0 || ch > 8)       { err = "invalid format"; return nullptr; }
    if (cap_ms <= 0) cap_ms = 1000;
    snd_pcm_t* pcm = nullptr;
    if (snd_pcm_open(&pcm, dev.c_str(), SND_PCM_STREAM_PLAYBACK, 0) < 0) { err = "cannot open audio device '" + dev + "'"; return nullptr; }
    snd_pcm_hw_params_t* hw = nullptr; snd_pcm_hw_params_alloca(&hw);
    unsigned r = (unsigned)rate;
    bool ok = snd_pcm_hw_params_any(pcm, hw) >= 0
           && snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) >= 0
           && snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) >= 0
           && snd_pcm_hw_params_set_channels(pcm, hw, (unsigned)ch) >= 0
           && snd_pcm_hw_params_set_rate(pcm, hw, r, 0) >= 0;         // exact rate: v1 does no resampling
    // A small device buffer: ~20 ms periods, ~100 ms in all. Left unset, ALSA grants whatever
    // the device's maximum is (about 24 s through the PulseAudio/PipeWire plugin), the writer
    // never blocks, and the ring empties as fast as it fills.
    snd_pcm_uframes_t period = (snd_pcm_uframes_t)(rate / 50 > 0 ? rate / 50 : 1);
    snd_pcm_uframes_t bufsz = period * 5;
    if (ok) {
        snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, nullptr);
        snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &bufsz);
        ok = snd_pcm_hw_params(pcm, hw) >= 0;
    }
    if (ok) {
        snd_pcm_hw_params_get_period_size(hw, &period, nullptr);
        snd_pcm_hw_params_get_buffer_size(hw, &bufsz);
    }
    if (!ok) { snd_pcm_close(pcm); err = "the device refused S16/" + ::std::to_string(ch) + "ch/" + ::std::to_string(rate) + "Hz"; return nullptr; }
    auto d = ::std::make_shared<AudioOutput::Impl>();
    d->pcm = pcm; d->rate = rate; d->channels = ch;
    d->cap_frames = (size_t)((int64_t)rate * cap_ms / 1000); if (d->cap_frames < 1) d->cap_frames = 1;
    d->period_frames = period > 0 ? (size_t)period : 1;    // as granted (~20 ms)
    d->ring.assign(d->cap_frames * (size_t)ch, 0);
    d->running = true;
    try { d->writer = ::std::thread(&AudioOutput::Impl::writer_loop, d.get()); }
    catch (...) { snd_pcm_close(pcm); d->pcm = nullptr; err = "cannot start the audio writer thread"; return nullptr; }
    return d;
}
::Yeet::Core::NonNull<AudioOutput> make_output(const ::std::string& dev, int rate, int ch, int cap_ms) {
    auto out = ::std::make_shared<AudioOutput>();
    ::std::string err;
    auto d = open_output(dev, rate, ch, cap_ms, err);
    if (!d) return out;                                  // closed handle (R5.6): never throws
    out->_d = d; out->_rate = rate; out->_channels = ch;
    out->_cap_ms = (int)((int64_t)d->cap_frames * 1000 / (rate > 0 ? rate : 1));
    return out;
}
}  // anon

::Yeet::Core::NonNull<AudioOutput> AudioOutput::openWithRate(int64_t rate, int64_t channels) {
    return make_output("default", ::Yeet::Core::yeet_narrow_int(rate, "AudioOutput openWithRate: rate"),
                       ::Yeet::Core::yeet_narrow_int(channels, "AudioOutput openWithRate: channels"), 1000);
}
::Yeet::Core::NonNull<AudioOutput> AudioOutput::openWithRateBuffered(int64_t rate, int64_t channels, int64_t bufferMillis) {
    return make_output("default", ::Yeet::Core::yeet_narrow_int(rate, "AudioOutput openWithRate:bufferMillis: rate"),
                       ::Yeet::Core::yeet_narrow_int(channels, "AudioOutput openWithRate:bufferMillis: channels"),
                       ::Yeet::Core::yeet_narrow_int(bufferMillis, "AudioOutput openWithRate:bufferMillis: bufferMillis"));
}
::Yeet::Core::NonNull<AudioOutput> AudioOutput::openDevice(const ::std::string& device, int64_t rate, int64_t channels, int64_t bufferMillis) {
    return make_output(device, ::Yeet::Core::yeet_narrow_int(rate, "AudioOutput openDevice: rate"),
                       ::Yeet::Core::yeet_narrow_int(channels, "AudioOutput openDevice: channels"),
                       ::Yeet::Core::yeet_narrow_int(bufferMillis, "AudioOutput openDevice: bufferMillis"));
}

int64_t AudioOutput::write(const ::Yeet::Core::Bytes& pcm_bytes) { const ::std::vector<uint8_t>& pcm = pcm_bytes._buf;
    if (!_d || _channels <= 0) return 0;
    size_t frame_bytes = (size_t)_channels * sizeof(int16_t);
    size_t offered = pcm.size() / frame_bytes;                 // whole frames only
    if (offered == 0) return 0;
    ::std::lock_guard<::std::mutex> lk(_d->mtx);
    size_t freeFrames = _d->cap_frames - _d->count;
    size_t take = offered < freeFrames ? offered : freeFrames;
    if (take == 0) return 0;                                   // full: back-pressure
    size_t tail = (_d->head + _d->count) % _d->cap_frames;
    const int16_t* src = reinterpret_cast<const int16_t*>(pcm.data());
    for (size_t f = 0; f < take; ++f) {
        size_t dst = ((tail + f) % _d->cap_frames) * (size_t)_channels;
        for (int c = 0; c < _channels; ++c) _d->ring[dst + (size_t)c] = src[f * (size_t)_channels + (size_t)c];
    }
    _d->count += take; _d->started = true;
    _d->cv.notify_all();
    return (int64_t)(take * frame_bytes);
}
int AudioOutput::bufferedMillis() {
    if (!_d) return 0;
    ::std::lock_guard<::std::mutex> lk(_d->mtx);
    int64_t frames = (int64_t)_d->count + _d->device_delay.load(::std::memory_order_relaxed);
    return _rate > 0 ? (int)(frames * 1000 / _rate) : 0;
}
void AudioOutput::drop() {
    if (!_d) return;
    ::std::lock_guard<::std::mutex> lk(_d->mtx);
    _d->head = 0; _d->count = 0;
    if (_d->pcm) { snd_pcm_drop(_d->pcm); snd_pcm_prepare(_d->pcm); }
    _d->device_delay.store(0, ::std::memory_order_relaxed);
}
void AudioOutput::pause()  { if (!_d) return; { ::std::lock_guard<::std::mutex> lk(_d->mtx); _d->paused = true;  } _d->cv.notify_all(); }
void AudioOutput::resume() { if (!_d) return; { ::std::lock_guard<::std::mutex> lk(_d->mtx); _d->paused = false; if (_d->pcm) snd_pcm_prepare(_d->pcm); } _d->cv.notify_all(); }
void AudioOutput::setVolume(double v) { if (!_d) return; if (v < 0) v = 0; if (v > 1) v = 1; _d->gain_q.store((int)(v * 256.0 + 0.5), ::std::memory_order_relaxed); }
double AudioOutput::volume() { return _d ? _d->gain_q.load(::std::memory_order_relaxed) / 256.0 : 0.0; }
int64_t AudioOutput::underruns()    { return _d ? _d->underrun_count.load(::std::memory_order_relaxed) : 0; }
int64_t AudioOutput::framesPlayed() { return _d ? _d->frames_played.load(::std::memory_order_relaxed) : 0; }
bool AudioOutput::isIdle() { if (!_d) return true; ::std::lock_guard<::std::mutex> lk(_d->mtx); return _d->count == 0 && _d->device_delay.load(::std::memory_order_relaxed) == 0; }
void AudioOutput::finish() { if (!_d) return; { ::std::lock_guard<::std::mutex> lk(_d->mtx); _d->finishing = true; } _d->cv.notify_all(); }
::std::string AudioOutput::lastError() { if (!_d) return ""; ::std::lock_guard<::std::mutex> lk(_d->mtx); return _d->last_error; }
bool AudioOutput::isOpen() { return _d != nullptr; }
void AudioOutput::close() {
    if (!_d) return;
    { ::std::lock_guard<::std::mutex> lk(_d->mtx); _d->running = false; }
    _d->cv.notify_all();
    if (_d->writer.joinable()) _d->writer.join();            // @join-ok: the writer is an internal device-feed thread that makes no cross-lane calls, so it can never be parked on a call into this lane (and close never runs on the writer itself, R5.8)
    if (_d->pcm) { snd_pcm_close(_d->pcm); _d->pcm = nullptr; }
    _d.reset();
    _rate = _channels = _cap_ms = 0;
}
AudioOutput::~AudioOutput() { close(); }

// ── one-shot convenience ─────────────────────────────────────────────────────
bool Audio::playWavFile(const ::std::string& path) { return AudioClip::fromWavFile(path)->play(); }
bool Audio::playFile(const ::std::string& path)    { return AudioClip::fromFile(path)->play(); }

}  // namespace Yeet::Media::Audio

// ── codec registry: the ABI's C entry points (header-declared, global, extern "C") ──
extern "C" int32_t yeet_media_audio_codec_register(const void* descriptor) { return ::Yeet::Media::Audio::reg_do_register(descriptor); }
extern "C" const void* yeet_media_audio_codec_find(const char* id) { return ::Yeet::Media::Audio::reg_do_find(id); }
