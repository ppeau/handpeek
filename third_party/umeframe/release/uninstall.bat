@echo off
rem UmeFrame uninstaller (Windows). Double-click it: asks whether to remove UmeFrame from the Frame, this PC or both,
rem and whether to keep your settings. Same as "install.bat --uninstall" (options: --pc-only, --frame-only, --purge,
rem --target steamos@<frame address>, --yes).
setlocal
"%~dp0bin\uv.exe" run --no-project --python 3.12 --quiet "%~dp0app\fht_install.py" --uninstall %*
set rc=%errorlevel%
if "%~1"=="" (echo. & pause)
exit /b %rc%