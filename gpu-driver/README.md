# ps4gpu: Windows display driver for the PS4 GPU

The PS4/PS4 Pro GPU (AMD Liverpool/Neo, PCI 1002:9924, GCN 1.1, DCE 8 display)
has no Windows driver. This folder builds one on Linux, with no WDK.

## Toolchain (works)
- mingw-w64 `x86_64-w64-mingw32-gcc`, kernel-mode `.sys` (`-Wl,--subsystem,native`, entry `DriverEntry`, `-lntoskrnl -lhal`).
- WDDM headers in `inc/`: ReactOS `dispmprt.h`, `d3dkmddi.h` (public domain) and Microsoft's MIT `d3dkmdt.h`, `d3dukmdt.h`; `inc/ps4pre.h` fixes them up for mingw. Interface level WDDM 1.2 (0x300E), as display-only drivers use.
- `displib.c`: our own `DxgkInitializeDisplayOnlyDriver`. It does what the copy linked into Windows' own BasicDisplay.sys does (read from its code): `ZwLoadDriver(DXGKrnl)`, `IoGetDeviceObjectPointer(\Device\DxgKrnl)`, internal IOCTL **0x230043** returns dxgkrnl's initialize function, then call it (driver object, registry path, KMDDOD init data). Accepted versions include 0x300E.
- Signing: `osslsigncode` with our own test certificate; Windows needs `bcdedit /set testsigning on`.

## Stages
1. Toolchain + displib shim: done.
2. Display-only driver (KMDOD).
   - 2a, built (`ps4gpu.c`, untested on the PS4): takes the boot framebuffer (`DxgkCbAcquirePostDisplayOwnership`), one source/target (HDMI), the framebuffer's mode, DWM frames copied in `PresentDisplayOnly`, BSOD path (`SystemDisplayWrite`). Driver caps are written by real Windows 10 offsets (WDDMVersion +76, SupportNonVGA +96) since the ReactOS struct is cut down.
   - 2b, next: modes through the DCE8 CRTC registers (MMIO 0xe4800000 dword index: GRPH_ENABLE 0x1a00, GRPH_CONTROL 0x1a01, PRIMARY_SURFACE_ADDRESS 0x1a04/HIGH 0x1a07, PITCH 0x1a06), hardware cursor. Next.
3. Full WDDM with 3D (GCN rings, firmware, memory manager, D3D user-mode driver): plan only, from Linux amdgpu CIK code.

## Build / install
- `./build.sh` → `ps4gpu.sys`, test-signed with `ps4gpu-test.pfx` (made on first build, password `ps4gpu`). Package: `../out/ps4gpu/`.
- On Windows (admin): `powershell -ExecutionPolicy Bypass -File install.ps1`. It trusts the test cert, turns test signing on, makes and signs `ps4gpu.cat` (`New-FileCatalog`), then `pnputil /add-driver ps4gpu.inf /install`. Reboot after the first run.
- If it fails to start (Code 10/43), Windows falls back to the Basic Display driver; remove with `pnputil /delete-driver oemNN.inf /uninstall`.
- Getting the files over needs the network (the hypervisor's e1000 + PS4 WiFi) or a USB stick.
