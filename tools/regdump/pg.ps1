# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
$k='HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000'
foreach ($n in 'DisablePowerGating','DisableAllClockGating','DisableSAMUPowerGating','DisableSamuClockGating','DisableAcpPowerGating','DisableClkReqSupport') {
  Set-ItemProperty -Path $k -Name $n -Value 1 -Type DWord
}
Get-ItemProperty $k | Select-Object DisablePowerGating,DisableAllClockGating,DisableSAMUPowerGating,DisableSamuClockGating,DisableAcpPowerGating,DisableClkReqSupport,DisableDRMDMA1Engine | Format-List | Out-File C:\ps4amd\pg.txt -Encoding ascii
