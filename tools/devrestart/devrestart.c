/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* devrestart <instance-id substring> | -rescan | -list [substring]
 * Restart (property-change) matching devices, rescan the PnP tree, or list
 * devices with their problem code. For the stripped Windows 10 on the PS4,
 * which has no devcon, pnputil /restart-device or PowerShell. */
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <string.h>

static void upcase(char *s) { for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32; }

int main(int argc, char **argv)
{
	if (argc < 2) { puts("usage: devrestart <id substring> | -rescan | -list [substring]"); return 2; }
	if (!strcmp(argv[1], "-rescan")) {
		DEVINST root;
		CONFIGRET r = CM_Locate_DevNodeA(&root, NULL, CM_LOCATE_DEVNODE_NORMAL);
		if (r == CR_SUCCESS) r = CM_Reenumerate_DevNode(root, CM_REENUMERATE_SYNCHRONOUS | CM_REENUMERATE_RETRY_INSTALLATION);
		printf("rescan: %lu\n", (unsigned long)r);
		return r != CR_SUCCESS;
	}
	int list = !strcmp(argv[1], "-list");
	char want[512] = "";
	if (!list || argc > 2) { strncpy(want, argv[list ? 2 : 1], sizeof want - 1); upcase(want); }
	HDEVINFO h = SetupDiGetClassDevsA(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
	if (h == INVALID_HANDLE_VALUE) { puts("SetupDiGetClassDevs failed"); return 1; }
	SP_DEVINFO_DATA d = { sizeof d };
	int n = 0;
	for (DWORD i = 0; SetupDiEnumDeviceInfo(h, i, &d); i++) {
		char id[512];
		if (CM_Get_Device_IDA(d.DevInst, id, sizeof id, 0) != CR_SUCCESS) continue;
		char up[512]; strcpy(up, id); upcase(up);
		if (want[0] && !strstr(up, want)) continue;
		ULONG st = 0, prob = 0;
		CM_Get_DevNode_Status(&st, &prob, d.DevInst, 0);
		if (list) { printf("%3lu %s\n", prob, id); n++; continue; }
		SP_PROPCHANGE_PARAMS p = { { sizeof(SP_CLASSINSTALL_HEADER), DIF_PROPERTYCHANGE }, DICS_PROPCHANGE, DICS_FLAG_GLOBAL, 0 };
		BOOL ok = SetupDiSetClassInstallParamsA(h, &d, &p.ClassInstallHeader, sizeof p) &&
			  SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, h, &d);
		if (!ok) {      /* a device that never started: disable + enable */
			p.StateChange = DICS_DISABLE;
			SetupDiSetClassInstallParamsA(h, &d, &p.ClassInstallHeader, sizeof p);
			SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, h, &d);
			p.StateChange = DICS_ENABLE;
			SetupDiSetClassInstallParamsA(h, &d, &p.ClassInstallHeader, sizeof p);
			ok = SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, h, &d);
		}
		CM_Get_DevNode_Status(&st, &prob, d.DevInst, 0);
		printf("%s: %s (error %lu), problem now %lu\n", id, ok ? "restarted" : "FAILED", ok ? 0 : GetLastError(), prob);
		n++;
	}
	SetupDiDestroyDeviceInfoList(h);
	if (!n) puts("no matching device");
	return 0;
}
