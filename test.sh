#!/bin/sh
# Host tests (Linux: gcc, g++, python3). Needs no console and no PS5 SDK.
set -eu
cd "$(dirname "$0")"
B=build/host
T=player/tests
mkdir -p $B/art-cache
export PYTHONDONTWRITEBYTECODE=1
python3 player/tools/make_phone_page.py
INC="-D_DEFAULT_SOURCE -Ithird_party/libsmb2/include -Ithird_party/radio/player -Ioverlay/src/app -Ioverlay/src -Isrc -pthread"
CXX="g++ -O2 -Wall -Wextra -Werror"
gcc -O2 $INC -c $T/smb2_host_stubs.c -o $B/smb2.o
gcc -O2 -w $INC -c third_party/radio/player/decoders.c -o $B/decoders.o
$CXX -std=c++17 -DVINTENDO_MUSIC_OFFLINE $INC player/musicd.cpp $B/decoders.o $B/smb2.o -o $B/musicd
$CXX -std=c++17 -DVINTENDO_MUSIC_OFFLINE $INC player/musicd.cpp $B/decoders.o $B/smb2.o $T/clock_nanosleep_fail.cpp \
  -Wl,--wrap=clock_nanosleep -o $B/musicd-fallback
$CXX -std=c++17 $INC $T/relay_client.cpp -o $B/relay-client
$CXX -std=c++20 -Wno-format-truncation -D__PROSPERO__ $INC $T/vmt1_production_adapter.cpp -o $B/vmt1-client
$CXX -std=c++20 -Wno-format-truncation $INC overlay/tests/vintendo_music_adapter.cpp -o $B/adapter-test
$CXX -std=c++20 -Wno-format-truncation -Wno-misleading-indentation $INC overlay/tests/music_settings.cpp -o $B/settings-test
g++ -std=c++20 -g -O1 -Wall -Wextra -Werror -Wno-misleading-indentation -pthread overlay/tests/relay.cpp -o $B/relay-test
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -D_DEFAULT_SOURCE -Iplayer $T/track_art_test.cpp -o $B/track-art-test
python3 $T/offline_test.py $B/musicd
python3 $T/make_test_track.py $B/test-track.wav
python3 $T/offline_test.py $B/musicd $B/test-track.wav 144000
for t in library smb_folder_root folder_alphabet phone_remote startup_ready relay_handshake_vmt_isolation large_library share_settings; do
  python3 $T/${t}_test.py $B/musicd
done
VUI_EXPECT_PACER_FALLBACK=1 python3 $T/offline_test.py $B/musicd-fallback $B/test-track.wav 144000
$B/adapter-test
$B/settings-test
$B/relay-test
python3 $T/relay_test.py $B/musicd $B/relay-client $B/test-track.wav
python3 $T/vmt1_production_adapter_test.py $B/musicd $B/vmt1-client
$B/track-art-test $B/art-cache
echo "All host tests passed."
