# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
$id='PCI\VEN_1002&DEV_9924&SUBSYS_99241002&REV_11\3&11583659&0&08'
sc.exe create regdump type= kernel binPath= C:\ps4amd\regdump.sys 2>&1 | Out-Null
Remove-Item C:\ps4amd\regs.txt -ErrorAction SilentlyContinue
sc.exe start regdump 2>&1 | Out-Null
Copy-Item C:\ps4amd\regs.txt C:\ps4amd\regs_on.txt -Force
pnputil /disable-device "$id" | Out-Null
Start-Sleep 5
Remove-Item C:\ps4amd\regs.txt -ErrorAction SilentlyContinue
sc.exe start regdump 2>&1 | Out-Null
Copy-Item C:\ps4amd\regs.txt C:\ps4amd\regs_off.txt -Force
pnputil /enable-device "$id" | Out-Null
Start-Sleep 10
Remove-Item C:\ps4amd\regs.txt -ErrorAction SilentlyContinue
sc.exe start regdump 2>&1 | Out-Null
Copy-Item C:\ps4amd\regs.txt C:\ps4amd\regs_on2.txt -Force
