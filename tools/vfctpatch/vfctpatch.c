/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* vfctpatch.sys: patch the live VFCT ACPI table (VBIOS for amdkmdag) without a reboot.
 * Sets VBIOSImageOffset (+52), puts C:\ps4amd\pp.bin into the ROM's PowerPlayInfo slot,
 * fixes the ROM and table checksums, writes the result to C:\ps4amd\vfct_after.bin.
 * Load with sc start; it returns an error so it unloads at once. */
#include <ntddk.h>

#define VFCT_PA   0x7EFCF000ULL
#define PP_OFF    0xB326u
#define PP_MAX    (0xB5B2u - 0xB326u)

static NTSTATUS file_io(const WCHAR *name, int write, void *buf, ULONG len, ULONG *got)
{
	UNICODE_STRING us; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
	RtlInitUnicodeString(&us, name);
	InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
	st = ZwCreateFile(&h, write ? GENERIC_WRITE : GENERIC_READ, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, 0,
			  write ? FILE_OVERWRITE_IF : FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
	if (!NT_SUCCESS(st)) return st;
	st = write ? ZwWriteFile(h, NULL, NULL, NULL, &io, buf, len, NULL, NULL)
		   : ZwReadFile(h, NULL, NULL, NULL, &io, buf, len, NULL, NULL);
	if (got) *got = (ULONG)io.Information;
	ZwClose(h);
	return st;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
	PHYSICAL_ADDRESS p; p.QuadPart = VFCT_PA;
	UCHAR *t = MmMapIoSpace(p, 0x10000, MmCached);
	UCHAR *pp = ExAllocatePoolWithTag(NonPagedPool, PP_MAX, 'ppfV');
	ULONG ppn = 0, len, size, i;
	UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(r);
	if (!t || !pp) goto out;
	if (t[0] != 'V' || t[1] != 'F' || t[2] != 'C' || t[3] != 'T') goto out;
	len = *(ULONG *)(t + 4);
	UCHAR *img = t + 76 + 28;
	size = *(ULONG *)(t + 76 + 24);
	if (len > 0x10000 || size > len - 104 || img[0] != 0x55 || img[1] != 0xAA) goto out;
	*(ULONG *)(t + 52) = 76;
	*(ULONG *)(t + 68) = 76;
	RtlZeroMemory(pp, PP_MAX);
	if (NT_SUCCESS(file_io(L"\\??\\C:\\ps4amd\\pp.bin", 0, pp, PP_MAX, &ppn)) && ppn)
		RtlCopyMemory(img + PP_OFF, pp, PP_MAX);
	UCHAR s = 0;
	for (i = 0; i < size - 1; i++) s += img[i];
	img[size - 1] = (UCHAR)-s;
	t[9] = 0; s = 0;
	for (i = 0; i < len; i++) s += t[i];
	t[9] = (UCHAR)-s;
	file_io(L"\\??\\C:\\ps4amd\\vfct_after.bin", 1, t, len, NULL);
out:
	if (pp) ExFreePoolWithTag(pp, 'ppfV');
	if (t) MmUnmapIoSpace(t, 0x10000);
	return STATUS_UNSUCCESSFUL;
}
