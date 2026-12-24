@echo off
setlocal
cd /d "%~dp0"
set "APK=%~1"
if "%APK%"=="" set "APK=Super Cat-10147-1.147.apk"
if not exist "%APK%" goto noapk
if not exist "ux0_data\supercat" mkdir "ux0_data\supercat"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; Add-Type -AssemblyName System.IO.Compression.FileSystem; $p=(Resolve-Path -LiteralPath '%APK%').Path; $z=[System.IO.Compression.ZipFile]::OpenRead($p); $e=$z.Entries | Where-Object { $_.FullName -eq 'lib/armeabi/libcocos2djs.so' }; if(-not $e){ Write-Host 'ERROR: libcocos2djs.so not found in apk'; exit 1 }; $dst=Join-Path (Get-Location) 'ux0_data\supercat\libcocos2djs.so'; [System.IO.Compression.ZipFileExtensions]::ExtractToFile($e,$dst,$true); $z.Dispose(); Write-Host ('OK -> ' + $dst + '  (' + [math]::Round((Get-Item $dst).Length/1MB,1) + ' MB)')"
echo.
echo Copy the folder ux0_data\supercat to ux0:data\ on your Vita.
pause
exit /b 0

:noapk
echo [ERROR] APK not found: "%APK%"
echo Put this .bat next to the .apk, or drag the .apk onto this .bat.
pause
exit /b 1
