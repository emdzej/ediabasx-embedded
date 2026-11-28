#!/bin/sh
# Build edx for the BMW MK4 nav (OS-9000/MIPS) with the NavX SDK.
set -e
cd "$(dirname "$0")/../.."
SDK=${NAVX_SDK:-../navx-sdk}
mkdir -p build-os9
node "$SDK/dist/cli.js" src/*.c platform/os9/loaders.c platform/os9/serial.c test/run.c \
  -o build-os9/edx --name edx "--cflags=-Iinclude -Isrc -I${NAVX_FIRMWARE:-../navx-firmware}/navxd -DEDXN_OS9" --pad-hilo --stack 196608
