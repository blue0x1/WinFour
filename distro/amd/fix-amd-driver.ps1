# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# winFour: installs the AMD driver again on a Windows that is already set up.
# Started by fix-amd-driver.cmd. It corrects two things in C:\ps4\amd's INF:
#  - v1.0.0's INF matched only one revision of the PS4 Pro's GPU (REV_11)
#  - DriverVer must be the version of amdkmdag.sys, or Windows refuses the GPU
$inf = 'C:\ps4\amd\U0382934.inf'; $ver = '27.20.20913.2000'
if (-not (Test-Path $inf)) { "There is no AMD driver in C:\ps4\amd. Nothing was changed."; exit 1 }
if ((Get-PSDrive C).Free -lt 3GB) { 'Please free at least 3 GB on drive C: first. Nothing was changed.'; exit 1 }
$enc = [Text.Encoding]::GetEncoding(1252)
$old = [IO.File]::ReadAllText($inf, $enc)
$t = $old -replace 'DEV_9924&REV_11', 'DEV_9924' -replace '(?m)^DriverVer=[^\r\n]*', "DriverVer=08/02/2022, $ver"
if ($t -cne $old) { [IO.File]::WriteAllText($inf, $t, $enc); 'Driver setup file corrected.' } else { 'Driver setup file was already right.' }
'Installing the AMD driver. This can take 15 minutes. Please do not turn the PS4 off.'
Get-ChildItem C:\Windows\INF\oem*.inf | Where-Object { Select-String -Path $_.FullName -Pattern '^CatalogFile=ps4amd.cat' -Quiet } |
  Where-Object { -not (Select-String -Path $_.FullName -Pattern "^DriverVer=.*$([regex]::Escape($ver))" -Quiet) } |
  ForEach-Object { "Removing the driver with the wrong version ($($_.Name))..."; pnputil /delete-driver $_.Name /uninstall /force }
$log = 'C:\ps4\install.log'; $n0 = @(Get-Content $log -ErrorAction SilentlyContinue).Count
powershell -NoProfile -ExecutionPolicy Bypass -File C:\ps4\install.ps1
$new = @(Get-Content $log | Select-Object -Skip $n0)
$bad = @($new | Where-Object { $_ -match 'pnputil: .*(Failed|error)' })
Get-PnpDevice -Class Display | ForEach-Object {
  "$($_.FriendlyName): $((Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_DriverVersion).Data) $($_.Problem)" }
if ($bad.Count -or -not ($new -match 'pnputil: .*Driver package (added successfully|is up-to-date)|already exists')) {
  'FAILED: the AMD driver was not installed. Please send us C:\ps4\install.log.'; $bad; exit 1 }
'Finished. Shut Windows down and unplug the PS4 for 1 minute before the next start.'
