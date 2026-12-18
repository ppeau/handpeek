@echo off
rem UmeFrame installer (Windows). Double-click it, or run "install.bat --help" for the options.
rem Uses the bundled uv to run the installer with Python 3.12 (downloaded by uv the first time; nothing to install).
setlocal
"%~dp0bin\uv.exe" run --no-project --python 3.12 --quiet "%~dp0app\fht_install.py" %*
set rc=%errorlevel%
if "%~1"=="" (echo. & pause)
exit /b %rc%
