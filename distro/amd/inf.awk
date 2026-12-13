# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# AMD's U0382934.inf (Adrenalin 22.6.1 legacy) -> the PS4 one: our catalog, the
# PS4 GPU IDs, their names, and the PS4 registry settings (file REG, one
# "HKR,,Name,%REG_DWORD%,value" per line) in their own section, added as the
# last AddReg of the Kaveri desktop install, so they win over AMD's defaults and
# are in place before the driver first starts.
# Usage: awk -v REG=reg.txt -f inf.awk U0382934.inf > ps4.inf   (CRLF kept)
BEGIN { while ((getline l < REG) > 0) { sub(/\r$/, "", l); if (l != "") reg[++nreg] = l } }
{
    line = $0; sub(/\r$/, "", line)
    if (line ~ /^\[/) sect = line
    if (line == "[Strings]" && nreg && !regs) {
        printf "[ps4_SoftwareDeviceSettings]\r\n"
        for (i = 1; i <= nreg; i++) printf "%s\r\n", reg[i]
        printf "\r\n"; regs = 1
    }
    if (line == "CatalogFile=U0382934.CAT") { printf "CatalogFile=ps4amd.cat\r\n"; next }
    print
    if (line == "\"%AMD130F.1%\" = ati2mtag_Kaveri_Desktop, PCI\\VEN_1002&DEV_130F&REV_00") {
        printf "\"%%PS4GPU.1%%\" = ati2mtag_Kaveri_Desktop, PCI\\VEN_1002&DEV_9924&REV_11\r\n"
        printf "\"%%PS4GPU.2%%\" = ati2mtag_Kaveri_Desktop, PCI\\VEN_1002&DEV_9920\r\n"
        printf "\"%%PS4GPU.2%%\" = ati2mtag_Kaveri_Desktop, PCI\\VEN_1002&DEV_9922\r\n"
        printf "\"%%PS4GPU.3%%\" = ati2mtag_Kaveri_Desktop, PCI\\VEN_1002&DEV_9923\r\n"
    }
    if (line == "[Strings]" && !strs) {
        printf "PS4GPU.1=\"PS4 Pro GPU (AMD Radeon, Kaveri path)\"\r\n"
        printf "PS4GPU.2=\"PS4 GPU (AMD Radeon, Kaveri path)\"\r\n"
        printf "PS4GPU.3=\"PS4 Slim GPU (AMD Radeon, Kaveri path)\"\r\n"; strs = 1
    }
    if (nreg && sect == "[ati2mtag_Kaveri_Desktop]" && line == "AddReg = MFTDECRegister")
        printf "AddReg = ps4_SoftwareDeviceSettings\r\n"
}
