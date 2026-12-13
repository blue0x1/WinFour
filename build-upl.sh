#!/bin/sh
# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# Builds the PS4 UEFI payload (Build/UefiPayloadPkgX64/UniversalPayload.elf).
# First run: gets EDK2 at the commit our patch is made for and applies it.
EDK2_COMMIT=6951dfe7d59d144a3a980bd7eda699db2d8554ac
cd "$(dirname "$0")" || exit 1
if [ ! -d edk2 ]; then
  git clone https://github.com/tianocore/edk2.git edk2 && git -C edk2 checkout -q "$EDK2_COMMIT" \
    && git -C edk2 submodule update --init --depth 1 \
    && git -C edk2 apply "$PWD/patches/edk2-ps4.patch" && make -C edk2/BaseTools || exit 1
fi
cd edk2 || exit 1
export PATH="$PWD/../tools/acpica/usr/bin:$PATH" WORKSPACE="$PWD"
. ./edksetup.sh >/dev/null 2>&1
exec python3 UefiPayloadPkg/UniversalPayloadBuild.py -t GCC -b DEBUG \
  -D TIMER_SUPPORT=LAPIC -D RAM_DISK_ENABLE=TRUE -D PS2_MOUSE_ENABLE=FALSE -D SD_ENABLE=FALSE \
  -D DISABLE_SERIAL_TERMINAL=TRUE -D MAX_LOGICAL_PROCESSORS=1 \
  -p gEfiMdePkgTokenSpaceGuid.PcdFSBClock=100000000 \
  -p gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel=0 \
  -p gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask=0x00 \
  -p gEfiMdePkgTokenSpaceGuid.PcdReportStatusCodePropertyMask=0x06 "$@"
