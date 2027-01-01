// Random and mutated WAV files through the decoder under AddressSanitizer + UBSan
// (float-to-integer conversion checks included): nothing may crash or report.
#include "yeet_media_audio.h"
#include <cstdio>
#include <fstream>
#include <random>
#include <unistd.h>
using namespace Yeet::Media::Audio;
static void le16(std::string& s, unsigned v) { s.push_back((char)(v & 255)); s.push_back((char)((v >> 8) & 255)); }
static void le32(std::string& s, unsigned v) { le16(s, v & 0xFFFF); le16(s, v >> 16); }
int main(int argc, char** argv) {
    long N = argc > 1 ? atol(argv[1]) : 200000; std::mt19937_64 rng(20261207);
    const unsigned fmts[] = {1, 3, 0xFFFE, 0x11, 0}, bitsv[] = {8, 16, 24, 32, 64, 12, 40, 0, 65535}, chans[] = {1, 2, 6, 0, 65535};
    std::string path = "/tmp/_wavfuzz_" + std::to_string(getpid()) + ".wav"; long decoded = 0, refused = 0;
    for (long it = 0; it < N; ++it) {
        unsigned fmt = fmts[rng() % 5], bits = bitsv[rng() % 9], ch = chans[rng() % 5], rate = rng() % 3 ? 8000 : (unsigned)rng();
        std::string data; size_t n = rng() % 200; for (size_t i = 0; i < n; ++i) data.push_back((char)(rng() % 4 ? rng() : 0xFF));
        std::string f = "RIFF"; le32(f, (unsigned)rng()); f += "WAVE";
        if (rng() % 8) { f += "fmt "; unsigned fl = rng() % 4 ? 16 : (rng() % 2 ? 40 : (unsigned)(rng() % 64)); le32(f, fl); le16(f, fmt); le16(f, ch); le32(f, rate); le32(f, 0); le16(f, 0); le16(f, bits); for (unsigned i = 16; i < fl; ++i) f.push_back((char)rng()); }
        if (rng() % 6 == 0) { f += "LIST"; le32(f, rng() % 3 ? 5 : 0xFFFFFFFFu); f += "junk!"; f.push_back(0); }
        if (rng() % 8) { f += "data"; le32(f, rng() % 4 ? (unsigned)data.size() : (unsigned)rng()); f += data; }
        for (int k = (int)(rng() % 3); k > 0; --k) f[rng() % f.size()] = (char)rng();
        if (rng() % 8 == 0) f.resize(rng() % f.size());
        std::ofstream(path, std::ios::binary).write(f.data(), (std::streamsize)f.size());
        try { auto c = (rng() % 2 ? AudioClip::fromWavFile(path) : AudioClip::fromFile(path)); decoded++; (void)c->durationSeconds(); (void)c->frameCount(); }
        catch (const Yeet::Core::Exception&) { refused++; }
    }
    unlink(path.c_str());
    printf("   %ld files: %ld decoded, %ld refused; no crash, no sanitizer report\n", N, decoded, refused);
}
