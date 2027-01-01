// Yeet.Media.Audio and Yeet.Media.MIDI with inputs a careful caller would not send.
// No sound hardware: playback goes to ALSA's "file" device (run.sh points the default
// device at it), and the MIDI port's write is replaced by a recorder.
#include "yeet_media_audio.h"
#include "yeet_media_midi.h"
#include <alsa/asoundlib.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace Yeet::Media::Audio;
using namespace Yeet::Media::MIDI;
// ---- a recorder in place of the MIDI port's write: accepts at most `g_accept` bytes a call
static std::string g_written; static size_t g_accept = 1 << 20; static int g_calls = 0;
extern "C" ssize_t snd_rawmidi_write(snd_rawmidi_t*, const void* buf, size_t n) { ++g_calls; size_t k = n < g_accept ? n : g_accept; g_written.append((const char*)buf, k); return (ssize_t)k; }
extern "C" int snd_rawmidi_drain(snd_rawmidi_t*) { return 0; }
extern "C" int snd_rawmidi_close(snd_rawmidi_t*) { return 0; }

static void le16(std::string& s, unsigned v) { s.push_back((char)(v & 255)); s.push_back((char)(v >> 8)); }
static void le32(std::string& s, unsigned v) { le16(s, v & 0xFFFF); le16(s, v >> 16); }
static std::string wav(unsigned fmt, unsigned ch, unsigned rate, unsigned bits, const std::string& data) {
    std::string f = "RIFF"; le32(f, 36 + (unsigned)data.size()); f += "WAVEfmt "; le32(f, 16); le16(f, fmt); le16(f, ch); le32(f, rate);
    le32(f, rate * ch * bits / 8); le16(f, ch * bits / 8); le16(f, bits); f += "data"; le32(f, (unsigned)data.size()); f += data; return f;
}
static std::string put(const std::string& bytes) { std::string p = "/tmp/_au1_probe.wav"; std::ofstream(p, std::ios::binary).write(bytes.data(), (std::streamsize)bytes.size()); return p; }
static std::string floats(std::initializer_list<float> v) { std::string d; for (float f : v) d.append((const char*)&f, 4); return d; }
static std::string show(const AudioClip& c) { std::string r = std::to_string(c.sampleRate()) + " Hz, " + std::to_string(c.channels()) + " ch, " + std::to_string(c.frameCount()) + " frames:"; for (size_t i = 0; i < c.samples().size() && i < 6; ++i) r += " " + std::to_string(c.samples()[i]); return r; }
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(10); if (strstr(what, "/dev/")) { struct rlimit rl = {2LL << 30, 2LL << 30}; setrlimit(RLIMIT_AS, &rl); } std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::bad_alloc&) { r = "OUT OF MEMORY (native std::bad_alloc under a 2 GiB limit)"; }
        catch (const std::exception& e) { r = std::string("NATIVE C++ exception, not a Yeet one: ") + e.what(); }
        printf("   %-52s -> %s\n", what, r.substr(0, 170).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-52s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS (stopped by the probe after 10 s)" : "PROCESS KILLED");
}
int main() {
    printf("== WAV decode: float samples outside -1..1\n");
    child("float 0.5, 2.0, -2.0, 1e30, -1e30", [] { return show(*AudioClip::fromWavFile(put(wav(3, 1, 8000, 32, floats({0.5f, 2.0f, -2.0f, 1e30f, -1e30f}))))); });
    child("float NaN, +inf, -inf", [] { float n = std::numeric_limits<float>::quiet_NaN(), i = std::numeric_limits<float>::infinity(); return show(*AudioClip::fromWavFile(put(wav(3, 1, 8000, 32, floats({n, i, -i}))))); });
    printf("== WAV decode: sample sizes the decoder has no rule for\n");
    child("12-bit integer PCM (bits = 12)", [] { return show(*AudioClip::fromWavFile(put(wav(1, 1, 8000, 12, std::string("\x10\x20\x30\x40", 4))))); });
    child("40-bit integer PCM (bits = 40)", [] { return show(*AudioClip::fromWavFile(put(wav(1, 1, 8000, 40, std::string(10, '\x55'))))); });
    child("16-bit FLOAT (format 3, bits = 16)", [] { return show(*AudioClip::fromWavFile(put(wav(3, 1, 8000, 16, std::string(4, '\x55'))))); });
    printf("== WAV decode: header values\n");
    child("sample rate 4,000,000,000", [] { auto c = AudioClip::fromWavFile(put(wav(1, 1, 4000000000u, 16, std::string(4, '\x01')))); return show(*c) + "  durationSeconds=" + std::to_string(c->durationSeconds()); });
    child("65,535 channels", [] { auto c = AudioClip::fromWavFile(put(wav(1, 65535, 8000, 8, std::string(65535, '\x80')))); return show(*c) + "  play=" + (c->play() ? "true" : "false"); });
    printf("== paths\n");
    child("fromWavFile:\"/dev/zero\"", [] { return show(*AudioClip::fromWavFile("/dev/zero")); });
    child("fromFile:\"/dev/zero\"", [] { return show(*AudioClip::fromFile("/dev/zero")); });
    child("fromWavFile: a directory", [] { return show(*AudioClip::fromWavFile("/tmp")); });
    child("fromWavFile: \"<good file>\\0.mp3\"", [] { std::string p = put(wav(1, 1, 8000, 16, std::string(4, '\x01'))); return show(*AudioClip::fromWavFile(p + std::string("\0.mp3", 5))); });
    printf("== playback (to ALSA's file device)\n");
    child("play 4 frames of 16-bit stereo", [] { unlink("/tmp/_au1_out.raw"); std::string d; for (int v : {1000, -1000, 2000, -2000, 3000, -3000, 4000, -4000}) le16(d, (unsigned)(v & 0xFFFF));
        bool ok = AudioClip::fromWavFile(put(wav(1, 2, 44100, 16, d)))->play(); std::ifstream in("/tmp/_au1_out.raw", std::ios::binary); std::string got((std::istreambuf_iterator<char>(in)), {}); 
        return std::string("play=") + (ok ? "true" : "false") + ", device received " + std::to_string(got.size()) + " bytes, " + (got == d ? "identical to the samples" : "DIFFERENT from the samples"); });
    child("play an empty clip", [] { return std::string("play=") + (AudioClip::fromWavFile(put(wav(1, 1, 8000, 16, "")))->play() ? "true" : "false"); });
    printf("== MIDI encoders (bytes in hex)\n");
    auto hexs = [](const std::string& s) { std::string r; char t[4]; for (unsigned char c : s) { snprintf(t, 4, "%02X ", c); r += t; } return r; };
    auto hex = [&](const Yeet::Core::Bytes& b) { return hexs(b.toString()); };
    child("noteOn:60 velocity:100 channel:0", [&] { return hex(Midi::noteOn(60, 100, 0)); });
    child("noteOn:200 velocity:300 channel:16", [&] { return hex(Midi::noteOn(200, 300, 16)) + " (note 72, velocity 44, channel 0)"; });
    child("noteOn:60 velocity:128 channel:0", [&] { return hex(Midi::noteOn(60, 128, 0)) + " (velocity 0: a Note On with velocity 0 is a Note OFF)"; });
    child("controlChange:7 value:-1 channel:0", [&] { return hex(Midi::controlChange(7, -1, 0)); });
    child("pitchBend:999999 channel:0", [&] { return hex(Midi::pitchBend(999999, 0)) + " (clamped, where the others wrap)"; });
    printf("== MIDI send\n");
    child("send: when the port takes 2 bytes of a 3-byte message", [&] { MidiOut out((void*)0x1); g_accept = 2; g_written.clear(); bool ok = out.send(Midi::noteOn(60, 100, 0));
        std::string r = std::string("send=") + (ok ? "true" : "false") + ", port received: " + hexs(g_written); return r; });
    child("send: bytes 0x00 0xFF 0x80 pass through unchanged", [&] { MidiOut out((void*)0x1); g_accept = 1 << 20; g_written.clear(); Yeet::Core::Bytes b; b.appendByte(0xF0); b.appendByte(0x00); b.appendByte(0xFF); b.appendByte(0x80); b.appendByte(0xF7); out.send(b); return hexs(g_written); });
    child("open:\"hw:99,99,99\"", [] { MidiOut::open("hw:99,99,99"); return std::string("opened?"); });
}
