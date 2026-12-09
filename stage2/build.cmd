@echo off
rem  Build MUSBSerWdf.sys with the Enterprise WDK (EWDK).
rem  1) Mount the EWDK ISO, run LaunchBuildEnv.cmd from its root.
rem  2) In that window: cd /d <this folder> && build.cmd [Debug|Release]
setlocal
set CFG=%1
if "%CFG%"=="" set CFG=Release

where msbuild >nul 2>&1 || (
  echo [!] msbuild not found. Run this from the EWDK window ^(LaunchBuildEnv.cmd^).
  exit /b 1
)

msbuild "%~dp0MUSBSerWdf\MUSBSerWdf.vcxproj" /p:Configuration=%CFG% /p:Platform=x64 /m /nologo /v:minimal
if errorlevel 1 (
  echo [!] Build failed.
  exit /b 1
)

set OUT=%~dp0MUSBSerWdf\x64\%CFG%
set PKG=%~dp0package
if exist "%PKG%" rmdir /s /q "%PKG%"
mkdir "%PKG%"
copy /y "%OUT%\MUSBSerWdf.sys" "%PKG%\" >nul || exit /b 1
rem stampinf already filled DriverVer and KMDFVERSION in the built INF
if exist "%OUT%\MUSBSerWdf\MUSBSerWdf.inf" (
  copy /y "%OUT%\MUSBSerWdf\MUSBSerWdf.inf" "%PKG%\" >nul
) else (
  copy /y "%OUT%\MUSBSerWdf.inf" "%PKG%\" >nul
)

findstr /c:"$KMDFVERSION$" "%PKG%\MUSBSerWdf.inf" >nul && (
  echo [!] stampinf did not fill KmdfLibraryVersion in the INF.
  exit /b 1
)

inf2cat /driver:"%PKG%" /os:10_RS3_X64 /uselocaltime
if errorlevel 1 (
  echo [!] inf2cat failed.
  exit /b 1
)
echo.
echo [ok] Package ready in %PKG%
echo      Next: PowerShell as Administrator: .\sign_and_install.ps1
endlocal
