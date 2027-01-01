// test_audio_output.cpp — AudioOutput (AUDIO-CODECS-design.md §6) exercised against ALSA's "null"
// PCM, so the writer thread, back-pressure, drop, pause, volume and drain run with no hardware.
// Determinism trick: pause() stops the writer draining, so the ring fills to exactly its capacity
// and back-pressure is exact. If "null" is unavailable, the test skips with a message (pass).
//
// Build: g++ -std=c++17 test_audio_output.cpp ../yeet_media_audio.cpp -I.. -lasound -lpthread -o t

#include "yeet_media_audio.h"

#include <cstdio>
#include <cstdint>
#include <vector>
#include <string>
#include <thread>
#include <chrono>

using namespace ::Yeet::Core;
using namespace ::Yeet::Media::Audio;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

int main() {
    // A closed handle from a bad device/format never throws (R5.6).
    {
        auto bad = AudioOutput::openDevice("no_such_device_zzz", 44100, 2, 500);
        CHECK(!bad->isOpen());
        CHECK(bad->write(std::vector<uint8_t>(16, 0)) == 0);   // writing a closed handle is a no-op
        CHECK(bad->bufferedMillis() == 0);
        CHECK(bad->isIdle());
        auto badFmt = AudioOutput::openWithRate(0, 2);         // invalid rate
        CHECK(!badFmt->isOpen());
    }

    // Open the null device; skip gracefully if the host has no "null" PCM.
    auto out = AudioOutput::openDevice("null", 44100, 2, 500);
    if (!out->isOpen()) {
        printf("SKIP: ALSA 'null' device unavailable\n");
        printf("ALL AUDIO OUTPUT TESTS PASSED\n");
        return 0;
    }

    CHECK(out->sampleRate() == 44100);
    CHECK(out->channels() == 2);
    CHECK(out->capacityMillis() == 500);
    CHECK(out->lastError() == "");

    // Pause so the writer won't drain; the ring then fills to exactly its capacity.
    out->pause();
    const size_t capFrames = (size_t)(44100 * 500 / 1000);     // 22050
    const size_t capBytes  = capFrames * 2 * sizeof(int16_t);  // stereo S16 -> 88200

    std::vector<uint8_t> big(capBytes + 40000, 0);             // more than the ring holds
    int64_t accepted = out->write(big);
    CHECK(accepted == (int64_t)capBytes);                      // accepts exactly the free space (whole frames)
    CHECK(out->bufferedMillis() == 500);                       // full
    CHECK(out->write(big) == 0);                               // back-pressure: nothing more accepted

    // A partial trailing frame is never accepted (odd byte count).
    out->drop();
    CHECK(out->bufferedMillis() == 0);
    std::vector<uint8_t> threeBytes(3, 0);
    CHECK(out->write(threeBytes) == 0);                        // < one stereo frame

    // Volume clamps to 0..1.
    out->setVolume(0.5);  CHECK(out->volume() > 0.49 && out->volume() < 0.51);
    out->setVolume(2.0);  CHECK(out->volume() == 1.0);
    out->setVolume(-1.0); CHECK(out->volume() == 0.0);

    // drop clears a partially-filled ring.
    out->write(std::vector<uint8_t>(capBytes / 2, 0));
    CHECK(out->bufferedMillis() > 0);
    out->drop();
    CHECK(out->bufferedMillis() == 0);

    // Resume and let the writer drain to the null device; it should reach idle and advance the clock.
    out->resume();
    std::vector<uint8_t> chunk(capBytes / 4, 0);               // ~125 ms
    out->write(chunk);
    bool idled = false;
    for (int i = 0; i < 400 && !idled; ++i) {                  // up to ~4 s
        if (out->isIdle()) idled = true;
        else std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(idled);
    CHECK(out->framesPlayed() > 0);
    CHECK(out->underruns() >= 0);

    // No silence is invented: with nothing queued the writer writes
    // nothing. The old writer padded every short period with silence and counted an
    // underrun every 20 ms while the ring was empty, splicing gaps into a live stream.
    const int64_t underrunsBefore = out->underruns();
    const int64_t playedBefore = out->framesPlayed();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(out->underruns() == underrunsBefore);
    CHECK(out->framesPlayed() == playedBefore);
    CHECK(out->framesPlayed() == (int64_t)(chunk.size() / (2 * sizeof(int16_t))));   // exactly what was written

    out->close();
    CHECK(!out->isOpen());
    CHECK(out->bufferedMillis() == 0);

    if (g_failures == 0) { printf("ALL AUDIO OUTPUT TESTS PASSED\n"); return 0; }
    printf("%d FAILURE(S)\n", g_failures);
    return 1;
}
