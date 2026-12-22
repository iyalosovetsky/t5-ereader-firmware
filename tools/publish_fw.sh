#!/bin/sh
# Опублікувати зібрану прошивку на домашньому сервері: плата побачить її в «Налаштування → Оновлення».
# Спершу: pio run -e lilygo-t5-47-s3
set -e
cd "$(dirname "$0")/.."
BIN=.pio/build/lilygo-t5-47-s3/firmware.bin
BUILD=$(sed -n 's/^#define FW_BUILD \([0-9]*\)UL/\1/p' include/fw_build.h)
DATE=$(sed -n 's/^#define FW_BUILD_DATE "\(.*\)"/\1/p' include/fw_build.h)
NO=$(sed -n 's/^#define FW_BUILD_NO \([0-9]*\)/\1/p' include/fw_build.h)
VER=$(sed -n 's/^#define FIRMWARE_VERSION "\(.*\)"/\1/p' include/config.h)
SIZE=$(stat -c %s "$BIN")
printf '{"build": %s, "build_no": %s, "version": "%s.%s-uk %s", "size": %s}\n' "$BUILD" "$NO" "$VER" "$NO" "$DATE" "$SIZE" > .pio/firmware.json
ssh zen4 'mkdir -p ~/calibre-reader/t5-firmware'
scp -q "$BIN" zen4:calibre-reader/t5-firmware/firmware.bin.tmp
scp -q .pio/firmware.json zen4:calibre-reader/t5-firmware/firmware.json.tmp
ssh zen4 'cd ~/calibre-reader/t5-firmware && mv firmware.bin.tmp firmware.bin && mv firmware.json.tmp firmware.json && cat firmware.json'
