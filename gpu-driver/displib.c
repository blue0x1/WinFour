/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * displib.c: our own DxgkInitializeDisplayOnlyDriver (the WDK's displib.lib is
 * not available here). Same steps as the one linked into Windows' own
 * BasicDisplay.sys (read from its code): load the DXGKrnl service, open
 * \Device\DxgKrnl, ask it with internal IOCTL 0x230043 for its initialize
 * function, call that with the driver object, registry path and init data.
 */
#include "ps4gpu.h"

typedef NTSTATUS (*DXGK_INIT_FN)(PDRIVER_OBJECT, PUNICODE_STRING, PVOID);

NTSTATUS DxgkInitializeDisplayOnlyDriver(PDRIVER_OBJECT drv, PUNICODE_STRING reg, PKMDDOD_INITIALIZATION_DATA init)
{
	UNICODE_STRING svc, devname;
	PFILE_OBJECT fo = NULL;
	PDEVICE_OBJECT dev = NULL;
	DXGK_INIT_FN fn = NULL;
	IO_STATUS_BLOCK iosb;
	KEVENT ev;
	NTSTATUS st;

	if (!drv || !reg || !init)
		return STATUS_INVALID_PARAMETER;
	RtlInitUnicodeString(&svc, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\DXGKrnl");
	st = ZwLoadDriver(&svc);
	if (!NT_SUCCESS(st) && st != (NTSTATUS)0xC000010E)     /* STATUS_IMAGE_ALREADY_LOADED */
		return st;
	RtlInitUnicodeString(&devname, L"\\Device\\DxgKrnl");
	st = IoGetDeviceObjectPointer(&devname, FILE_ALL_ACCESS, &fo, &dev);
	if (!NT_SUCCESS(st))
		return st;
	KeInitializeEvent(&ev, NotificationEvent, FALSE);
	PIRP irp = IoBuildDeviceIoControlRequest(0x230043, dev, NULL, 0, &fn, sizeof fn, TRUE, &ev, &iosb);
	if (!irp) {
		ObDereferenceObject(fo);
		return STATUS_INSUFFICIENT_RESOURCES;
	}
	st = IoCallDriver(dev, irp);
	if (st == STATUS_PENDING) {
		KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
		st = iosb.Status;
	}
	ObDereferenceObject(fo);
	if (!NT_SUCCESS(st) || !fn)
		return NT_SUCCESS(st) ? STATUS_UNSUCCESSFUL : st;
	return fn(drv, reg, init);
}
