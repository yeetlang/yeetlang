// test_audio_encoder.cpp — tests for the encode side (AUDIO-CODECS-design drop 3): the built-in
// "wav" encoder, AudioClip.encodeWith:, the AudioEncoder streaming view, and the reusable codec
// conformance kit. Everything runs through "wav" so no codec wad is needed. No ALSA is touched.
//
// Build:
//   g++ -std=c++17 test_audio_encoder.cpp ../yeet_media_audio.cpp -I.. -lasound -o test_audio_encoder

#include "yeet_media_audio.h"
#include "yeet_media_audio_codec_conformance.h"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <string>

using namespace ::Yeet::Core;
using namespace ::Yeet::Media::Audio;

static int g_failures = 0;

// S16LE bytes of 16-bit samples: the form AudioClip fromPcm: and AudioOutput write: take.
static Bytes le_bytes(const std::vector<int16_t>& s) {
    std::vector<uint8_t> b(s.size() * 2);
    for (size_t i = 0; i < s.size(); ++i) { b[2 * i] = (uint8_t)((uint16_t)s[i] & 0xFF); b[2 * i + 1] = (uint8_t)((uint16_t)s[i] >> 8); }
    return Bytes(std::move(b));
}

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

static std::vector<int16_t> ramp(int frames, int channels) {
    std::vector<int16_t> s((size_t)frames * channels);
    for (int i = 0; i < frames; ++i)
        for (int c = 0; c < channels; ++c)
            s[(size_t)i * channels + c] = (int16_t)(((i * (c + 1) * 17) % 6000) - 3000);
    return s;
}

int main() {
    // ── The conformance kit must pass on the built-in wav codec ──────────────
    const void* wavv = yeet_media_audio_codec_find("wav");
    CHECK(wavv != nullptr);
    if (wavv) {
        auto rep = yeet_media_audio_codec_conformance(
            reinterpret_cast<const yeet_media_audio_codec_v1*>(wavv));
        if (!rep.ok()) fprintf(stderr, "conformance log:\n%s", rep.log.c_str());
        CHECK(rep.ok());
        CHECK(rep.checks > 15);
    }

    // ── AudioCodecs reports wav can encode now ───────────────────────────────
    CHECK(AudioCodecs::canEncode("wav"));

    // ── AudioClip.encodeWith: round-trips losslessly through wav ─────────────
    const int RATE = 44100, CH = 2, FRAMES = 5000;
    std::vector<int16_t> orig = ramp(FRAMES, CH);
    auto clip = AudioClip::fromPcm(le_bytes(orig), RATE, CH);
    std::vector<uint8_t> wav = clip->encodeWith("wav")._buf;
    CHECK(wav.size() == 44 + orig.size() * 2);                       // 44-byte header + PCM
    CHECK(wav.size() >= 12 && std::memcmp(wav.data(), "RIFF", 4) == 0 && std::memcmp(wav.data() + 8, "WAVE", 4) == 0);
    auto back = AudioClip::fromBytes(wav);
    CHECK(back->sampleRate() == RATE);
    CHECK(back->channels() == CH);
    CHECK(back->samples() == orig);                                   // lossless

    // ── AudioEncoder streaming view: write in two halves, drain, round-trip ──
    auto enc = AudioEncoder::openFor("wav", RATE, CH);
    CHECK(enc->isOpen());
    std::vector<uint8_t> pcmBytes(orig.size() * 2);
    std::memcpy(pcmBytes.data(), orig.data(), pcmBytes.size());
    size_t half = (pcmBytes.size() / 2) & ~size_t(CH * 2 - 1);        // split on a frame boundary
    enc->write(std::vector<uint8_t>(pcmBytes.begin(), pcmBytes.begin() + half));
    enc->write(std::vector<uint8_t>(pcmBytes.begin() + half, pcmBytes.end()));
    enc->finish();
    std::vector<uint8_t> streamed;
    for (;;) { auto chunk = enc->read()._buf; if (chunk.empty()) break; streamed.insert(streamed.end(), chunk.begin(), chunk.end()); }
    CHECK(streamed == wav);                                          // same file the one-shot path produced
    CHECK(enc->streamHeader()._buf.empty());                             // wav needs no pre-stream header
    enc->close();
    CHECK(!enc->isOpen());

    // ── Error paths ──────────────────────────────────────────────────────────
    bool threw = false;
    try { clip->encodeWith("no-such-codec"); } catch (const AudioCodecException&) { threw = true; }
    CHECK(threw);

    threw = false;
    try { AudioEncoder::openFor("wav", 0, CH); } catch (const AudioCodecException&) { threw = true; }
    CHECK(threw);

    threw = false;
    try {
        auto e2 = AudioEncoder::openFor("wav", RATE, CH);
        e2->finish();
        e2->write(pcmBytes);                                         // write after finish
    } catch (const AudioCodecException&) { threw = true; }
    CHECK(threw);

    threw = false;
    try {
        auto e3 = AudioEncoder::openFor("wav", RATE, 1);
        e3->write(std::vector<uint8_t>(3));                          // 3 bytes is not a whole mono frame
    } catch (const AudioCodecException&) { threw = true; }
    CHECK(threw);

    if (g_failures == 0) printf("ALL AUDIO ENCODER TESTS PASSED\n");
    else                 fprintf(stderr, "%d CHECK(s) FAILED\n", g_failures);
    return g_failures ? 1 : 0;
}
