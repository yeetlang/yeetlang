#!/usr/bin/env bash
# Review of Yeet.Media.Audio and Yeet.Media.MIDI (2026-12-07). No sound hardware needed;
# needs libasound (headers).
#   au1     — WAV decode of samples and headers the decoder has no rule for, odd paths,
#             playback into ALSA's "file" device, the MIDI encoders, and send: against a
#             port that takes a message in pieces                              (A-1..A-5, M-1..M-3)
#   wavfuzz — random and mutated WAV files through the decoder under ASan + UBSan
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Media.Audio/extern -I$M/Yeet.Media.MIDI/extern"
g++ -std=c++17 -w -O1 $INC "$HERE/au1.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.Media.Audio/extern/yeet_media_audio.cpp" "$M/Yeet.Media.MIDI/extern/yeet_media_midi.cpp" -lasound -lpthread -o "$B/au1" || exit 1
echo "##### au1"; ALSA_CONFIG_PATH="$HERE/asound.conf" "$B/au1" 2>&1 | grep -v "^ALSA lib\|^terminate called\|^  what()"
g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all $INC "$HERE/wavfuzz.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.Media.Audio/extern/yeet_media_audio.cpp" -lasound -lpthread -o "$B/wavfuzz" || exit 1
echo "##### wavfuzz"; "$B/wavfuzz" "${FUZZ_N:-200000}" 2>&1 | grep "files:\|ERROR: AddressSanitizer\|runtime error" | head -4; echo "   exit status ${PIPESTATUS[0]}"
