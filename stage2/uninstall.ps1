# Видалити MUSBSerWdf і тестовий сертифікат. Від адміністратора.
# -DisableTestMode  також вимкнути тестовий режим
param([switch]$DisableTestMode)
$out = pnputil /enum-drivers | Out-String
foreach ($b in ($out -split "`r?`n\s*`r?`n")) {
    if ($b -match 'musbserwdf\.inf' -and $b -match '(oem\d+\.inf)') {
        pnputil /delete-driver $Matches[1] /uninstall /force
    }
}
foreach ($store in 'My','Root','TrustedPublisher') {
    Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object Subject -eq 'CN=MUSBSerWdf Test Signing' | Remove-Item -Verbose
}
if ($DisableTestMode) { bcdedit /set testsigning off; Write-Host "Перезавантажте ПК." }
