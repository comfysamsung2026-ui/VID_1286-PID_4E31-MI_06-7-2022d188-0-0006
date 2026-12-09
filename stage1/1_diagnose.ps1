# Етап 1. Діагностика пристрою Marvell VID_1286 PID_4E31
# Запуск: PowerShell (можна без прав адміністратора)
#   powershell -ExecutionPolicy Bypass -File .\1_diagnose.ps1 > report.txt
$ErrorActionPreference = 'SilentlyContinue'
$devs = Get-PnpDevice -PresentOnly:$false | Where-Object { $_.InstanceId -like 'USB\VID_1286&PID_4E31*' }
if (-not $devs) { Write-Host "Пристрій VID_1286 PID_4E31 не знайдено. Підключіть його і повторіть."; exit 1 }
$keys = 'DEVPKEY_Device_HardwareIds','DEVPKEY_Device_CompatibleIds','DEVPKEY_Device_Service',
        'DEVPKEY_Device_DriverInfPath','DEVPKEY_Device_DriverVersion','DEVPKEY_Device_ProblemCode',
        'DEVPKEY_Device_BusReportedDeviceDesc'
foreach ($d in $devs | Sort-Object InstanceId) {
    "=" * 70
    "InstanceId : $($d.InstanceId)"
    "Name       : $($d.FriendlyName)"
    "Status     : $($d.Status)   Class: $($d.Class)"
    foreach ($k in $keys) {
        $v = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName $k).Data
        if ($v -ne $null) { "{0,-36}: {1}" -f $k.Replace('DEVPKEY_Device_',''), ($v -join ' | ') }
    }
}
"=" * 70
"Windows: " + (Get-CimInstance Win32_OperatingSystem).Caption + " " + [Environment]::OSVersion.Version
$sb = try { Confirm-SecureBootUEFI } catch { 'unknown' }
"SecureBoot: $sb"
$hvci = (Get-CimInstance -Namespace root\Microsoft\Windows\DeviceGuard -ClassName Win32_DeviceGuard).SecurityServicesRunning
"Memory Integrity (HVCI) running: " + ($(if ($hvci -contains 2) {'yes'} else {'no'}))
