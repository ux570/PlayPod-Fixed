#!/bin/sh
# Builds dist/PlayPod-<version>.zip. See "Building from source" in README.md.
set -eu
cd "$(dirname "$0")"
: "${PS5_PAYLOAD_SDK:?set it to the ps5-payload-sdk folder}"
: "${LIBSMB2_DIR:?set it to a PS5 build of libsmb2 6.1.0 (include/ and lib/libsmb2.a)}"
: "${OPENSSL_DIR:?set it to a PS5 build of OpenSSL 3 (include/ and lib/)}"
export PS5_PAYLOAD_SDK
CC="$PS5_PAYLOAD_SDK/bin/prospero-clang"
VERSION=$(cat VERSION)
OUT=dist/PlayPod-$VERSION
rm -rf build "$OUT" "$OUT.zip" dist/playpod.elf
mkdir -p build "$OUT"

python3 player/tools/make_phone_page.py
"$CC" -O2 -Wall -Wextra -Wno-unused-parameter -D_DEFAULT_SOURCE -D__PROSPERO__ -I"$LIBSMB2_DIR/include" \
  -Ithird_party/radio/player -pthread -c third_party/radio/player/decoders.c -o build/decoders.o
"$CC++" -std=c++17 -O2 -Wall -Wextra -Werror -D_DEFAULT_SOURCE -D__PROSPERO__ \
  -I"$LIBSMB2_DIR/include" -Ithird_party/radio/player -Ioverlay/src/app -Isrc -I"$OPENSSL_DIR/include" -pthread \
  player/musicd.cpp build/decoders.o "$LIBSMB2_DIR/lib/libsmb2.a" "$OPENSSL_DIR/lib/libssl.a" "$OPENSSL_DIR/lib/libcrypto.a" \
  -o build/vintendo-musicd.elf
python3 player/tests/verify_thread_stack_frames.py build
make -C overlay

# One file for the PS5, carrying the player, the card and its pictures.
set -- /user/data/playpod/vintendo-musicd.elf=build/vintendo-musicd.elf \
  /user/data/playpod/vintendo-shellui-service.elf=overlay/build/vintendo-shellui-service.elf
for picture in overlay/assets/music/*.png; do
  set -- "$@" "/user/data/vintendo-native-ui/music/assets/$(basename "$picture")=$picture"
done
python3 launcher/make_bundle.py build "$@"
"$CC" -O2 -Wall -Wextra -Werror -Ibuild launcher/playpod.c build/bundle.S -o dist/playpod.elf

cp dist/playpod.elf README.md CHANGELOG.md LICENSE NOTICE.md music.conf.example "$OUT/"
cp third_party/libsmb2/LICENCE-LGPL-2.1.txt "$OUT/"
(cd "$OUT" && find . -type f ! -name SHA256SUMS.txt | LC_ALL=C sort | xargs sha256sum > SHA256SUMS.txt)
python3 -c 'import shutil,sys; shutil.make_archive(sys.argv[1],"zip","dist",sys.argv[2])' "$OUT" "PlayPod-$VERSION"
(cd dist && sha256sum "PlayPod-$VERSION.zip" | tee "PlayPod-$VERSION.zip.sha256"; sha256sum playpod.elf)
