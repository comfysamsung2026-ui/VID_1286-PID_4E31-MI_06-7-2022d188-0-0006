# Етап 1b. Самопідписаний каталог для marvell_mi06_usbser.inf і встановлення.
# Тестовий режим Windows НЕ потрібен: ядро завантажує usbser.sys від Microsoft,
# а наш підпис потрібен лише для INF-пакета (перевіряє PnP, не ядро).
#
# Потрібно: Windows SDK, компонент "Signing Tools for Desktop Apps" (makecat.exe, signtool.exe).
# Запуск: PowerShell ВІД АДМІНІСТРАТОРА у теці з INF:
#   powershell -ExecutionPolicy Bypass -File .\2_sign_and_install.ps1
param([switch]$NoInstall)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$inf = 'marvell_mi06_usbser.inf'
$cat = 'marvell_mi06_usbser.cat'
$subject = 'CN=Local Marvell usbser driver signing'

# 1. Знайти makecat.exe і signtool.exe у Windows SDK
$kits = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
$arch = if ([Environment]::Is64BitOperatingSystem) { 'x64' } else { 'x86' }
function Find-Tool($name) {
    $t = Get-ChildItem $kits -Recurse -Filter $name -ErrorAction SilentlyContinue |
         Where-Object { $_.DirectoryName -like "*\$arch" } | Sort-Object FullName -Descending | Select-Object -First 1
    if (-not $t) { throw "$name не знайдено в $kits. Встановіть Windows SDK (Signing Tools for Desktop Apps)." }
    $t.FullName
}
$makecat = Find-Tool 'makecat.exe'
$signtool = Find-Tool 'signtool.exe'
Write-Host "makecat : $makecat"
Write-Host "signtool: $signtool"

# 2. Сертифікат (створюється один раз, потім береться наявний)
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object Subject -eq $subject | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Subject $subject -Type CodeSigningCert `
            -CertStoreLocation Cert:\LocalMachine\My -NotAfter (Get-Date).AddYears(10)
    Write-Host "Створено сертифікат $($cert.Thumbprint)"
}
# Довіра саме цьому сертифікату на цьому ПК: Root + TrustedPublisher
Export-Certificate -Cert $cert -FilePath "$PWD\local_signing.cer" | Out-Null
foreach ($store in 'Root','TrustedPublisher') {
    Import-Certificate -FilePath "$PWD\local_signing.cer" -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
}

# 3. Каталог (.cat) з INF
@"
[CatalogHeader]
Name=$cat
ResultDir=.
PublicVersion=0x0000001
EncodingType=0x00010001
CATATTR1=0x10010001:OSAttr:2:6.1,2:6.2,2:6.3,2:10.0

[CatalogFiles]
<hash>$inf=$inf
<hash>${inf}ATTR1=0x10010001:OSAttr:2:6.1,2:6.2,2:6.3,2:10.0
"@ | Set-Content -Encoding ASCII marvell.cdf
if (Test-Path $cat) { Remove-Item $cat }
& $makecat -v marvell.cdf
if ($LASTEXITCODE -ne 0) { throw "makecat завершився з помилкою $LASTEXITCODE" }

# 4. Підпис каталогу
& $signtool sign /v /sm /s My /sha1 $cert.Thumbprint /fd sha256 $cat
if ($LASTEXITCODE -ne 0) { throw "signtool sign: помилка $LASTEXITCODE" }
& $signtool verify /v /pa $cat

# 5. Встановлення
if (-not $NoInstall) {
    pnputil /add-driver "$PWD\$inf" /install
    Write-Host "`nГотово. Перепідключіть пристрій або в Диспетчері пристроїв: Дія -> Оновити конфігурацію."
}
