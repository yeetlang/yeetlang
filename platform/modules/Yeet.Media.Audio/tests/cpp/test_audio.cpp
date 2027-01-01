// test_audio.cpp — hermetic tests for the Audio module (yeet_media_audio.h).
//
// Self-contained: each case writes a WAV with known bytes to a temp file, decodes
// it, and checks the format and exact reconstructed samples. play() is exercised
// too — with no audio device present it must return false WITHOUT crashing, which
// is the contract for "the alert couldn't sound". Build: see tests/CMakeLists.txt
// (test_audio), or:
//   g++ -std=c++17 test_audio.cpp ../yeet_media_audio.cpp -I.. -lasound -o test_audio

#include "yeet_media_audio.h"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <string>
#include <fstream>
#include <cmath>

using namespace ::Yeet::Core;
using namespace ::Yeet::Media::Audio;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

// ── byte writers ─────────────────────────────────────────────────────────────
static void put_u16(std::vector<unsigned char>& b, uint16_t v) { b.push_back(v & 0xFF); b.push_back(v >> 8); }
static void put_u32(std::vector<unsigned char>& b, uint32_t v) {
    b.push_back(v & 0xFF); b.push_back((v >> 8) & 0xFF); b.push_back((v >> 16) & 0xFF); b.push_back((v >> 24) & 0xFF);
}
static void put_tag(std::vector<unsigned char>& b, const char* t) { for (int i = 0; i < 4; ++i) b.push_back((unsigned char)t[i]); }

// Build a canonical WAV with a caller-supplied data chunk.
static std::vector<unsigned char> wav(uint16_t fmt, uint16_t channels, uint32_t rate,
                                      uint16_t bits, const std::vector<unsigned char>& data) {
    std::vector<unsigned char> b;
    uint16_t blockAlign = channels * (bits / 8);
    uint32_t byteRate = rate * blockAlign;
    put_tag(b, "RIFF"); put_u32(b, (uint32_t)(36 + data.size())); put_tag(b, "WAVE");
    put_tag(b, "fmt "); put_u32(b, 16);
    put_u16(b, fmt); put_u16(b, channels); put_u32(b, rate);
    put_u32(b, byteRate); put_u16(b, blockAlign); put_u16(b, bits);
    put_tag(b, "data"); put_u32(b, (uint32_t)data.size());
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

static std::string write_tmp(const std::vector<unsigned char>& bytes, const char* name) {
    std::string path = std::string("/tmp/_yeet_audio_") + name + ".wav";
    std::ofstream f(path, std::ios::binary);
    f.write((const char*)bytes.data(), (std::streamsize)bytes.size());
    return path;
}

int main() {
    // ── 16-bit stereo: exact round-trip ──────────────────────────────────────
    {
        std::vector<int16_t> want = {1000,-1000, 2000,-2000, 3000,-3000, 4000,-4000};
        std::vector<unsigned char> data;
        for (int16_t s : want) put_u16(data, (uint16_t)s);
        auto clip = AudioClip::fromWavFile(write_tmp(wav(1, 2, 44100, 16, data), "s16"));
        CHECK(clip->sampleRate() == 44100);
        CHECK(clip->channels() == 2);
        CHECK(clip->frameCount() == 4);
        CHECK(std::fabs(clip->durationSeconds() - 4.0/44100.0) < 1e-9);
        CHECK(clip->samples() == want);                 // bit-exact
        // play() returns true once it reaches a working audio device and false on
        // no-device / unsupported format; either way it must never throw. CI has no
        // sound card (returns false); a desktop with audio returns true after a ~90us
        // inaudible blip. Assert only the cross-environment contract: no exception.
        bool play_threw = false;
        try { clip->play(); } catch (...) { play_threw = true; }
        CHECK(!play_threw);
    }

    // ── 8-bit mono: unsigned, centre 128 -> (x-128)<<8 ───────────────────────
    {
        std::vector<unsigned char> data = {128, 255, 0, 192};   // -> 0, 32512, -32768, 16384
        auto clip = AudioClip::fromWavFile(write_tmp(wav(1, 1, 8000, 8, data), "u8"));
        CHECK(clip->sampleRate() == 8000);
        CHECK(clip->channels() == 1);
        CHECK(clip->frameCount() == 4);
        std::vector<int16_t> want = {0, (int16_t)((255-128)<<8), (int16_t)-32768, (int16_t)((192-128)<<8)};
        CHECK(clip->samples() == want);
    }

    // ── 24-bit mono: signed LE, decoded >> 8 ─────────────────────────────────
    {
        // values 0x000100 (256) and 0xFFFF00 (-256) little-endian
        std::vector<unsigned char> data = {0x00,0x01,0x00,  0x00,0xFF,0xFF};
        auto clip = AudioClip::fromWavFile(write_tmp(wav(1, 1, 22050, 24, data), "s24"));
        CHECK(clip->frameCount() == 2);
        CHECK(clip->samples()[0] == (int16_t)(256 >> 8));     // 1
        CHECK(clip->samples()[1] == (int16_t)((-256) >> 8));  // -1
    }

    // ── 32-bit float mono: clamp(f * 32767) ──────────────────────────────────
    {
        float fs[3] = {0.0f, 1.0f, -1.0f};
        std::vector<unsigned char> data(sizeof(fs));
        std::memcpy(data.data(), fs, sizeof(fs));
        auto clip = AudioClip::fromWavFile(write_tmp(wav(3, 1, 48000, 32, data), "f32"));
        CHECK(clip->sampleRate() == 48000);
        CHECK(clip->frameCount() == 3);
        CHECK(clip->samples()[0] == 0);
        CHECK(clip->samples()[1] == 32767);
        CHECK(clip->samples()[2] == -32767);
    }

    // ── fromFile sniffs WAV ──────────────────────────────────────────────────
    {
        std::vector<unsigned char> data; put_u16(data, 0); put_u16(data, 0);
        auto clip = AudioClip::fromFile(write_tmp(wav(1, 2, 44100, 16, data), "sniff"));
        CHECK(clip->channels() == 2);
    }

    // ── malformed / unsupported inputs raise ─────────────────────────────────
    {
        std::vector<unsigned char> junk = {'N','O','P','E', 0,0,0,0, 'X','X','X','X'};
        bool threw = false;
        try { AudioClip::fromWavFile(write_tmp(junk, "junk")); }
        catch (const Exception&) { threw = true; }
        CHECK(threw);
    }
    {
        bool threw = false;
        try { AudioClip::fromWavFile("/tmp/_does_not_exist_yeet.wav"); }
        catch (const Exception&) { threw = true; }
        CHECK(threw);
    }
    {
        // compressed format tag (e.g. 0x0011 ADPCM) is rejected
        std::vector<unsigned char> data = {0,0,0,0};
        bool threw = false;
        try { AudioClip::fromWavFile(write_tmp(wav(0x0011, 1, 8000, 16, data), "adpcm")); }
        catch (const Exception&) { threw = true; }
        CHECK(threw);
    }

    if (g_failures == 0) { printf("ALL AUDIO TESTS PASSED\n"); return 0; }
    printf("%d FAILURE(S)\n", g_failures);
    return 1;
}
