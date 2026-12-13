<div align="center">

<img src="images/winfour-banner.jpg" alt="winFour" width="100%">

<h1>winFour</h1>

<img src="https://img.shields.io/badge/platform-PS4-003791?logo=playstation&logoColor=white" alt="Platform: PS4">
<a href="https://github.com/blue0x1/winFour/releases"><img src="https://img.shields.io/github/v/release/blue0x1/winFour?label=release" alt="Release"></a>
<a href="https://github.com/blue0x1/winFour/releases"><img src="https://img.shields.io/github/downloads/blue0x1/winFour/total?label=downloads" alt="Downloads"></a>

Real Windows 10 running directly on a jailbroken PS4 Pro's hardware: <b>not an emulator, not a VM</b>.<br>
Started from <a href="https://github.com/blue0x1/ps4-multiboot">PS4 Multiboot</a>. It gets the AMD GPU, HDMI sound and 8 CPU cores, and installs by itself.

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
| Windows 10 22H2 x64 ISO | any name ending in `.iso`, e.g. `Win10_22H2_English_x64.iso` | [Microsoft](https://www.microsoft.com/software-download/windows10) |
| AMD driver, Adrenalin 22.6.1 | `radeon-software-adrenalin-2020-22.6.1-win10-win11-64bit-legacyasics-june23-2022-legacy.exe` | [AMD](https://drivers.amd.com/drivers/radeon-software-adrenalin-2020-22.6.1-win10-win11-64bit-legacyasics-june23-2022-legacy.exe) |

The AMD file must be exactly 485,776,184 bytes. Don't run it or unpack it; winFour does that. Any other AMD version won't work.

You also need PS4 Multiboot v1.5.0-beta.10 or later, at least 55 GB free on the PS4, and a USB keyboard and mouse.

## Install

**Every Windows restart goes through the PS4's own system.** When Windows restarts (Setup does it once or twice), the PS4 restarts by itself back to its home screen; when Windows shuts down, the PS4 turns off. Then jailbreak, send the payload again and choose **Windows** in Multiboot. Windows goes on where it stopped.

1. Copy the 3 files above to `/user/home/` on the PS4 over FTP.
2. Start Multiboot, choose **Windows** and pick the disk size.
3. Wait. Setup uses 1 CPU core and shows small squares on the right; that's normal. When Setup restarts, the PS4 restarts back to its home screen: send the payload again as above.
4. At the first desktop, wait about 6 minutes, shut down, and start Windows again (payload, then **Windows**). Now it has 8 cores and the GPU.

User: **Player**, no password.

To start over, delete `windows-disk.img` and `windows-ps4.img` in `/user/home/`.

## Status

Works: AMD GPU, HDMI sound, 8 cores, USB keyboard, mouse and storage, USB WiFi dongles.

**The AMD GPU driver works only on the PS4 Pro for now.** On a fat or Slim PS4, Windows installs and runs, but with Microsoft's basic display driver: no GPU acceleration and no 3D. Those PS4s have a different GPU chip, and we had no fat or Slim to test on. **If you have one and want to help test, please open an issue.**

To try the AMD driver on a fat or Slim PS4 (untested, may freeze Windows):

1. Put an empty file named `windows-amd-test.txt` in `/user/home/`, next to the AMD `.exe`.
2. Install Windows as usual. On an already installed Windows, also add an empty `windows-drivers.txt`, start Windows once, and run `C:\ps4\install.ps1` as administrator.
3. If Windows freezes at start, put an empty `windows-amd-off.txt` in `/user/home/`: the next start turns the AMD driver off.
4. Open an issue with your PS4 model and `C:\ps4\install.log`.

Not yet:
- The AMD GPU driver on fat and Slim PS4s.
- The PS4's own WiFi and Bluetooth. Use a USB WiFi dongle (an RT5370 works).

## Building

1. `./build-upl.sh`: the UEFI firmware. The first run downloads EDK2 and applies our PS4 changes (`patches/edk2-ps4.patch`). Needs git, python3, gcc, nasm and iasl (acpica-tools).
2. `./make-distro.sh`: `out/windows-ps4-rootfs.tar.xz` (needs gcc, nasm, 7-Zip, busybox-static, xz).

## Credits

By Chokri Hammedi ([blue0x1](https://github.com/blue0x1)).

## License

GPL-2.0 (see [LICENSE](LICENSE)). The EDK2 changes in `patches/` stay under EDK2's BSD-2-Clause-Patent license, and the ReactOS/Microsoft headers in `gpu-driver/inc/` under theirs.
