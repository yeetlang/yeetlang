// test_audio_review_20261207.cpp — regression tests for the review of
// Yeet.Media.Audio.
//
// No sound card is needed, and none is used. The playback test gives ALSA a configuration
// of its own in which the default device is the "file" plugin, and reads back what the
// device was given; where that plugin is not available it says so and checks nothing.
//
// A standalone harness (its own main, no Catch2), like test_audio.cpp: the gate's own
// tests expect this module's C++ tests to link without Catch2.

#include <cstdio>
#include <functional>
#include "yeet_media_audio.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <vector>
#include <unistd.h>

using namespace ::Yeet::Media::Audio;

static int g_failures = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { ++g_failures; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); } } while (0)
// The call must raise a Yeet Exception whose message contains `part`.
static void check_raises(int line, const char* part, const std::function<void()>& f) {
    try { f(); }
    catch (const ::Yeet::Core::Exception& e) {
        if (std::string(e.what()).find(part) == std::string::npos) { ++g_failures; printf("FAIL line %d: raised \"%s\", expected it to mention \"%s\"\n", line, e.what(), part); }
        return;
    }
    catch (const std::exception& e) { ++g_failures; printf("FAIL line %d: a native exception, not a Yeet one: %s\n", line, e.what()); return; }
    ++g_failures; printf("FAIL line %d: did not raise (expected \"%s\")\n", line, part);
}
#define RAISES(expr, part) check_raises(__LINE__, part, [&] { (void)(expr); })

namespace {
void le16(std::string& s, unsigned v) { s.push_back((char)(v & 255)); s.push_back((char)((v >> 8) & 255)); }
void le32(std::string& s, unsigned v) { le16(s, v & 0xFFFF); le16(s, v >> 16); }
std::string wav(unsigned fmt, unsigned ch, unsigned rate, unsigned bits, const std::string& data) {
    std::string f = "RIFF"; le32(f, 36 + (unsigned)data.size()); f += "WAVEfmt "; le32(f, 16); le16(f, fmt); le16(f, ch); le32(f, rate);
    le32(f, rate * ch * bits / 8); le16(f, ch * bits / 8); le16(f, bits); f += "data"; le32(f, (unsigned)data.size()); f += data; return f;
}
std::string put(const std::string& bytes, const char* tag) {
    std::string p = std::string("/tmp/_yeet_audio_review_") + tag + "_" + std::to_string(::getpid()) + ".wav";
    std::ofstream(p, std::ios::binary).write(bytes.data(), (std::streamsize)bytes.size());
    return p;
}
template <class T> std::string raw(std::initializer_list<T> v) { std::string d; for (T f : v) d.append((const char*)&f, sizeof(T)); return d; }
}  // namespace

static void t1() {   // Audio A-1: float samples out of range clip with their own sign; NaN is silence
    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    auto p = put(wav(3, 1, 8000, 32, raw<float>({0.5f, 2.0f, -2.0f, 1e30f, -1e30f, inf, -inf, nan, 1.0f, -1.0f})), "f32");
    auto c = AudioClip::fromWavFile(p);
    // 1e30 and +infinity used to come out as -32768: full-scale NEGATIVE.
    CHECK(c->samples() == std::vector<int16_t>{16384, 32767, -32768, 32767, -32768, 32767, -32768, 0, 32767, -32767});
    auto q = put(wav(3, 1, 8000, 64, raw<double>({1e300, -1e300, 0.25})), "f64");
    CHECK(AudioClip::fromWavFile(q)->samples() == std::vector<int16_t>{32767, -32768, 8192});
    ::unlink(p.c_str()); ::unlink(q.c_str());
}

static void t2() {   // Audio A-2: a sample size the decoder has no rule for is refused
    for (unsigned bits : {4u, 12u, 20u, 40u, 48u, 64u}) {
        auto p = put(wav(1, 1, 8000, bits, std::string(16, '\x55')), "int");
        RAISES(AudioClip::fromWavFile(p), "unsupported bit depth");
        ::unlink(p.c_str());
    }
    for (unsigned bits : {8u, 16u, 24u}) {
        auto p = put(wav(3, 1, 8000, bits, std::string(24, '\x55')), "flt");
        RAISES(AudioClip::fromWavFile(p), "unsupported bit depth");
        ::unlink(p.c_str());
    }
    for (unsigned bits : {8u, 16u, 24u, 32u}) {                 // the supported ones still decode
        auto p = put(wav(1, 1, 8000, bits, std::string(24, '\x00')), "ok");
        CHECK(AudioClip::fromWavFile(p)->frameCount() == 24 / (bits / 8));
        ::unlink(p.c_str());
    }
}

static void t3() {   // Audio A-3, A-4: only a regular file is read, and the whole path names it
    RAISES(AudioClip::fromWavFile("/dev/zero"), "not a regular file");   // read until memory was gone
    RAISES(AudioClip::fromFile("/dev/zero"), "not a regular file");
    RAISES(AudioClip::fromWavFile("/tmp"), "");     // was a native std::ios_base::failure
    RAISES(Audio::playWavFile("/tmp"), "");
    auto p = put(wav(1, 1, 8000, 16, std::string(4, '\x01')), "nul");
    RAISES(AudioClip::fromWavFile(p + std::string("\0.mp3", 5)), "NUL");  // opened the file before the NUL
    RAISES(AudioClip::fromFile(p + std::string("\0.mp3", 5)), "NUL");
    CHECK(AudioClip::fromFile(p)->frameCount() == 2);
    ::unlink(p.c_str());
    RAISES(AudioClip::fromWavFile("/tmp/_yeet_no_such_audio.wav"), "cannot open");
    auto e = put("", "empty");
    RAISES(AudioClip::fromFile(e), "unrecognised");
    RAISES(AudioClip::fromWavFile(e), "not a RIFF/WAVE");
    ::unlink(e.c_str());
}

static void t4() {   // Audio A-5: a sample rate that does not fit is refused, not made negative
    auto p = put(wav(1, 1, 4000000000u, 16, std::string(4, '\x01')), "rate");
    RAISES(AudioClip::fromWavFile(p), "sample rate");
    ::unlink(p.c_str());
}

static void t5() {   // Audio: play hands the device exactly the decoded samples
    const std::string conf = "/tmp/_yeet_audio_review_asound_" + std::to_string(::getpid()) + ".conf";
    const std::string out  = "/tmp/_yeet_audio_review_out_" + std::to_string(::getpid()) + ".raw";
    // A complete configuration of its own. It must NOT include the system's alsa.conf:
    // that file's hooks load the machine's and the user's settings (PipeWire, PulseAudio,
    // ~/.asoundrc), which define "default" again — the clip then plays on the real sound
    // card and nothing reaches the file.
    std::ofstream(conf) << "pcm.!default { type file slave.pcm { type null } file \"" << out << "\" format \"raw\" }\n";
    ::setenv("ALSA_CONFIG_PATH", conf.c_str(), 1);
    std::string d; for (int v : {1000, -1000, 2000, -2000, 3000, -3000, 4000, -4000}) le16(d, (unsigned)(v & 0xFFFF));
    auto p = put(wav(1, 2, 44100, 16, d), "play");
    auto clip = AudioClip::fromWavFile(p);
    bool played = false;
    try { played = clip->play(); } catch (...) { ++g_failures; printf("FAIL: play raised\n"); }
    if (!played) {
        printf("note: ALSA's file device is not available here; playback not checked\n");
    } else {
        std::ifstream in(out, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(got == d);
    }
    ::unsetenv("ALSA_CONFIG_PATH");
    ::unlink(conf.c_str()); ::unlink(out.c_str()); ::unlink(p.c_str());
}

int main() {
    t1(); t2(); t3(); t4(); t5();
    if (g_failures == 0) { printf("ALL AUDIO REVIEW TESTS PASSED\n"); return 0; }
    printf("%d FAILURE(S)\n", g_failures);
    return 1;
}
