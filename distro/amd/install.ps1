# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# winFour: run by C:\Windows\Setup\Scripts\SetupComplete.cmd (as
# SYSTEM, at the end of Windows' own setup) and, if that run did not finish
# (C:\ps4\done missing), again at the first sign-in (autounattend.xml). Windows' start-up on the PS4 put
# this folder (C:\ps4) on the disk. Log: C:\ps4\install.log
#  - HDMI audio (1002:9921) has no INTx on the PS4: MSI on, device restarted
#  - PS4 Pro GPU (1002:9924): certificates, test signing, and AMD's
#    Adrenalin 22.6.1 driver patched for the PS4 Pro (C:\ps4\amd, made from the
#    user's own AMD download), installed with pnputil
#  - Windows Update: no automatic updates, no driver updates (they would
#    replace the PS4 driver)
$ErrorActionPreference = 'Continue'
$d = 'C:\ps4'; $log = "$d\install.log"
function L($m) { "$(Get-Date -Format s) $m" | Out-File $log -Append -Encoding ascii }
L 'start'

Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\PCI' | Where-Object PSChildName -like 'VEN_1002&DEV_9921*' |
  ForEach-Object { Get-ChildItem $_.PSPath } | ForEach-Object {
    $k = "$($_.PSPath)\Device Parameters\Interrupt Management\MessageSignaledInterruptProperties"
    New-Item $k -Force | Out-Null
    Set-ItemProperty $k -Name MSISupported -Value 1 -Type DWord
    L "HDMI audio MSI on: $($_.PSChildName)"
  }
& "$d\devrestart.exe" DEV_9921 2>&1 | ForEach-Object { L "devrestart DEV_9921: $_" }

# USB: Windows must not power down the USB controller, hubs or devices (the
# keyboard and mouse were lost after about 10 minutes): selective suspend off
# in every power plan, and "Allow the computer to turn off this device" off.
$usbs = '2a737441-1930-4402-8d77-b2bebba308a3 48e6b7a6-50f5-4782-a5d4-53bb8f07e226'
powercfg /list | Select-String -Pattern '([0-9a-f-]{36})' | ForEach-Object {
    $g = $_.Matches[0].Value
    powercfg /setacvalueindex $g $usbs.Split(' ')[0] $usbs.Split(' ')[1] 0
    powercfg /setdcvalueindex $g $usbs.Split(' ')[0] $usbs.Split(' ')[1] 0
}
powercfg /setactive SCHEME_CURRENT
New-Item 'HKLM:\SYSTEM\CurrentControlSet\Services\USB' -Force | Out-Null
Set-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\USB' -Name DisableSelectiveSuspend -Value 1 -Type DWord
Get-CimInstance -Namespace root\wmi -ClassName MSPower_DeviceEnable -ErrorAction SilentlyContinue |
  Where-Object { $_.InstanceName -match '^(USB|PCI\\VEN_104D)' } |
  ForEach-Object { Set-CimInstance -InputObject $_ -Property @{ Enable = $false } -ErrorAction SilentlyContinue; L "USB power off: $($_.InstanceName)" }
L 'USB selective suspend off'

# The sign-in screen's acrylic blur (LogonUI) off for every user: the AMD GPU
# hung on the Start menu's blur, and LogonUI was named in the TDR dumps.
New-Item 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\System' -Force | Out-Null
Set-ItemProperty 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\System' -Name DisableAcrylicBackgroundOnLogon -Value 1 -Type DWord
L 'sign-in screen blur off'

$wu = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate'
New-Item "$wu\AU" -Force | Out-Null
Set-ItemProperty "$wu\AU" -Name NoAutoUpdate -Value 1 -Type DWord
Set-ItemProperty "$wu\AU" -Name AUOptions -Value 1 -Type DWord
Set-ItemProperty $wu -Name ExcludeWUDriversInQualityUpdate -Value 1 -Type DWord
L 'Windows Update: no automatic updates, no driver updates'

if (Test-Path "$d\amd\U0382934.inf") {
    # The patched amdkmdag.sys carries our test signature (ps4gpu-test.cer, public
    # part only). The package catalog is signed with a certificate made here, on
    # this PS4, whose private key never leaves it.
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=winFour drivers (this PS4)' -CertStoreLocation Cert:\LocalMachine\My
    $pub = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2 "$d\ps4gpu-test.cer"
    foreach ($s in 'Root', 'TrustedPublisher') {
        $st = New-Object System.Security.Cryptography.X509Certificates.X509Store $s, 'LocalMachine'
        $st.Open('ReadWrite'); $st.Add($cert); $st.Add($pub); $st.Close()
    }
    L "certificates: $($cert.Thumbprint) $($pub.Thumbprint)"
    bcdedit /set testsigning on 2>&1 | ForEach-Object { L "bcdedit: $_" }
    Remove-Item "$d\amd\ps4amd.cat" -ErrorAction SilentlyContinue
    New-FileCatalog -Path "$d\amd" -CatalogFilePath "$d\amd\ps4amd.cat" -CatalogVersion 2.0 | Out-Null
    $sig = Set-AuthenticodeSignature -FilePath "$d\amd\ps4amd.cat" -Certificate $cert -HashAlgorithm SHA256
    L "catalog: $($sig.Status)"
    pnputil /add-driver "$d\amd\U0382934.inf" /install 2>&1 | ForEach-Object { L "pnputil: $_" }
    Get-PnpDevice -Class Display | ForEach-Object { L "display: $($_.FriendlyName) | $($_.Status) | $($_.ConfigManagerErrorCode)" }
}
L 'done'
New-Item "$d\done" -ItemType File -Force | Out-Null
