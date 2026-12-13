# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# Run on the PS4's Windows as Administrator, in the folder with ps4gpu.sys/.inf/-test.pfx:
#   powershell -ExecutionPolicy Bypass -File install.ps1
# Reboot after the first run (test signing turns on at boot).
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$pw = ConvertTo-SecureString 'ps4gpu' -AsPlainText -Force
$cert = Import-PfxCertificate -FilePath ps4gpu-test.pfx -CertStoreLocation Cert:\LocalMachine\My -Password $pw
foreach ($s in 'Root', 'TrustedPublisher') {
    $st = New-Object System.Security.Cryptography.X509Certificates.X509Store $s, 'LocalMachine'
    $st.Open('ReadWrite'); $st.Add($cert); $st.Close()
}
bcdedit /set testsigning on | Out-Null
Remove-Item ps4gpu.cat -ErrorAction SilentlyContinue
New-FileCatalog -Path ps4gpu.sys, ps4gpu.inf -CatalogFilePath ps4gpu.cat -CatalogVersion 2.0 | Out-Null
Set-AuthenticodeSignature -FilePath ps4gpu.cat -Certificate $cert -HashAlgorithm SHA256 | Out-Null
pnputil /add-driver ps4gpu.inf /install
Write-Host 'Done. Reboot if this was the first run (test signing).'
