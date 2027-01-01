// test_audio_codec.cpp — tests for the codec plumbing (AUDIO-CODECS-design.md drop 1):
// the registry, the built-in "wav" provider, and the AudioCodecs / AudioDecoder / AudioFramer
// views, all exercised through "wav" so no codec wad is needed. The headline requirement is
// CHUNK-SIZE INVARIANCE: any split of a stream into feed:s must decode to exactly the same PCM.
//
// Build: see tests/CMakeLists.txt, or:
//   g++ -std=c++17 test_audio_codec.cpp ../yeet_media_audio.cpp -I.. -lasound -o test_audio_codec

#include "yeet_media_audio.h"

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

// ── byte / WAV writers ───────────────────────────────────────────────────────
static void put_u16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(v & 0xFF); b.push_back(v >> 8); }
static void put_u32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(v & 0xFF); b.push_back((v >> 8) & 0xFF); b.push_back((v >> 16) & 0xFF); b.push_back((v >> 24) & 0xFF);
}
static void put_tag(std::vector<uint8_t>& b, const char* t) { for (int i = 0; i < 4; ++i) b.push_back((uint8_t)t[i]); }

// A canonical 16-bit-PCM WAV from interleaved S16 samples.
static std::vector<uint8_t> make_wav(uint16_t channels, uint32_t rate, const std::vector<int16_t>& s) {
    std::vector<uint8_t> data(s.size() * 2);
    if (!s.empty()) std::memcpy(data.data(), s.data(), data.size());   // host is little-endian
    std::vector<uint8_t> b;
    uint16_t blockAlign = (uint16_t)(channels * 2);
    put_tag(b, "RIFF"); put_u32(b, (uint32_t)(36 + data.size())); put_tag(b, "WAVE");
    put_tag(b, "fmt "); put_u32(b, 16);
    put_u16(b, 1); put_u16(b, channels); put_u32(b, rate);
    put_u32(b, rate * blockAlign); put_u16(b, blockAlign); put_u16(b, 16);
    put_tag(b, "data"); put_u32(b, (uint32_t)data.size());
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

static std::vector<int16_t> s16_of(const std::vector<uint8_t>& bytes) {
    std::vector<int16_t> out(bytes.size() / 2);
    if (!out.empty()) std::memcpy(out.data(), bytes.data(), out.size() * 2);
    return out;
}

// Decode a whole WAV with a chosen feed strategy. mode: 0 one feed, 1 one byte at a time,
// 2 pseudo-random chunks. All three must return identical PCM (chunk-size invariance).
static std::vector<int16_t> decode(const std::vector<uint8_t>& wav, int mode) {
    auto dec = AudioDecoder::openFor("wav");
    if (mode == 0) {
        dec->feed(wav);
    } else if (mode == 1) {
        for (size_t i = 0; i < wav.size(); ++i) dec->feed(std::vector<uint8_t>(wav.begin() + i, wav.begin() + i + 1));
    } else {
        unsigned seed = 2463534242u; size_t i = 0;
        while (i < wav.size()) {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            size_t chunk = 1 + (seed % 7);
            if (i + chunk > wav.size()) chunk = wav.size() - i;
            dec->feed(std::vector<uint8_t>(wav.begin() + i, wav.begin() + i + chunk));
            i += chunk;
        }
    }
    dec->finish();
    std::vector<int16_t> out;
    for (;;) {
        std::vector<uint8_t> pcm = dec->read()._buf;
        if (pcm.empty()) break;
        std::vector<int16_t> s = s16_of(pcm);
        out.insert(out.end(), s.begin(), s.end());
    }
    dec->close();
    return out;
}

int main() {
    // ── registry queries over the built-in wav provider ──
    {
        auto ids = AudioCodecs::installed();
        bool hasWav = false; for (auto& s : ids) if (s == "wav") hasWav = true;
        CHECK(hasWav);
        CHECK(AudioCodecs::canDecode("wav"));
        CHECK(AudioCodecs::canFrame("wav"));
        CHECK(AudioCodecs::canEncode("wav"));               // encode added in drop 3
        CHECK(!AudioCodecs::canDecode("mp3"));              // not installed
        CHECK(AudioCodecs::idForExtension("wav") == "wav");
        CHECK(AudioCodecs::idForExtension(".WAV") == "wav");   // case/dot-insensitive
        CHECK(AudioCodecs::idForExtension("mp3") == "");
        CHECK(AudioCodecs::idForMimeType("audio/wav") == "wav");
        CHECK(AudioCodecs::idForMimeType("audio/wav; charset=binary") == "wav");  // params ignored
        CHECK(AudioCodecs::idForMimeType("audio/mpeg") == "");
        CHECK(!AudioCodecs::nameOf("wav").empty());
        CHECK(AudioCodecs::mimeTypeOf("wav") == "audio/wav");  // canonical (first)
        CHECK(!AudioCodecs::licenseOf("wav").empty());
        std::vector<uint8_t> riff = {'R','I','F','F',0,0,0,0,'W','A','V','E'};
        CHECK(AudioCodecs::sniff(riff) == "wav");
        std::vector<uint8_t> junk = {'N','O','P','E',1,2,3,4,5,6,7,8};
        CHECK(AudioCodecs::sniff(junk) == "");
    }

    // ── decode through AudioDecoder, and chunk-size invariance ──
    {
        std::vector<int16_t> samples;
        for (int i = 0; i < 5000; ++i) { samples.push_back((int16_t)(i * 7 - 1000)); samples.push_back((int16_t)(-i * 3 + 50)); }  // stereo
        std::vector<uint8_t> wav = make_wav(2, 44100, samples);

        std::vector<int16_t> whole  = decode(wav, 0);
        std::vector<int16_t> byByte = decode(wav, 1);
        std::vector<int16_t> random = decode(wav, 2);
        CHECK(whole == samples);
        CHECK(byByte == samples);     // chunk-size invariance
        CHECK(random == samples);     // chunk-size invariance

        auto dec = AudioDecoder::openFor("wav");
        dec->feed(wav); dec->finish(); (void)dec->read();
        CHECK(dec->sampleRate() == 44100);
        CHECK(dec->channels() == 2);
        CHECK(dec->skippedBytes() == 0);
        dec->close();
        CHECK(!dec->isOpen());
    }

    // ── unknown codec id throws AudioCodecException ──
    {
        bool threw = false;
        try { AudioDecoder::openFor("mp3"); } catch (const AudioCodecException&) { threw = true; }
        CHECK(threw);
    }

    // ── framing: a header unit, then PCM units that tile the stream ──
    {
        std::vector<int16_t> samples(4000);
        for (size_t i = 0; i < samples.size(); ++i) samples[i] = (int16_t)(i % 257 - 128);  // mono
        std::vector<uint8_t> wav = make_wav(1, 22050, samples);

        auto fr = AudioFramer::openFor("wav");
        fr->feed(wav);
        int64_t totalSamples = 0; int units = 0; bool firstIsHeader = false;
        for (;;) {
            std::vector<uint8_t> u = fr->next()._buf;
            if (u.empty()) break;
            if (units == 0) firstIsHeader = fr->unitIsHeader();
            else {
                CHECK(!fr->unitIsHeader());
                CHECK(fr->unitSampleRate() == 22050);
                CHECK(fr->unitChannels() == 1);
                totalSamples += fr->unitSamples();
            }
            ++units;
        }
        CHECK(firstIsHeader);                       // header first
        CHECK(totalSamples == (int64_t)samples.size());  // PCM units sum to the whole stream
        CHECK(fr->skippedBytes() == 0);
        fr->close();
        CHECK(!fr->isOpen());
    }

    // ── AudioClip through the registry ──
    {
        std::vector<int16_t> samples;
        for (int i = 0; i < 1000; ++i) samples.push_back((int16_t)(i - 500));  // mono
        std::vector<uint8_t> wav = make_wav(1, 8000, samples);

        auto clip = AudioClip::fromBytes(wav);
        CHECK(clip->sampleRate() == 8000);
        CHECK(clip->channels() == 1);
        CHECK(clip->frameCount() == (int64_t)samples.size());
        CHECK(clip->pcm()._buf.size() == samples.size() * 2);
        CHECK(s16_of(clip->pcm()._buf) == samples);

        auto fromPcm = AudioClip::fromPcm(le_bytes(samples), 8000, 1);
        CHECK(fromPcm->frameCount() == (int64_t)samples.size());
        CHECK(fromPcm->pcm()._buf == le_bytes(samples)._buf);        // fromPcm: and pcm round-trip byte for byte

        bool threw = false;
        try { AudioClip::fromPcm(le_bytes(samples), 0, 1); } catch (const AudioCodecException&) { threw = true; }
        CHECK(threw);

        threw = false;                                                // 3 bytes: not a whole 16-bit sample
        try { AudioClip::fromPcm(Bytes(std::vector<uint8_t>{1, 2, 3}), 8000, 1); } catch (const AudioCodecException&) { threw = true; }
        CHECK(threw);

        threw = false;                                                // 2 bytes, stereo: not a whole frame
        try { AudioClip::fromPcm(Bytes(std::vector<uint8_t>{1, 2}), 8000, 2); } catch (const AudioCodecException&) { threw = true; }
        CHECK(threw);

        threw = false;
        std::vector<uint8_t> notAudio = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
        try { AudioClip::fromBytes(notAudio); } catch (const AudioCodecException&) { threw = true; }
        CHECK(threw);
    }

    // ── registry C ABI: validation + find ──
    {
        CHECK(yeet_media_audio_codec_register(nullptr) == YEET_MEDIA_AUDIO_CODEC_REG_E_INVALID);
        // a descriptor with a bad ABI version is refused
        yeet_media_audio_codec_v1 bad{};
        bad.abi_version = 999; bad.struct_size = (uint32_t)sizeof(bad); bad.id = "zzz";
        CHECK(yeet_media_audio_codec_register(&bad) == YEET_MEDIA_AUDIO_CODEC_REG_E_ABI);
        // find the built-in
        CHECK(yeet_media_audio_codec_find("wav") != nullptr);
        CHECK(yeet_media_audio_codec_find("nope") == nullptr);
    }

    if (g_failures == 0) { printf("ALL AUDIO CODEC TESTS PASSED\n"); return 0; }
    printf("%d FAILURE(S)\n", g_failures);
    return 1;
}
