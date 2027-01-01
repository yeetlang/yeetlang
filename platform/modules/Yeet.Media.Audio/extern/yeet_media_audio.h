// yeet_media_audio.h — Yeet Standard Library: Yeet.Media.Audio
// Yeet usage: import Yeet.Media.Audio: <names>;
// Part of the Yeet stdlib: module Yeet.Media.Audio. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"   // Exception
#include "yeet_media_audio_codec.h"   // provider ABI (registry entry points)

#include <vector>
#include <memory>
#include <string>
#include <cstdint>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h may #undef
// YEET_API at its end. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). fromWavFile:/fromFile: throw on failure (NonNull).
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Media::Audio {

// ---- Module: Audio ----
//
// DEV-4 (playback-first). Decode an audio file into PCM and play it to the
// default system output. Decoding is pure computation and fully self-contained;
// playback goes through ALSA (libasound), the lowest-level audio API present on
// every Linux system — PipeWire and PulseAudio both expose an ALSA "default"
// device, so this routes through them transparently.
//
// Currently decodes uncompressed WAV (RIFF/PCM, 8/16/24/32-bit integer and
// 32/64-bit float, mono or stereo), normalised to interleaved signed 16-bit.
// Capture/recording and synthesis are out of this scope; MP3 decode is pending a
// decoder choice and will surface through the same AudioClip.

// Decoded PCM held in memory as interleaved signed 16-bit samples — the canonical
// playback format. Construct via the static factories.
/// @lane data
class AudioClip : public ::Yeet::Core::rt::Homed {
public:
    /// Decode a PCM WAV file into S16 samples. Integer samples may be 8, 16, 24 or 32 bits, float samples 32 or 64; float samples outside -1..1 clip to full scale. Throws on a malformed or unsupported file (e.g. a compressed/ADPCM WAV, or another sample size), or if the path is not a regular file.
    YEET_API static ::Yeet::Core::NonNull<AudioClip> fromWavFile(const ::std::string& path);

    /// Decode by sniffing the file's header through the codec registry (the built-in "wav" plus any installed codec wad). Throws if the file cannot be opened, is not a regular file, or no installed codec recognises it (the message lists the installed ids, so "install the MP3 codec" is obvious).
    YEET_API static ::Yeet::Core::NonNull<AudioClip> fromFile(const ::std::string& path);

    /// Decode compressed audio held in memory, sniffed through the registry. Throws if no installed codec recognises the data (the message lists the installed ids).
    YEET_API static ::Yeet::Core::NonNull<AudioClip> fromBytes(const ::Yeet::Core::Bytes& data);

    /// Wrap interleaved signed-16-bit little-endian PCM bytes (the format pcm, AudioDecoder read and AudioOutput write: use) directly, no decode. Throws on a non-positive sample rate or channel count, more than 8 channels, a sample rate above 1000000 Hz, or a byte count that is not a whole number of frames (2 bytes x channels).
    YEET_API static ::Yeet::Core::NonNull<AudioClip> fromPcm(const ::Yeet::Core::Bytes& pcm, int64_t sampleRate, int64_t channels);

    /// A copy of the decoded PCM as interleaved signed-16-bit little-endian bytes.
    YEET_API ::Yeet::Core::Bytes pcm() const;

    /// Encode the whole clip with the codec of this id (e.g. "wav"), at the clip's own sample rate and channel count, and return the encoded bytes. Throws AudioCodecException if the id is unknown, cannot encode, or encoding fails.
    YEET_API_AS("encodeWith:") ::Yeet::Core::Bytes encodeWith(const ::std::string& codecId) const;

    /// Samples per second, per channel.
    /// @query
    YEET_API int     sampleRate()     const { return _rate; }
    /// The channel count: 1 = mono, 2 = stereo.
    /// @query
    YEET_API int     channels()       const { return _channels; }
    /// The number of audio frames (one sample per channel).
    /// @query
    YEET_API int64_t frameCount()     const { return _channels ? (int64_t)_samples.size() / _channels : 0; }
    /// The clip's duration in seconds.
    /// @query
    YEET_API double  durationSeconds() const { return _rate ? (double)frameCount() / _rate : 0.0; }

    // Raw decoded PCM: interleaved signed 16-bit samples (frameCount * channels).
    const ::std::vector<int16_t>& samples() const { return _samples; }

    /// Play to the default ALSA device, blocking until the clip finishes. Returns false if no device is available, the device rejects the format, or the clip has no samples; never throws.
    /// @blocking
    YEET_API bool play() const;

    // (used by the factories)
    AudioClip(int rate, int channelCount, ::std::vector<int16_t>&& interleaved)
        : _rate(rate), _channels(channelCount), _samples(::std::move(interleaved)) {}

private:
    int _rate;
    int _channels;
    ::std::vector<int16_t> _samples;   // interleaved
};

// One-shot convenience: decode + play in a single blocking call. Returns whatever
// play() returns (false if the file can't be decoded is reported via the throwing
// factory, so these throw on a bad file and return false only on a playback issue).
class Audio {
public:
    /// Decode and play a WAV file in a single blocking call; throws on a bad file, returns false only on a playback issue.
    /// @blocking
    YEET_API static bool playWavFile(const ::std::string& path);
    /// Decode and play a file in a single blocking call; throws on a bad file, returns false only on a playback issue.
    /// @blocking
    YEET_API static bool playFile(const ::std::string& path);
};

// Thrown by the codec views for registry and decode/frame failures — no codec installed,
// a corrupt stream, a bad call order. A Core::Exception subclass so apps can catch an audio
// codec problem specifically; messages keep the "Type.selector: ..." prefix.
class AudioCodecException : public ::Yeet::Core::Exception {
public:
    AudioCodecException(const ::std::string& msg) : ::Yeet::Core::Exception(msg) {}
};

// Static queries over the codec registry: the built-in "wav" provider plus any codec a wad
// has installed. Ids are lowercase [a-z0-9_-]+.
class AudioCodecs {
public:
    /// The ids of all installed codecs, in registration order.
    YEET_API_AS("installed") static ::std::vector<::std::string> installed();
    /// Whether the codec with this id can decode.
    YEET_API_AS("canDecode:") static bool canDecode(const ::std::string& id);
    /// Whether the codec with this id can encode.
    YEET_API_AS("canEncode:") static bool canEncode(const ::std::string& id);
    /// Whether the codec with this id can split a stream into units without decoding.
    YEET_API_AS("canFrame:") static bool canFrame(const ::std::string& id);
    /// The id handling this MIME type (parameters like "; charset=" ignored), or "" if none.
    YEET_API_AS("idForMimeType:") static ::std::string idForMimeType(const ::std::string& mime);
    /// The id handling this file extension ("mp3" or ".mp3", case-insensitive), or "" if none.
    YEET_API_AS("idForExtension:") static ::std::string idForExtension(const ::std::string& ext);
    /// The id whose probe scores these leading bytes highest (>= 50), or "" if none is confident.
    YEET_API_AS("sniff:") static ::std::string sniff(const ::Yeet::Core::Bytes& head);
    /// The display name of the codec with this id, or "".
    YEET_API_AS("nameOf:") static ::std::string nameOf(const ::std::string& id);
    /// The canonical (first) MIME type of the codec with this id, or "".
    YEET_API_AS("mimeTypeOf:") static ::std::string mimeTypeOf(const ::std::string& id);
    /// The SPDX licence expression of the codec with this id, or "".
    YEET_API_AS("licenseOf:") static ::std::string licenseOf(const ::std::string& id);
    /// The one-line patent note of the codec with this id, or "".
    YEET_API_AS("patentNoteOf:") static ::std::string patentNoteOf(const ::std::string& id);
};

// A streaming decoder over one registered codec: feed compressed bytes, read interleaved
// S16LE PCM. A @lane handle — copies share one native decoder, released at close or with the
// last copy.
/// @lane handle
class AudioDecoder : public ::Yeet::Core::rt::Homed {
public:
    /// Open a decoder for the codec with this id. Throws AudioCodecException if the id is unknown, cannot decode, or the decoder fails to open.
    YEET_API_AS("openFor:") static ::Yeet::Core::NonNull<AudioDecoder> openFor(const ::std::string& id);
    /// Open with codec-specific "key=value;..." options.
    YEET_API_AS("openFor:options:") static ::Yeet::Core::NonNull<AudioDecoder> openForOptions(const ::std::string& id, const ::std::string& options);
    /// Copy compressed bytes in. Any split of a stream decodes to the same PCM as one feed of the whole. Throws on a bad argument, wrong call order, or when the decoder needs a read before more input.
    YEET_API_AS("feed:") void feed(const ::Yeet::Core::Bytes& data);
    /// The PCM decodable now as interleaved S16LE bytes, ONE format per call; empty means "needs more input". A sample-rate or channel change starts the next read.
    YEET_API_AS("read") ::Yeet::Core::Bytes read();
    /// The sample rate of the last non-empty read (0 before any).
    /// @query
    YEET_API_AS("sampleRate") int sampleRate() const { return _rate; }
    /// The channel count of the last non-empty read (0 before any).
    /// @query
    YEET_API_AS("channels") int channels() const { return _channels; }
    /// Signal end of input; later reads drain the buffered tail, then return empty.
    YEET_API_AS("finish") void finish();
    /// The next metadata tag as "KEY=value" (Vorbis-comment style), or "" when there is none.
    YEET_API_AS("takeTag") ::std::string takeTag();
    /// Input bytes skipped as junk or recoverable corruption so far.
    YEET_API_AS("skippedBytes") int64_t skippedBytes() const;
    /// Release the native decoder. Idempotent.
    YEET_API_AS("close") void close();
    /// Whether the decoder is still open.
    YEET_API_AS("isOpen") bool isOpen() const { return _inst != nullptr; }

    ~AudioDecoder();
    void*       _inst = nullptr;     // provider decoder instance
    const void* _desc = nullptr;     // yeet_media_audio_codec_v1*
    int _rate = 0, _channels = 0;
    bool _finished = false;
};

// A streaming framer over one registered codec: feed compressed bytes, pull back complete
// encoded units (MP3 frames, Ogg pages…) without decoding — to pace a stream and to start a
// late joiner on a unit boundary. A @lane handle.
/// @lane handle
class AudioFramer : public ::Yeet::Core::rt::Homed {
public:
    /// Open a framer for the codec with this id. Throws AudioCodecException if the id is unknown or it cannot frame.
    YEET_API_AS("openFor:") static ::Yeet::Core::NonNull<AudioFramer> openFor(const ::std::string& id);
    /// Copy compressed bytes in; the framer keeps the unscanned tail.
    YEET_API_AS("feed:") void feed(const ::Yeet::Core::Bytes& data);
    /// The next complete unit as bytes, or empty = "needs more input". Junk before a unit is dropped (counted in skippedBytes).
    YEET_API_AS("next") ::Yeet::Core::Bytes next();
    /// PCM frames the last returned unit plays for (0 for a header unit).
    YEET_API_AS("unitSamples") int64_t unitSamples() const { return _last.samples; }
    /// Sample rate declared by the last unit (0 if it does not say).
    YEET_API_AS("unitSampleRate") int unitSampleRate() const { return _last.sample_rate; }
    /// Channel count declared by the last unit (0 if it does not say).
    YEET_API_AS("unitChannels") int unitChannels() const { return _last.channels; }
    /// Nominal bitrate of the last unit in kbps (0 if unknown).
    YEET_API_AS("unitBitrateKbps") int unitBitrateKbps() const { return _last.bitrate_kbps; }
    /// Whether the last unit carries stream headers and must be replayed to a late joiner.
    YEET_API_AS("unitIsHeader") bool unitIsHeader() const { return (_last.flags & YEET_MEDIA_AUDIO_FRAME_IS_HEADER) != 0; }
    /// Input bytes dropped as junk so far.
    YEET_API_AS("skippedBytes") int64_t skippedBytes() const { return _skipped; }
    /// Forget state for a new file / new stream.
    YEET_API_AS("reset") void reset();
    /// Release the native framer. Idempotent.
    YEET_API_AS("close") void close();
    /// Whether the framer is still open.
    YEET_API_AS("isOpen") bool isOpen() const { return _inst != nullptr; }

    ~AudioFramer();
    void*       _inst = nullptr;
    const void* _desc = nullptr;
    ::std::vector<uint8_t>      _tail;     // unscanned bytes
    size_t                      _tailRd = 0;  // read cursor: bytes at the front of _tail already consumed (avoids O(n) front-erase per unit)
    yeet_media_audio_frame_info _last{};
    int64_t _skipped = 0;
};

// A streaming encoder over one registered codec: write interleaved S16LE PCM, read back encoded
// bytes. A @lane handle — copies share one native encoder, released at close or with the last copy.
/// @lane handle
class AudioEncoder : public ::Yeet::Core::rt::Homed {
public:
    /// Open an encoder for the codec with this id, for interleaved S16LE PCM at the given sample rate and channel count. Throws AudioCodecException if the id is unknown, cannot encode, the rate/channels are out of range, or the encoder fails to open.
    YEET_API_AS("openFor:sampleRate:channels:") static ::Yeet::Core::NonNull<AudioEncoder> openFor(const ::std::string& id, int64_t sampleRate, int64_t channels);
    /// As above with a target bitrate in kbps (0 = the codec's default).
    YEET_API_AS("openFor:sampleRate:channels:bitrateKbps:") static ::Yeet::Core::NonNull<AudioEncoder> openForBitrate(const ::std::string& id, int64_t sampleRate, int64_t channels, int64_t bitrateKbps);
    /// Embed a metadata tag before the first write (Vorbis-comment-style KEY). A no-op if the format carries no tags.
    YEET_API_AS("setTag:value:") void setTag(const ::std::string& key, const ::std::string& value);
    /// Queue interleaved S16LE PCM bytes — a whole number of frames. Throws on a wrong call order or a partial frame.
    YEET_API_AS("write:") void write(const ::Yeet::Core::Bytes& pcm);
    /// Encoded bytes ready now, or empty = none ready. Cut at unit boundaries for codecs with units.
    YEET_API_AS("read") ::Yeet::Core::Bytes read();
    /// Signal end of PCM; the tail is flushed so later reads drain everything.
    YEET_API_AS("finish") void finish();
    /// The bytes a listener joining mid-stream must receive before any unit; empty when the format needs none.
    YEET_API_AS("streamHeader") ::Yeet::Core::Bytes streamHeader();
    /// Release the native encoder. Idempotent.
    YEET_API_AS("close") void close();
    /// Whether the encoder is still open.
    YEET_API_AS("isOpen") bool isOpen() const { return _inst != nullptr; }

    ~AudioEncoder();
    void*       _inst = nullptr;     // provider encoder instance
    const void* _desc = nullptr;     // yeet_media_audio_codec_v1*
    int _channels = 0;
    bool _finished = false;
};

// Streaming audio output to an ALSA device (AUDIO-CODECS-design.md §6). Feed interleaved
// S16LE PCM a chunk at a time; a writer thread paces it to the device. Independent of codecs.
// A @lane service: every method is thread-safe (lock-guarded or atomic), so it can be driven
// from any lane — a streaming client writes from its network lane while a UI lane reads meters.
// The ALSA handle, ring buffer and writer thread live behind a pImpl so this header stays
// ALSA-free and compiles alone.
// @lane-ok: all mutable stream state (ALSA pcm, ring, counters, gain) lives in the pImpl Impl and is synchronized there (Impl::mtx for the ring; std::atomic for gain/underruns/framesPlayed), which this header-level check cannot see; the scalar open-params (_d/_rate/_channels/_cap_ms) are set at open and only torn down by close()
/// @lane service
class AudioOutput {
public:
    /// Open the default device at `rate` Hz / `channels`, with a 1000 ms ring. Returns a CLOSED
    /// handle (never throws) when no device is available or it refuses the format — matching play()'s
    /// "returns false". v1 does no resampling: if the device's rate differs, the open fails.
    YEET_API_AS("openWithRate:channels:") static ::Yeet::Core::NonNull<AudioOutput> openWithRate(int64_t rate, int64_t channels);
    /// As above with an explicit ring capacity in milliseconds.
    YEET_API_AS("openWithRate:channels:bufferMillis:") static ::Yeet::Core::NonNull<AudioOutput> openWithRateBuffered(int64_t rate, int64_t channels, int64_t bufferMillis);
    /// As above on a named ALSA device (e.g. "null" for tests, or a specific card).
    YEET_API_AS("openDevice:rate:channels:bufferMillis:") static ::Yeet::Core::NonNull<AudioOutput> openDevice(const ::std::string& device, int64_t rate, int64_t channels, int64_t bufferMillis);
    /// Queue interleaved S16LE PCM. Never blocks: accepts at most the free space, in whole frames,
    /// and returns the bytes accepted — the caller keeps the rest and writes it later.
    YEET_API_AS("write:") int64_t write(const ::Yeet::Core::Bytes& pcm);
    /// Milliseconds of audio queued but not yet heard (in the ring plus the device).
    YEET_API_AS("bufferedMillis") int bufferedMillis();
    /// The ring's capacity in milliseconds.
    YEET_API_AS("capacityMillis") int capacityMillis() const { return _cap_ms; }
    /// Discard everything queued and in the device — silence now, handle stays open ("jump to live").
    YEET_API_AS("drop") void drop();
    /// Stop output, keeping the queue.
    YEET_API_AS("pause") void pause();
    /// Resume output after pause.
    YEET_API_AS("resume") void resume();
    /// Software gain 0.0–1.0, applied as the audio goes to the device.
    YEET_API_AS("setVolume:") void setVolume(double v);
    /// The current gain.
    YEET_API_AS("volume") double volume();
    /// How many times the device ran dry while playing: each is an audible gap.
    YEET_API_AS("underruns") int64_t underruns();
    /// Frames sent to the device so far — a position for clocks and progress bars.
    YEET_API_AS("framesPlayed") int64_t framesPlayed();
    /// The queue is empty and the device has played everything.
    YEET_API_AS("isIdle") bool isIdle();
    /// Play out what is queued, then go idle (non-blocking; poll isIdle).
    YEET_API_AS("finish") void finish();
    /// "" while healthy; set when the device fails (unplugged, etc.).
    YEET_API_AS("lastError") ::std::string lastError();
    /// The sample rate the output was opened at (0 on a closed handle).
    /// @query
    YEET_API_AS("sampleRate") int sampleRate() const { return _rate; }
    /// The channel count the output was opened at (0 on a closed handle).
    /// @query
    YEET_API_AS("channels") int channels() const { return _channels; }
    /// Stop the writer thread and close the device, discarding the queue. Idempotent. Blocks
    /// briefly while the writer thread is joined (bounded by one device period).
    /// @blocking
    YEET_API_AS("close") void close();
    /// Whether the output is open (false after a failed open or after close).
    YEET_API_AS("isOpen") bool isOpen();

    AudioOutput() = default;
    ~AudioOutput();
    struct Impl;                      // defined in the .cpp (owns ALSA handle, ring, writer thread)
    ::std::shared_ptr<Impl> _d;       // null on a closed handle
    int _rate = 0, _channels = 0, _cap_ms = 0;
};

}  // namespace Yeet::Media::Audio

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
