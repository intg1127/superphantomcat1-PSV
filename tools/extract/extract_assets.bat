@echo off
setlocal
cd /d "%~dp0"
set "APK=%~1"
if "%APK%"=="" set "APK=Super Cat-10147-1.147.apk"
if not exist "%APK%" goto noapk
if not exist "ux0_data\supercat" mkdir "ux0_data\supercat"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; Add-Type -AssemblyName System.IO.Compression.FileSystem; $p=(Resolve-Path -LiteralPath '%APK%').Path; $z=[System.IO.Compression.ZipFile]::OpenRead($p); $dest=(Join-Path (Get-Location) 'ux0_data\supercat'); $n=0; foreach($e in $z.Entries){ $fn=$e.FullName; if($fn -like 'assets/*' -and $fn -ne 'assets/'){ $t=Join-Path $dest ($fn.Replace('/','\')); $d=Split-Path $t -Parent; if(-not (Test-Path -LiteralPath $d)){ New-Item -ItemType Directory -Force -Path $d | Out-Null }; [System.IO.Compression.ZipFileExtensions]::ExtractToFile($e,$t,$true); $n++ } }; $z.Dispose(); Write-Host ('OK: extracted ' + $n + ' files to ux0_data\supercat\assets')"
echo.
echo Copy the folder ux0_data\supercat to ux0:data\ on your Vita.
pause
exit /b 0

:noapk
echo [ERROR] APK not found: "%APK%"
echo Put this .bat next to the .apk, or drag the .apk onto this .bat.
pause
exit /b 1
