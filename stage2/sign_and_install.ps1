# Етап 2. Тестовий підпис і встановлення MUSBSerWdf.sys
# Запуск: PowerShell ВІД АДМІНІСТРАТОРА у теці stage2 після build.cmd
#   powershell -ExecutionPolicy Bypass -File .\sign_and_install.ps1
# Ключі:  -EnableTestMode  увімкнути тестовий режим (потрібне перезавантаження)
#         -NoInstall       лише підписати
param([switch]$EnableTestMode, [switch]$NoInstall)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$pkg = Join-Path $PSScriptRoot 'package'
$subject = 'CN=MUSBSerWdf Test Signing'

# 0. Тестовий режим: власний .sys без підпису Microsoft ядро прийме лише в ньому
$bcd = (bcdedit /enum '{current}') -join "`n"
$testOn = $bcd -match 'testsigning\s+(Yes|Так)'
if (-not $testOn) {
    $sb = try { Confirm-SecureBootUEFI } catch { $false }
    if ($sb) {
        Write-Warning "Secure Boot увімкнено. Тестовий режим не ввімкнеться, доки Secure Boot не вимкнуть у BIOS/UEFI."
    }
    if ($EnableTestMode) {
        bcdedit /set testsigning on
        Write-Host "Тестовий режим увімкнено. Перезавантажте ПК і запустіть скрипт ще раз (без -EnableTestMode)."
        exit 0
    }
    Write-Warning "Тестовий режим вимкнено. Запустіть зі -EnableTestMode або: bcdedit /set testsigning on"
}

# 1. signtool з EWDK або Windows SDK
$signtool = (Get-Command signtool.exe -ErrorAction SilentlyContinue).Source
if (-not $signtool) {
    $signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
        Where-Object DirectoryName -like '*\x64' | Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $signtool) { throw "signtool.exe не знайдено. Запустіть з вікна EWDK або встановіть Windows SDK." }

# 2. Тестовий сертифікат
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object Subject -eq $subject | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Subject $subject -Type CodeSigningCert `
            -CertStoreLocation Cert:\LocalMachine\My -NotAfter (Get-Date).AddYears(10)
}
$cer = Join-Path $PSScriptRoot 'MUSBSerWdf_test.cer'
Export-Certificate -Cert $cert -FilePath $cer | Out-Null
foreach ($store in 'Root','TrustedPublisher') {
    Import-Certificate -FilePath $cer -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
}

# 3. Підпис .sys (вбудований) і .cat
foreach ($f in "$pkg\MUSBSerWdf.sys", "$pkg\MUSBSerWdf.cat") {
    if (-not (Test-Path $f)) { throw "$f не знайдено. Спершу build.cmd" }
    & $signtool sign /sm /s My /sha1 $cert.Thumbprint /fd sha256 $f
    if ($LASTEXITCODE -ne 0) { throw "signtool: помилка для $f" }
}

# 4. Встановлення
if (-not $NoInstall) {
    pnputil /add-driver "$pkg\MUSBSerWdf.inf" /install
    Write-Host "`nПерепідключіть пристрій. У Диспетчері пристроїв: 'Marvell Serial Port (MI_06) (COMx)'."
    Write-Host "Якщо Windows лишила старий драйвер: ПКМ на пристрої -> Оновити драйвер -> Вибрати зі списку -> MUSBSerWdf."
}
