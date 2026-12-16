<div align="center">

<img src="images/winfour-banner.jpg" alt="winFour" width="100%">

<h1>winFour</h1>

<img src="https://img.shields.io/badge/platform-PS4-003791?logo=playstation&logoColor=white" alt="Platform: PS4">
<a href="https://github.com/blue0x1/winFour/releases"><img src="https://img.shields.io/github/v/release/blue0x1/winFour?label=release" alt="Release"></a>
<a href="https://github.com/blue0x1/winFour/releases"><img src="https://img.shields.io/github/downloads/blue0x1/winFour/total?label=downloads" alt="Downloads"></a>
<a href="https://github.com/blue0x1/winFour/stargazers"><img src="https://img.shields.io/github/stars/blue0x1/winFour?style=flat&label=stars" alt="Stars"></a>

Real Windows 10 running directly on a jailbroken PS4's hardware: <b>not an emulator, not a VM</b>.<br>
Started from <a href="https://github.com/blue0x1/ps4-multiboot">PS4 Multiboot</a>. It gets the AMD GPU, HDMI sound and 8 CPU cores, and installs by itself.<br>
<b>Experimental:</b> expect bugs, and keep a backup of anything important.

</div>

## How it works

1. **Multiboot starts Linux**, which prepares Windows' disk and boot files and, on a PS4 Pro, patches your AMD driver.
2. **Linux hands the PS4 to a small hypervisor and UEFI**, which start Windows like on a PC.
3. **The hypervisor only fills in what the PS4 lacks** (ACPI, a clock, a disk controller). The CPU, GPU, RAM and USB are the real hardware.

**Not emulation:** the PS4's CPU is x86-64 like a PC's, so Windows runs on it directly at full speed.

## Download

Put these 3 files in `/user/home/` on the PS4 (over FTP):

| File | Name in `/user/home/` | From |
|---|---|---|
| winFour | `windows-ps4-rootfs.tar.xz` (keep this exact name) | [Releases](https://github.com/blue0x1/winFour/releases) |
| Windows 10 22H2 x64 ISO, **English (United States)** | any name ending in `.iso`, e.g. `Win10_22H2_English_x64.iso` | [Microsoft](https://www.microsoft.com/software-download/windows10) |
| AMD driver, Adrenalin 22.6.1 | `radeon-software-adrenalin-2020-22.6.1-win10-win11-64bit-legacyasics-june23-2022-legacy.exe` | [AMD release notes](https://www.amd.com/en/resources/support-articles/release-notes/RN-RAD-WIN-22-6-1-LEGACY.html) (click the download link there) |

- **ISO:** English (United States) only; other languages stop Setup (OOBELOCAL). Add your language in Windows later.
- **AMD file:** exactly 485,776,184 bytes; don't run or unpack it.
- **Also:** Multiboot v1.5.0-beta.10+, 55 GB free, USB keyboard and mouse.

## Install

1. Copy the 3 files to `/user/home/` on the PS4 over FTP.
2. Start Multiboot, choose **Windows** and pick the disk size. Setup runs by itself (small squares on the right are normal).
3. **Each time Windows restarts, the PS4 goes back to its home screen:** send the payload again and choose **Windows**.
4. At the first desktop, wait about 6 minutes, then restart. Now it has 8 cores and the GPU.

User **Player**, no password. To start over, delete `windows-disk.img` and `windows-ps4.img`.

## Status: experimental

Works: AMD GPU, HDMI sound, 8 cores, USB keyboard, mouse, storage and WiFi dongles.

### Supported PS4s

| PS4 | Southbridge | Status |
|---|---|---|
| Pro CUH-70xx / 71xx | Belize | Works, AMD GPU driver included |
| Pro CUH-72xx, Slim CUH-21xx / 22xx | Baikal | Supported since v1.0.1, basic display driver (the AMD driver gives a black screen on CUH-72xx for now: add `windows-amd-off.txt`) |
| Slim CUH-20xx | Belize | Should work, basic display driver (few reports yet) |
| Fat CUH-10xx / 11xx | Aeolia | Not yet: stops on the Windows logo ([#7](https://github.com/blue0x1/winFour/issues/7)) |

Not yet:
- **AMD GPU on fat and Slim PS4s** (basic display driver). Test: `windows-amd-test.txt`; if it freezes, `windows-amd-off.txt`.
- **PS4 WiFi and Bluetooth.** Use a USB WiFi dongle (RT5370 works).

## Building

1. `./build-upl.sh`: the UEFI firmware. The first run downloads EDK2 and applies our PS4 changes (`patches/edk2-ps4.patch`). Needs git, python3, gcc, nasm and iasl (acpica-tools).
2. `./make-distro.sh`: `out/windows-ps4-rootfs.tar.xz` (needs gcc, nasm, 7-Zip, busybox-static, xz).

## Credits

By Chokri Hammedi ([blue0x1](https://github.com/blue0x1)).

## Support the project

If winFour is useful to you, you can support the project with Bitcoin:

BTC: `bc1qurykr6wjwsajpatrsyhmvutz3xy526jumncm4l`

## License

GPL-2.0 (see [LICENSE](LICENSE)). The EDK2 changes in `patches/` stay under EDK2's BSD-2-Clause-Patent license, and the ReactOS/Microsoft headers in `gpu-driver/inc/` under theirs.
