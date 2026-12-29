# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# winFour: checks the PS4 settings of the AMD graphics driver in the registry and
# writes the ones that are missing or wrong. A driver install that was cut off by a
# crash can leave some out, and the graphics chip then hangs. Also: Windows keeps
# the crash file of a graphics hang. Report: winfour-logs\winfour-fix.txt
param([string]$Reg = 'C:\ps4\reg.txt', [string]$Out = 'C:\Users\Public\Desktop\winfour-logs\winfour-fix.txt')
$class = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
$script:lines = @(); $script:put = 0; $script:bad = 0
function Say($m) { $script:lines += $m; $m }
function Set-Checked($key, $name, $want) {
    $p = Get-ItemProperty -Path $key -Name $name -ErrorAction SilentlyContinue
    $now = if ($p) { $p.$name } else { $null }
    if ($null -ne $now -and [string]$now -eq [string]$want) { return }
    $was = if ($null -eq $now) { 'missing' } else { "was $now" }
    if (-not (Test-Path $key)) { New-Item $key -Force | Out-Null }
    Set-ItemProperty -Path $key -Name $name -Value $want -Type DWord -ErrorAction SilentlyContinue
    $p = Get-ItemProperty -Path $key -Name $name -ErrorAction SilentlyContinue
    if ($p -and [string]$p.$name -eq [string]$want) { $script:put++; Say "put back: $name = $want ($was)" }
    else { $script:bad++; Say "COULD NOT WRITE: $name = $want ($was)" }
}
Say "winfour-fix $(Get-Date -Format s)"
$want = @(Get-Content $Reg -ErrorAction SilentlyContinue | ForEach-Object { if ($_ -match '^HKR,,(\w+),%REG_DWORD%,(\d+)\s*$') { , @($matches[1], [int]$matches[2]) } })
$keys = @(Get-ChildItem $class -ErrorAction SilentlyContinue | Where-Object { $_.PSChildName -match '^\d{4}$' } |
    Where-Object { (Get-ItemProperty $_.PSPath -Name MatchingDeviceId -ErrorAction SilentlyContinue).MatchingDeviceId -match 'VEN_1002&DEV_9924' })
Say "settings to check: $($want.Count), AMD driver entries: $($keys.Count)"
foreach ($k in $keys) {
    $i = Get-ItemProperty $k.PSPath
    Say "entry $($k.PSChildName): driver $($i.DriverVersion), $($i.InfPath), $($i.InfSection), Direct3D files $(@($i.UserModeDriverName | Where-Object { $_ -and (Test-Path $_) }).Count) of $(@($i.UserModeDriverName | Where-Object { $_ }).Count)"
    foreach ($w in $want) { Set-Checked $k.PSPath $w[0] $w[1] }
}
Set-Checked 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\System' 'DisableAcrylicBackgroundOnLogon' 1
$wer = 'HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting'
Set-Checked $wer 'Disabled' 1
Set-Checked "$wer\FullLiveKernelReports" 'SystemThrottleThreshold' 0
Set-Checked "$wer\FullLiveKernelReports" 'ComponentThrottleThreshold' 0
if ($want.Count -lt 50 -or -not $keys.Count) { Say 'FAILED: the AMD driver or its settings list was not found.' }
elseif ($script:bad) { Say "FAILED: $($script:bad) settings could not be written." }
else { Say "DONE: $($script:put) settings put back." }
New-Item (Split-Path $Out) -ItemType Directory -Force | Out-Null
$script:lines | Out-File $Out -Append -Encoding ascii
