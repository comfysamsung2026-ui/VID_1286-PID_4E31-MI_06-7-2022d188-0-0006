# Відкат етапу 1: видалити наш пакет і сертифікат. Запуск від адміністратора.
$ErrorActionPreference = 'Continue'
$pkgs = pnputil /enum-drivers | Out-String
$blocks = $pkgs -split "`r?`n`r?`n"
foreach ($b in $blocks) {
    if ($b -match 'marvell_mi06_usbser\.inf' -and $b -match '(oem\d+\.inf)') {
        Write-Host "Видаляю $($Matches[1])"
        pnputil /delete-driver $Matches[1] /uninstall /force
    }
}
$subject = 'CN=Local Marvell usbser driver signing'
foreach ($store in 'My','Root','TrustedPublisher') {
    Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object Subject -eq $subject | Remove-Item -Verbose
}
