/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* regdump.sys: read-only dump of PS4 Pro GPU MC/HDP/DCE registers (BAR at 0xE4800000) to C:\ps4amd\regs.txt.
   DriverEntry returns an error so the driver unloads at once and can be started again. */
#include <ntddk.h>
#define MMIO 0xE4800000ULL
static char buf[65536]; static int pos;
static void out(const char *s) { while (*s && pos < (int)sizeof buf - 1) buf[pos++] = *s++; }
static void hex(ULONG v, int n) { int i; for (i = n - 1; i >= 0; i--) buf[pos++] = "0123456789abcdef"[(v >> (i * 4)) & 15]; }
static void row(volatile ULONG *m, ULONG a) { int k; hex(a, 4); out(":"); for (k = 0; k < 4; k++) { out(" "); hex(m[a + k], 8); } out("\r\n"); }
NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = MMIO;
    volatile ULONG *m = (volatile ULONG *)MmMapIoSpace(pa, 0x40000, MmNonCached);
    ULONG i, c;
    static const ULONG crtc[6] = {0, 0x300, 0x2600, 0x2900, 0x2c00, 0x2f00};
    static const ULONG rng[][2] = {{0x800, 0x820}, {0xb00, 0xb08}, {0x1500, 0x1530}, {0x1800, 0x1840}, {0x1940, 0x19c0}};
    if (!m) return STATUS_UNSUCCESSFUL;
    for (i = 0; i < 5; i++) {
        ULONG a;
        for (a = rng[i][0]; a < rng[i][1]; a += 4) {
            row(m, a);
        }
    }
    for (c = 0; c < 6; c++) {
        ULONG a;
        out("crtc"); hex(c, 1); out("\r\n");
        for (a = 0x1a00; a < 0x1a20; a += 4) {
            ULONG b = a + crtc[c];
            row(m, b);
        }
        for (a = 0x1c00; a < 0x1c10; a += 4) row(m, a + crtc[c]);
        for (a = 0x1c50; a < 0x1c58; a += 4) row(m, a + crtc[c]);
        for (a = 0x1cc0; a < 0x1d00; a += 4) row(m, a + crtc[c]);
        for (a = 0x1b7c; a < 0x1bb0; a += 4) {
            ULONG b = a + crtc[c];
            row(m, b);
        }
    }
    MmUnmapIoSpace((PVOID)m, 0x40000);
    {   /* pixels of the scanned-out frame: VRAM offset 16 MB via BAR0 (0xE1000000) */
        PHYSICAL_ADDRESS fb; volatile ULONG *p; ULONG y, x, nz = 0;
        fb.QuadPart = 0xE1000000ULL;
        p = (volatile ULONG *)MmMapIoSpace(fb, 1920 * 1080 * 4, MmWriteCombined);
        if (p) {
            for (y = 0; y < 1080; y += 8) for (x = 0; x < 1920; x += 8) if (p[y * 1920 + x] & 0xffffff) nz++;
            out("fb nonzero samples "); hex(nz, 8); out(" of 0007e900\r\n");
            for (y = 0; y < 1080; y += 135) { hex(y, 4); out(":"); for (x = 0; x < 1920; x += 240) { out(" "); hex(p[y * 1920 + x], 8); } out("\r\n"); }
            MmUnmapIoSpace((PVOID)p, 1920 * 1080 * 4);
        }
    }
    {
        UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
        RtlInitUnicodeString(&n, L"\\??\\C:\\ps4amd\\regs.txt");
        InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, 0,
                                    FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
            ZwWriteFile(h, NULL, NULL, NULL, &io, buf, pos, NULL, NULL);
            ZwClose(h);
        }
    }
    return STATUS_UNSUCCESSFUL;
}
