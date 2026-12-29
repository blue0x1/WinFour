#!/bin/sh
# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# Builds out/windows-ps4-rootfs.tar.xz: the "Windows" entry for PS4 Multiboot.
# Copy it to /user/home/ on the PS4 (with the Windows ISO) and choose Windows
# in the Multiboot menu. bootargs.txt needs crashkernel=32M@512M.
set -e
cd "$(dirname "$0")"
OUT=out; R=$OUT/root
rm -rf "$R"; mkdir -p "$R" "$OUT"
mkdir -p "$R/bin" "$R/sbin" "$R/etc/ps4-distro" "$R/usr/lib/ps4-windows" "$R/var/lib/ps4-windows" \
         "$R/proc" "$R/sys" "$R/dev" "$R/mnt" "$R/tmp" "$R/root" "$R/usr/local/sbin"
cp tools/bbs/usr/bin/busybox "$R/bin/busybox"
ln -s busybox "$R/bin/sh"
install -m 0755 distro/init "$R/sbin/init"
echo "Windows" > "$R/etc/ps4-distro/name"
cp distro/logo.rgba "$R/etc/ps4-distro/logo.rgba"
printf 'root:x:0:0:root:/root:/bin/sh\nwindows:x:1000:1000:winFour:/root:/bin/sh\n' > "$R/etc/passwd"
printf 'root:x:0:\nwindows:x:1000:\n' > "$R/etc/group"
printf 'NAME="winFour"\nID=windows-ps4\nPRETTY_NAME="winFour (UEFI starter)"\n' > "$R/etc/os-release"
cp loader/stub.bin loader/ps4-uefi-boot loader/ps4-vdisk loader/ps4-winfix edk2/Build/UefiPayloadPkgX64/UniversalPayload.elf "$R/usr/lib/ps4-windows/"
# Baikal PS4s get this branch's hypervisor and boot loader; every other PS4 gets
# exactly v1.0.0's (built from its loader sources, commit $CLASSIC), so the
# Baikal changes can't touch them.
CLASSIC=a1faf41
CL=$(mktemp -d)
git archive "$CLASSIC" loader | tar -x -C "$CL"
# v1.0.2: F_GPU_IH_OFF (flag 1048576), set by init only for Windows Setup
for p in patches/classic/*.patch; do patch -s -d "$CL" -p1 < "$p"; done
make -s -C "$CL/loader" stub.bin ps4-uefi-boot
mv "$R/usr/lib/ps4-windows/stub.bin" "$R/usr/lib/ps4-windows/stub-baikal.bin"
mv "$R/usr/lib/ps4-windows/ps4-uefi-boot" "$R/usr/lib/ps4-windows/ps4-uefi-boot-baikal"
cp "$CL/loader/stub.bin" "$CL/loader/ps4-uefi-boot" "$R/usr/lib/ps4-windows/"
# fat PS4s (GPU 1002:9920) get v1.0.0's hypervisor plus loader/fat/hv-fat.patch:
# when AMD-V is missing it stops with a coloured bar and a reason on the screen
# (without the USB check and the picture repair, which are for the PS4 Pro)
for p in 0007-picture-repair 0006-usb-check; do patch -s -R -d "$CL" -p1 < patches/classic/$p.patch; done
patch -s -d "$CL" -p1 < loader/fat/hv-fat.patch
make -s -C "$CL/loader" stub.bin
cp "$CL/loader/stub.bin" "$R/usr/lib/ps4-windows/stub-fat.bin"
rm -rf "$CL"
install -m 0755 tools/fbui/fbui-static "$R/usr/lib/ps4-windows/fbui"
# wimlib (the build PC's own, with its libraries): the start-up adds
# autounattend.xml to the ISO's boot.wim, so Windows installs with no questions.
cp distro/autounattend.xml "$R/usr/lib/ps4-windows/autounattend.xml"
mkdir -p "$R/usr/lib/ps4-windows/wim"
for f in /usr/bin/wimlib-imagex /lib64/ld-linux-x86-64.so.2 $(ldd /usr/bin/wimlib-imagex | awk '$3 ~ /^\// {print $3}'); do
    cp -L "$f" "$R/usr/lib/ps4-windows/wim/"
done
chmod 0755 "$R/usr/lib/ps4-windows/wim/"*
# PS4 drivers for Windows (C:\ps4, run at the end of Windows setup): the AMD
# GPU driver is made on the PS4 from the user's AMD download with 7-Zip (the
# build PC's own, with its libraries), our patch (ps4-binpatch) and INF edit.
mkdir -p "$R/usr/lib/ps4-windows/amd" "$R/usr/lib/ps4-windows/7z"
cp distro/amd/winfour-fix.* distro/amd/fix-amd-driver.* distro/amd/install.ps1 distro/amd/SetupComplete.cmd distro/amd/inf.awk distro/amd/reg.txt \
   distro/amd/amdkmdag.ps4patch distro/amd/amdkmdag-pro.ps4patch distro/amd/atidxx64-pro.ps4patch \
   distro/amd/atidxx32-pro.ps4patch tools/devrestart/devrestart.exe gpu-driver/ps4gpu-test.cer "$R/usr/lib/ps4-windows/amd/"
gcc -O2 -Wall -static -o "$R/usr/lib/ps4-windows/ps4-binpatch" tools/binpatch/ps4-binpatch.c
for f in /usr/lib/7zip/7z /usr/lib/7zip/7z.so /lib64/ld-linux-x86-64.so.2 $(ldd /usr/lib/7zip/7z | awk '$3 ~ /^\// {print $3}'); do
    cp -L "$f" "$R/usr/lib/ps4-windows/7z/"
done
chmod 0755 "$R/usr/lib/ps4-windows/7z/"* "$R/usr/lib/ps4-windows/ps4-binpatch"
chmod 0755 "$R/usr/lib/ps4-windows/ps4-uefi-boot" "$R/usr/lib/ps4-windows/ps4-uefi-boot-baikal" "$R/usr/lib/ps4-windows/ps4-vdisk" "$R/usr/lib/ps4-windows/ps4-winfix"
# Multiboot reads etc/ps4-distro first (within the first 4 MB of the archive).
( cd "$R" && tar --owner=0 --group=0 --numeric-owner -cf - ./etc/ps4-distro \
    $(find . -mindepth 1 -maxdepth 1 ! -name etc | sort) ./etc/passwd ./etc/group ./etc/os-release ) \
    | xz -9e -T0 > "$OUT/windows-ps4-rootfs.tar.xz"
ls -la "$OUT/windows-ps4-rootfs.tar.xz"
