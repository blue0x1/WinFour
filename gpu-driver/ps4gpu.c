/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* ps4gpu: display-only (KMDOD) WDDM 1.2 driver for the PS4 GPU (1002:9924).
 * Stage 2a: like BasicDisplay, it takes over the boot (UEFI GOP) framebuffer
 * that the PS4's DCE8 is already scanning out, with one source, one target
 * (HDMI) and the framebuffer's mode, and copies DWM's frames into it.
 * Stage 2b (DCE8 mode setting + hardware cursor) builds on this. */
#include "ps4gpu.h"

#define TAG 0x75347350u /* 'Ps4u' */

typedef struct {
	PDEVICE_OBJECT pdo;
	DXGKRNL_INTERFACE dx;
	DXGK_DISPLAY_INFORMATION fb;	/* boot framebuffer */
	PUCHAR fbva;			/* mapped framebuffer */
	ULONG fbsize;
	BOOLEAN visible;
	BOOLEAN started;
} PS4GPU;

/* ReactOS' DXGK_DRIVERCAPS is a cut-down struct; the real (Windows 10) one
 * (0x248 bytes, read from BasicDisplay.sys) puts these fields at these
 * offsets, so fill the caller's buffer by offset. */
#define CAPS_HIGHEST_ADDR	0
#define CAPS_WDDM_VERSION	0x150
#define CAPS_SUPPORT_NONVGA	0x218
#define CAPS_SMOOTH_ROTATION	0x219


/* debug trace: each DDI call (id | extra << 8, status) into the service key's
   "Trace" value, readable with reg query over the network */
static WCHAR tr_path[256];
static ULONG tr_buf[256], tr_n, tr_present;
static void trace(ULONG id, ULONG extra, NTSTATUS st)
{
	if (tr_n + 2 > 256) return;
	tr_buf[tr_n++] = id | extra << 8;
	tr_buf[tr_n++] = (ULONG)st;
	if (KeGetCurrentIrql() == PASSIVE_LEVEL && tr_path[0])
		RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, tr_path, L"Trace", REG_BINARY, tr_buf, tr_n * 4);
}
static void trace_fb(const DXGK_DISPLAY_INFORMATION *f)
{
	if (KeGetCurrentIrql() == PASSIVE_LEVEL && tr_path[0])
		RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, tr_path, L"Fb", REG_BINARY, (PVOID)f, sizeof *f);
}

/* -------- helpers -------- */

static ULONG fb_bpp(D3DDDIFORMAT f)
{
	switch (f) {
	case D3DDDIFMT_R5G6B5: return 2;
	case D3DDDIFMT_R8G8B8: return 3;
	default: return 4;
	}
}

static void signal_info(PS4GPU *g, D3DKMDT_VIDEO_SIGNAL_INFO *s)
{
	s->VideoStandard = D3DKMDT_VSS_OTHER;
	s->TotalSize.cx = s->ActiveSize.cx = g->fb.Width;
	s->TotalSize.cy = s->ActiveSize.cy = g->fb.Height;
	s->VSyncFreq.Numerator = 60000; s->VSyncFreq.Denominator = 1000;
	s->HSyncFreq.Numerator = 60 * g->fb.Height; s->HSyncFreq.Denominator = 1;
	s->PixelRate = (SIZE_T)g->fb.Width * g->fb.Height * 60;
	s->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

static void copy_rect(PS4GPU *g, const UCHAR *src, LONG pitch, const RECT *r)
{
	LONG l = r->left < 0 ? 0 : r->left, t = r->top < 0 ? 0 : r->top;
	LONG rr = r->right > (LONG)g->fb.Width ? (LONG)g->fb.Width : r->right;
	LONG b = r->bottom > (LONG)g->fb.Height ? (LONG)g->fb.Height : r->bottom;
	if (!g->fbva || rr <= l || b <= t) return;
	SIZE_T n = (SIZE_T)(rr - l) * 4;
	for (LONG y = t; y < b; y++)
		RtlCopyMemory(g->fbva + (SIZE_T)y * g->fb.Pitch + (SIZE_T)l * 4,
			      src + (SSIZE_T)y * pitch + (SSIZE_T)l * 4, n);
}

/* -------- device -------- */

static NTSTATUS APIENTRY AddDevice_(const PDEVICE_OBJECT pdo, PVOID *ctx)
{
	PS4GPU *g = ExAllocatePoolWithTag(NonPagedPool, sizeof *g, TAG);
	if (!g) return STATUS_NO_MEMORY;
	RtlZeroMemory(g, sizeof *g);
	g->pdo = pdo;
	*ctx = g;
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY StartDevice_(const PVOID ctx, PDXGK_START_INFO si, PDXGKRNL_INTERFACE dx,
				     PULONG sources, PULONG children)
{
	PS4GPU *g = ctx;
	(void)si;
	g->dx = *dx;
	NTSTATUS st = g->dx.DxgkCbAcquirePostDisplayOwnership(g->dx.DeviceHandle, &g->fb);
	trace(100, 0, st);
	trace_fb(&g->fb);
	if (!NT_SUCCESS(st) || !g->fb.Width || !g->fb.Height) return STATUS_UNSUCCESSFUL;
	if (fb_bpp(g->fb.ColorFormat) != 4) return STATUS_UNSUCCESSFUL;
	g->fbsize = g->fb.Pitch * g->fb.Height;
	st = g->dx.DxgkCbMapMemory(g->dx.DeviceHandle, g->fb.PhysicAddress, g->fbsize,
				   FALSE, FALSE, MmWriteCombined, (PVOID *)&g->fbva);
	if (!NT_SUCCESS(st)) { g->fbva = NULL; return st; }
	g->visible = TRUE;
	g->started = TRUE;
	*sources = 1;
	*children = 1;
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY StopDevice_(const PVOID ctx)
{
	PS4GPU *g = ctx;
	if (g->fbva) g->dx.DxgkCbUnmapMemory(g->dx.DeviceHandle, g->fbva);
	g->fbva = NULL;
	g->started = FALSE;
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY RemoveDevice_(const PVOID ctx)
{
	ExFreePoolWithTag(ctx, TAG);
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY DispatchIoRequest_(const PVOID ctx, ULONG src, PVIDEO_REQUEST_PACKET vrp)
{
	(void)ctx; (void)src; (void)vrp;
	return STATUS_NOT_SUPPORTED;
}

static BOOLEAN APIENTRY InterruptRoutine(const PVOID ctx, ULONG msg)
{
	(void)ctx; (void)msg;
	return FALSE;
}

static VOID APIENTRY DpcRoutine(const PVOID ctx) { (void)ctx; }

static NTSTATUS APIENTRY QueryChildRelations_(const PVOID ctx, PDXGK_CHILD_DESCRIPTOR rel, ULONG size)
{
	(void)ctx;
	if (size < 2 * sizeof *rel) return STATUS_BUFFER_TOO_SMALL;	/* +1 zero entry */
	RtlZeroMemory(rel, sizeof *rel);
	rel->ChildDeviceType = TypeVideoOutput;
	rel->ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected;
	rel->ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_HDMI;
	rel->ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
	rel->ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
	rel->AcpiUid = 0;
	rel->ChildUid = 0;
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY QueryChildStatus_(const PVOID ctx, PDXGK_CHILD_STATUS cs, BOOLEAN nonDestructive)
{
	(void)ctx; (void)nonDestructive;
	switch (cs->Type) {
	case StatusConnection: cs->HotPlug.Connected = TRUE; return STATUS_SUCCESS;
	case StatusRotation: cs->Rotation.Angle = 0; return STATUS_SUCCESS;
	default: return STATUS_INVALID_PARAMETER;
	}
}

static NTSTATUS APIENTRY QueryDeviceDescriptor_(const PVOID ctx, ULONG uid, PDXGK_DEVICE_DESCRIPTOR dd)
{
	(void)ctx; (void)uid; (void)dd;
	return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;	/* no EDID yet: Windows uses our mode */
}

static NTSTATUS APIENTRY SetPowerState_(const PVOID ctx, ULONG uid, DEVICE_POWER_STATE ps, POWER_ACTION pa)
{
	(void)ctx; (void)uid; (void)ps; (void)pa;
	return STATUS_SUCCESS;
}

static VOID APIENTRY ResetDevice(const PVOID ctx) { (void)ctx; }

static VOID APIENTRY Unload(VOID) {}

static NTSTATUS APIENTRY QueryInterface_(const PVOID ctx, PQUERY_INTERFACE qi)
{
	(void)ctx; (void)qi;
	return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY QueryAdapterInfo_(const HANDLE h, const DXGKARG_QUERYADAPTERINFO *a)
{
	(void)h;
	switch ((int)a->Type) {
	case DXGKQAITYPE_DRIVERCAPS: {
		UCHAR *c = a->pOutputData;
		if (a->OutputDataSize < CAPS_SMOOTH_ROTATION + 1) return STATUS_BUFFER_TOO_SMALL;
		RtlZeroMemory(c, a->OutputDataSize);
		*(LONGLONG *)(c + CAPS_HIGHEST_ADDR) = -1;
		*(ULONG *)(c + CAPS_WDDM_VERSION) = DXGKDDI_WDDMv1_2;
		c[CAPS_SUPPORT_NONVGA] = TRUE;
		c[CAPS_SMOOTH_ROTATION] = FALSE;
		return STATUS_SUCCESS;
	}
	case 16: /* DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION (WDDM 2.0 id) */
		if (a->OutputDataSize < sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION)) return STATUS_BUFFER_TOO_SMALL;
		RtlZeroMemory(a->pOutputData, a->OutputDataSize);
		return STATUS_SUCCESS;
	default:
		return STATUS_NOT_SUPPORTED;
	}
}

static NTSTATUS APIENTRY SetPointerPosition_(const HANDLE h, const DXGKARG_SETPOINTERPOSITION *a)
{
	(void)h; (void)a;
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY SetPointerShape_(const HANDLE h, const DXGKARG_SETPOINTERSHAPE *a)
{
	(void)h; (void)a;
	return STATUS_NOT_SUPPORTED;	/* no pointer caps: Windows draws the cursor */
}

/* -------- VidPN: one source (0) -> one target (0), one mode -------- */

static NTSTATUS APIENTRY IsSupportedVidPn_(const HANDLE h, DXGKARG_ISSUPPORTEDVIDPN *a)
{
	PS4GPU *g = h;
	const DXGK_VIDPN_INTERFACE *vi;
	D3DKMDT_HVIDPNTOPOLOGY top;
	const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
	SIZE_T n = 0;
	a->IsVidPnSupported = FALSE;
	if (!a->hDesiredVidPn) { a->IsVidPnSupported = TRUE; return STATUS_SUCCESS; }
	NTSTATUS st = g->dx.DxgkCbQueryVidPnInterface(a->hDesiredVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
	if (!NT_SUCCESS(st)) return st;
	st = vi->pfnGetTopology(a->hDesiredVidPn, &top, &ti);
	if (!NT_SUCCESS(st)) return st;
	st = ti->pfnGetNumPaths(top, &n);
	if (!NT_SUCCESS(st)) return st;
	if (n == 0) { a->IsVidPnSupported = TRUE; return STATUS_SUCCESS; }
	if (n > 1) return STATUS_SUCCESS;
	const D3DKMDT_VIDPN_PRESENT_PATH *p;
	st = ti->pfnAcquireFirstPathInfo(top, &p);
	if (!NT_SUCCESS(st)) return st;
	a->IsVidPnSupported = p->VidPnSourceId == 0 && p->VidPnTargetId == 0;
	ti->pfnReleasePathInfo(top, p);
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY RecommendFunctionalVidPn_(const HANDLE h, const DXGKARG_RECOMMENDFUNCTIONALVIDPN *const a)
{
	(void)h; (void)a;
	return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

static NTSTATUS add_source_modes(PS4GPU *g, D3DKMDT_HVIDPN vp, const DXGK_VIDPN_INTERFACE *vi, D3DDDI_VIDEO_PRESENT_SOURCE_ID id)
{
	D3DKMDT_HVIDPNSOURCEMODESET set;
	const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
	const D3DKMDT_VIDPN_SOURCE_MODE *pinned = NULL;
	NTSTATUS st = vi->pfnAcquireSourceModeSet(vp, id, &set, &si);
	if (!NT_SUCCESS(st)) return st;
	si->pfnAcquirePinnedModeInfo(set, &pinned);
	if (pinned) { si->pfnReleaseModeInfo(set, pinned); vi->pfnReleaseSourceModeSet(vp, set); return STATUS_SUCCESS; }
	vi->pfnReleaseSourceModeSet(vp, set);

	st = vi->pfnCreateNewSourceModeSet(vp, id, &set, &si);
	if (!NT_SUCCESS(st)) return st;
	D3DKMDT_VIDPN_SOURCE_MODE *m;
	st = si->pfnCreateNewModeInfo(set, &m);
	if (NT_SUCCESS(st)) {
		m->Type = D3DKMDT_RMT_GRAPHICS;
		m->Format.Graphics.PrimSurfSize.cx = m->Format.Graphics.VisibleRegionSize.cx = g->fb.Width;
		m->Format.Graphics.PrimSurfSize.cy = m->Format.Graphics.VisibleRegionSize.cy = g->fb.Height;
		m->Format.Graphics.Stride = g->fb.Pitch;
		m->Format.Graphics.PixelFormat = g->fb.ColorFormat;
		m->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
		m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
		st = si->pfnAddMode(set, m);
		if (!NT_SUCCESS(st)) si->pfnReleaseModeInfo(set, m);
	}
	if (NT_SUCCESS(st)) st = vi->pfnAssignSourceModeSet(vp, id, set);
	if (!NT_SUCCESS(st)) vi->pfnReleaseSourceModeSet(vp, set);
	return st;
}

static NTSTATUS add_target_modes(PS4GPU *g, D3DKMDT_HVIDPN vp, const DXGK_VIDPN_INTERFACE *vi, D3DDDI_VIDEO_PRESENT_TARGET_ID id)
{
	D3DKMDT_HVIDPNTARGETMODESET set;
	const DXGK_VIDPNTARGETMODESET_INTERFACE *si;
	const D3DKMDT_VIDPN_TARGET_MODE *pinned = NULL;
	NTSTATUS st = vi->pfnAcquireTargetModeSet(vp, id, &set, &si);
	if (!NT_SUCCESS(st)) return st;
	si->pfnAcquirePinnedModeInfo(set, &pinned);
	if (pinned) { si->pfnReleaseModeInfo(set, pinned); vi->pfnReleaseTargetModeSet(vp, set); return STATUS_SUCCESS; }
	vi->pfnReleaseTargetModeSet(vp, set);

	st = vi->pfnCreateNewTargetModeSet(vp, id, &set, &si);
	if (!NT_SUCCESS(st)) return st;
	D3DKMDT_VIDPN_TARGET_MODE *m;
	st = si->pfnCreateNewModeInfo(set, &m);
	if (NT_SUCCESS(st)) {
		signal_info(g, &m->VideoSignalInfo);
		m->Preference = D3DKMDT_MP_PREFERRED;
		st = si->pfnAddMode(set, m);
		if (!NT_SUCCESS(st)) si->pfnReleaseModeInfo(set, m);
	}
	if (NT_SUCCESS(st)) st = vi->pfnAssignTargetModeSet(vp, id, set);
	if (!NT_SUCCESS(st)) vi->pfnReleaseTargetModeSet(vp, set);
	return st;
}

static NTSTATUS APIENTRY EnumVidPnCofuncModality_(const HANDLE h, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *const a)
{
	PS4GPU *g = h;
	const DXGK_VIDPN_INTERFACE *vi;
	D3DKMDT_HVIDPNTOPOLOGY top;
	const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
	const D3DKMDT_VIDPN_PRESENT_PATH *p, *next;
	D3DKMDT_HVIDPN vp = a->hConstrainingVidPn;
	NTSTATUS st = g->dx.DxgkCbQueryVidPnInterface(vp, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
	if (!NT_SUCCESS(st)) return st;
	st = vi->pfnGetTopology(vp, &top, &ti);
	if (!NT_SUCCESS(st)) return st;
	st = ti->pfnAcquireFirstPathInfo(top, &p);
	if (st == STATUS_GRAPHICS_DATASET_IS_EMPTY) return STATUS_SUCCESS;
	if (!NT_SUCCESS(st)) return st;
	while (p) {
		if (!(a->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && a->EnumPivot.VidPnSourceId == p->VidPnSourceId)) {
			st = add_source_modes(g, vp, vi, p->VidPnSourceId);
			if (!NT_SUCCESS(st)) break;
		}
		if (!(a->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && a->EnumPivot.VidPnTargetId == p->VidPnTargetId)) {
			st = add_target_modes(g, vp, vi, p->VidPnTargetId);
			if (!NT_SUCCESS(st)) break;
		}
		/* identity scaling/rotation only */
		D3DKMDT_VIDPN_PRESENT_PATH up = *p;
		BOOLEAN ch = FALSE;
		if (a->EnumPivotType != D3DKMDT_EPT_SCALING && p->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
			RtlZeroMemory(&up.ContentTransformation.ScalingSupport, sizeof up.ContentTransformation.ScalingSupport);
			up.ContentTransformation.ScalingSupport.Identity = 1;
			ch = TRUE;
		}
		if (a->EnumPivotType != D3DKMDT_EPT_ROTATION && p->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
			RtlZeroMemory(&up.ContentTransformation.RotationSupport, sizeof up.ContentTransformation.RotationSupport);
			up.ContentTransformation.RotationSupport.Identity = 1;
			ch = TRUE;
		}
		if (ch) {
			st = ti->pfnUpdatePathSupportInfo(top, &up);
			if (!NT_SUCCESS(st)) break;
		}
		st = ti->pfnAcquireNextPathInfo(top, p, &next);
		ti->pfnReleasePathInfo(top, p);
		p = NULL;
		if (st == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) { st = STATUS_SUCCESS; break; }
		if (!NT_SUCCESS(st)) break;
		p = next;
	}
	if (p) ti->pfnReleasePathInfo(top, p);
	return st;
}

static NTSTATUS APIENTRY SetVidPnSourceVisibility_(const HANDLE h, const DXGKARG_SETVIDPNSOURCEVISIBILITY *a)
{
	PS4GPU *g = h;
	if (a->VidPnSourceId != 0) return STATUS_SUCCESS;
	g->visible = a->Visible;
	if (!a->Visible && g->fbva) RtlZeroMemory(g->fbva, g->fbsize);
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY CommitVidPn_(const HANDLE h, const DXGKARG_COMMITVIDPN *const a)
{
	PS4GPU *g = h;
	const DXGK_VIDPN_INTERFACE *vi;
	D3DKMDT_HVIDPNSOURCEMODESET set;
	const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
	const D3DKMDT_VIDPN_SOURCE_MODE *m = NULL;
	if (a->AffectedVidPnSourceId == D3DDDI_ID_UNINITIALIZED) return STATUS_SUCCESS;
	NTSTATUS st = g->dx.DxgkCbQueryVidPnInterface(a->hFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
	if (!NT_SUCCESS(st)) return st;
	st = vi->pfnAcquireSourceModeSet(a->hFunctionalVidPn, a->AffectedVidPnSourceId, &set, &si);
	if (!NT_SUCCESS(st)) return st;
	si->pfnAcquirePinnedModeInfo(set, &m);
	if (m) {
		if (m->Type != D3DKMDT_RMT_GRAPHICS ||
		    m->Format.Graphics.PrimSurfSize.cx != g->fb.Width ||
		    m->Format.Graphics.PrimSurfSize.cy != g->fb.Height)
			st = STATUS_GRAPHICS_INVALID_VIDPN_SOURCEMODESET;
		si->pfnReleaseModeInfo(set, m);
	}
	vi->pfnReleaseSourceModeSet(a->hFunctionalVidPn, set);
	return st;
}

static NTSTATUS APIENTRY UpdateActiveVidPnPresentPath_(const HANDLE h, const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *const a)
{
	(void)h; (void)a;
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY RecommendMonitorModes_(const HANDLE h, const DXGKARG_RECOMMENDMONITORMODES *const a)
{
	PS4GPU *g = h;
	const DXGK_MONITORSOURCEMODESET_INTERFACE *mi = a->pMonitorSourceModeSetInterface;
	D3DKMDT_MONITOR_SOURCE_MODE *m;
	NTSTATUS st = mi->pfnCreateNewModeInfo(a->hMonitorSourceModeSet, &m);
	if (!NT_SUCCESS(st)) return st;
	signal_info(g, &m->VideoSignalInfo);
	m->ColorBasis = D3DKMDT_CB_SRGB;
	m->ColorCoeffDynamicRanges.FirstChannel = 8;
	m->ColorCoeffDynamicRanges.SecondChannel = 8;
	m->ColorCoeffDynamicRanges.ThirdChannel = 8;
	m->ColorCoeffDynamicRanges.FourthChannel = 0;
	m->Origin = D3DKMDT_MCO_DRIVER;
	m->Preference = D3DKMDT_MP_PREFERRED;
	st = mi->pfnAddMode(a->hMonitorSourceModeSet, m);
	if (!NT_SUCCESS(st)) {
		mi->pfnReleaseModeInfo(a->hMonitorSourceModeSet, m);
		if (st == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) st = STATUS_SUCCESS;
	}
	return st;
}

static NTSTATUS APIENTRY QueryVidPnHWCapability_(const HANDLE h, DXGKARG_QUERYVIDPNHWCAPABILITY *a)
{
	(void)h;
	RtlZeroMemory(&a->VidPnHWCaps, sizeof a->VidPnHWCaps);
	return STATUS_SUCCESS;
}

/* -------- present -------- */

static NTSTATUS APIENTRY PresentDisplayOnly_(const HANDLE h, const DXGKARG_PRESENT_DISPLAYONLY *a)
{
	PS4GPU *g = h;
	if (a->VidPnSourceId != 0 || !g->visible || a->BytesPerPixel != 4) return STATUS_SUCCESS;
	/* pSource is the whole new frame: copy each changed area from it */
	for (ULONG i = 0; i < a->NumMoves; i++)
		copy_rect(g, a->pSource, a->Pitch, &a->pMoves[i].DestRect);
	for (ULONG i = 0; i < a->NumDirtyRects; i++)
		copy_rect(g, a->pSource, a->Pitch, &a->pDirtyRect[i]);
	return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY StopDeviceAndReleasePostDisplayOwnership_(const PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tid,
								  PDXGK_DISPLAY_INFORMATION di)
{
	PS4GPU *g = ctx;
	(void)tid;
	*di = g->fb;
	return StopDevice_(ctx);
}

/* bugcheck / boot screen path: runs at high IRQL, no allocations */
static NTSTATUS APIENTRY SystemDisplayEnable_(const PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tid, PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS fl,
					     UINT *w, UINT *hgt, D3DDDIFORMAT *fmt)
{
	PS4GPU *g = ctx;
	(void)tid; (void)fl;
	*w = g->fb.Width;
	*hgt = g->fb.Height;
	*fmt = g->fb.ColorFormat;
	return STATUS_SUCCESS;
}

static VOID APIENTRY SystemDisplayWrite(const PVOID ctx, PVOID src, UINT sw, UINT sh, UINT stride, UINT ux, UINT uy)
{
	PS4GPU *g = ctx;
	INT x = (INT)ux, y = (INT)uy;
	RECT r = { x, y, x + (LONG)sw, y + (LONG)sh };
	if (!g->fbva) return;
	/* copy_rect indexes the source by screen position: shift the base */
	copy_rect(g, (const UCHAR *)src - (SSIZE_T)y * stride - (SSIZE_T)x * 4, stride, &r);
}

/* -------- traced DDI wrappers -------- */

static NTSTATUS APIENTRY AddDevice(const PDEVICE_OBJECT pdo, PVOID *ctx)
{
	NTSTATUS st = AddDevice_(pdo, ctx);
	trace(1, 0, st);
	return st;
}

static NTSTATUS APIENTRY StartDevice(const PVOID ctx, PDXGK_START_INFO si, PDXGKRNL_INTERFACE dx,
				     PULONG sources, PULONG children)
{
	NTSTATUS st = StartDevice_(ctx, si, dx, sources, children);
	trace(2, 0, st);
	return st;
}

static NTSTATUS APIENTRY StopDevice(const PVOID ctx)
{
	NTSTATUS st = StopDevice_(ctx);
	trace(3, 0, st);
	return st;
}

static NTSTATUS APIENTRY RemoveDevice(const PVOID ctx)
{
	NTSTATUS st = RemoveDevice_(ctx);
	trace(4, 0, st);
	return st;
}

static NTSTATUS APIENTRY QueryChildRelations(const PVOID ctx, PDXGK_CHILD_DESCRIPTOR rel, ULONG size)
{
	NTSTATUS st = QueryChildRelations_(ctx, rel, size);
	trace(5, 0, st);
	return st;
}

static NTSTATUS APIENTRY QueryChildStatus(const PVOID ctx, PDXGK_CHILD_STATUS cs, BOOLEAN nonDestructive)
{
	NTSTATUS st = QueryChildStatus_(ctx, cs, nonDestructive);
	trace(6, (ULONG)cs->Type, st);
	return st;
}

static NTSTATUS APIENTRY QueryDeviceDescriptor(const PVOID ctx, ULONG uid, PDXGK_DEVICE_DESCRIPTOR dd)
{
	NTSTATUS st = QueryDeviceDescriptor_(ctx, uid, dd);
	trace(7, 0, st);
	return st;
}

static NTSTATUS APIENTRY SetPowerState(const PVOID ctx, ULONG uid, DEVICE_POWER_STATE ps, POWER_ACTION pa)
{
	NTSTATUS st = SetPowerState_(ctx, uid, ps, pa);
	trace(8, 0, st);
	return st;
}

static NTSTATUS APIENTRY QueryInterface(const PVOID ctx, PQUERY_INTERFACE qi)
{
	NTSTATUS st = QueryInterface_(ctx, qi);
	trace(9, 0, st);
	return st;
}

static NTSTATUS APIENTRY QueryAdapterInfo(const HANDLE h, const DXGKARG_QUERYADAPTERINFO *a)
{
	NTSTATUS st = QueryAdapterInfo_(h, a);
	trace(10, (ULONG)a->Type | (a->OutputDataSize << 8), st);
	return st;
}

static NTSTATUS APIENTRY IsSupportedVidPn(const HANDLE h, DXGKARG_ISSUPPORTEDVIDPN *a)
{
	NTSTATUS st = IsSupportedVidPn_(h, a);
	trace(11, 0, st);
	return st;
}

static NTSTATUS APIENTRY RecommendFunctionalVidPn(const HANDLE h, const DXGKARG_RECOMMENDFUNCTIONALVIDPN *const a)
{
	NTSTATUS st = RecommendFunctionalVidPn_(h, a);
	trace(12, 0, st);
	return st;
}

static NTSTATUS APIENTRY EnumVidPnCofuncModality(const HANDLE h, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *const a)
{
	NTSTATUS st = EnumVidPnCofuncModality_(h, a);
	trace(13, (ULONG)a->EnumPivotType, st);
	return st;
}

static NTSTATUS APIENTRY SetVidPnSourceVisibility(const HANDLE h, const DXGKARG_SETVIDPNSOURCEVISIBILITY *a)
{
	NTSTATUS st = SetVidPnSourceVisibility_(h, a);
	trace(14, 0, st);
	return st;
}

static NTSTATUS APIENTRY CommitVidPn(const HANDLE h, const DXGKARG_COMMITVIDPN *const a)
{
	NTSTATUS st = CommitVidPn_(h, a);
	trace(15, 0, st);
	return st;
}

static NTSTATUS APIENTRY UpdateActiveVidPnPresentPath(const HANDLE h, const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *const a)
{
	NTSTATUS st = UpdateActiveVidPnPresentPath_(h, a);
	trace(16, 0, st);
	return st;
}

static NTSTATUS APIENTRY RecommendMonitorModes(const HANDLE h, const DXGKARG_RECOMMENDMONITORMODES *const a)
{
	NTSTATUS st = RecommendMonitorModes_(h, a);
	trace(17, 0, st);
	return st;
}

static NTSTATUS APIENTRY QueryVidPnHWCapability(const HANDLE h, DXGKARG_QUERYVIDPNHWCAPABILITY *a)
{
	NTSTATUS st = QueryVidPnHWCapability_(h, a);
	trace(18, 0, st);
	return st;
}

static NTSTATUS APIENTRY PresentDisplayOnly(const HANDLE h, const DXGKARG_PRESENT_DISPLAYONLY *a)
{
	NTSTATUS st = PresentDisplayOnly_(h, a);
	if (!NT_SUCCESS(st) || !tr_present++) trace(19, 0, st);
	return st;
}

static NTSTATUS APIENTRY StopDeviceAndReleasePostDisplayOwnership(const PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tid,
								  PDXGK_DISPLAY_INFORMATION di)
{
	NTSTATUS st = StopDeviceAndReleasePostDisplayOwnership_(ctx, tid, di);
	trace(20, 0, st);
	return st;
}

static NTSTATUS APIENTRY SystemDisplayEnable(const PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tid, PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS fl,
					     UINT *w, UINT *hgt, D3DDDIFORMAT *fmt)
{
	NTSTATUS st = SystemDisplayEnable_(ctx, tid, fl, w, hgt, fmt);
	trace(21, 0, st);
	return st;
}

static NTSTATUS APIENTRY DispatchIoRequest(const PVOID ctx, ULONG src, PVIDEO_REQUEST_PACKET vrp)
{
	NTSTATUS st = DispatchIoRequest_(ctx, src, vrp);
	trace(22, 0, st);
	return st;
}

static NTSTATUS APIENTRY SetPointerShape(const HANDLE h, const DXGKARG_SETPOINTERSHAPE *a)
{
	NTSTATUS st = SetPointerShape_(h, a);
	trace(23, 0, st);
	return st;
}

static NTSTATUS APIENTRY SetPointerPosition(const HANDLE h, const DXGKARG_SETPOINTERPOSITION *a)
{
	NTSTATUS st = SetPointerPosition_(h, a);
	trace(24, 0, st);
	return st;
}

/* -------- entry -------- */

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
	KMDDOD_INITIALIZATION_DATA d;
	RtlZeroMemory(&d, sizeof d);
	if (reg->Length < sizeof tr_path) { RtlCopyMemory(tr_path, reg->Buffer, reg->Length); tr_path[reg->Length / 2] = 0; }
	d.Version = DXGKDDI_INTERFACE_VERSION;
	d.DxgkDdiAddDevice = AddDevice;
	d.DxgkDdiStartDevice = StartDevice;
	d.DxgkDdiStopDevice = StopDevice;
	d.DxgkDdiRemoveDevice = RemoveDevice;
	d.DxgkDdiDispatchIoRequest = DispatchIoRequest;
	d.DxgkDdiInterruptRoutine = InterruptRoutine;
	d.DxgkDdiDpcRoutine = DpcRoutine;
	d.DxgkDdiQueryChildRelations = QueryChildRelations;
	d.DxgkDdiQueryChildStatus = QueryChildStatus;
	d.DxgkDdiQueryDeviceDescriptor = QueryDeviceDescriptor;
	d.DxgkDdiSetPowerState = SetPowerState;
	d.DxgkDdiResetDevice = ResetDevice;
	d.DxgkDdiUnload = Unload;
	d.DxgkDdiQueryInterface = QueryInterface;
	d.DxgkDdiQueryAdapterInfo = QueryAdapterInfo;
	d.DxgkDdiSetPointerPosition = SetPointerPosition;
	d.DxgkDdiSetPointerShape = SetPointerShape;
	d.DxgkDdiIsSupportedVidPn = IsSupportedVidPn;
	d.DxgkDdiRecommendFunctionalVidPn = RecommendFunctionalVidPn;
	d.DxgkDdiEnumVidPnCofuncModality = EnumVidPnCofuncModality;
	d.DxgkDdiSetVidPnSourceVisibility = SetVidPnSourceVisibility;
	d.DxgkDdiCommitVidPn = CommitVidPn;
	d.DxgkDdiUpdateActiveVidPnPresentPath = UpdateActiveVidPnPresentPath;
	d.DxgkDdiRecommendMonitorModes = RecommendMonitorModes;
	d.DxgkDdiQueryVidPnHWCapability = QueryVidPnHWCapability;
	d.DxgkDdiPresentDisplayOnly = PresentDisplayOnly;
	d.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = StopDeviceAndReleasePostDisplayOwnership;
	d.DxgkDdiSystemDisplayEnable = SystemDisplayEnable;
	d.DxgkDdiSystemDisplayWrite = SystemDisplayWrite;
	return DxgkInitializeDisplayOnlyDriver(drv, reg, &d);
}
