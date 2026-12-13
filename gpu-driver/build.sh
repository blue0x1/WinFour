#!/bin/sh
# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# Builds ps4gpu.sys with mingw-w64 (no WDK): ReactOS public-domain / MIT WDDM headers in inc/
set -e
cd "$(dirname "$0")"
CC=x86_64-w64-mingw32-gcc
CFLAGS="-O2 -Wall -Wno-unknown-pragmas -include inc/ps4pre.h -Iinc -I/usr/x86_64-w64-mingw32/include/ddk -D_AMD64_ \
 -DNTDDI_VERSION=0x0A000000 -D_WIN32_WINNT=0x0A00 -DDXGKDDI_INTERFACE_VERSION=0x300E \
 -fno-stack-protector -mno-red-zone -fno-asynchronous-unwind-tables"
OBJS=""
for f in *.c; do $CC $CFLAGS -c "$f" -o "${f%.c}.o"; OBJS="$OBJS ${f%.c}.o"; done
$CC -shared -nostdlib -Wl,--subsystem,native -Wl,--entry,DriverEntry -Wl,--image-base,0x140000000 \
    $OBJS -lntoskrnl -lhal -o ps4gpu.sys
# test-sign the .sys (embedded signature); install.ps1 makes and signs the catalog on Windows
if [ ! -f ps4gpu-test.pfx ]; then
  openssl req -x509 -newkey rsa:2048 -sha256 -days 3650 -nodes -subj "/CN=ps4gpu test" \
    -addext "extendedKeyUsage=codeSigning" -addext "basicConstraints=critical,CA:FALSE" -addext "keyUsage=critical,digitalSignature" -keyout cert.key -out ps4gpu-test.cer
  openssl pkcs12 -export -inkey cert.key -in ps4gpu-test.cer -out ps4gpu-test.pfx -passout pass:ps4gpu
  rm -f cert.key
fi
osslsigncode sign -pkcs12 ps4gpu-test.pfx -pass ps4gpu -h sha256 -in ps4gpu.sys -out ps4gpu.signed.sys
mv ps4gpu.signed.sys ps4gpu.sys
rm -f *.o
ls -l ps4gpu.sys
