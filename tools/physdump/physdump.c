/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* physdump.sys: copies 128 KB from a few physical addresses to C:\ps4amd\phys_<addr>.bin
   (looking for the GPU video BIOS: 55 AA ... "761295520"), then unloads itself. */
#include <ntddk.h>

static void dump(ULONGLONG pa, ULONG len, const WCHAR *name)
{
	PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa;
	PVOID va = MmMapIoSpace(p, len, MmNonCached);
	if (!va) return;
	UNICODE_STRING us; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
	RtlInitUnicodeString(&us, name);
	InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
	if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, 0,
				    FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
		PVOID buf = ExAllocatePoolWithTag(NonPagedPool, len, 'pmdP');
		if (buf) {
			RtlCopyMemory(buf, va, len);
			ZwWriteFile(h, NULL, NULL, NULL, &io, buf, len, NULL, NULL);
			ExFreePoolWithTag(buf, 'pmdP');
		}
		ZwClose(h);
	}
	MmUnmapIoSpace(va, len);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
	(void)d; (void)r;
	dump(0x9B000ULL, 0x1000, L"\\??\\C:\\ps4amd\\phys_9b000.bin");	/* Sony VBIOS patch blob at 0x9B744 */
	dump(0xC0000ULL, 0x10000, L"\\??\\C:\\ps4amd\\phys_c0000.bin");
	return STATUS_UNSUCCESSFUL;	/* done: unload */
}
