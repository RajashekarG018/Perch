@echo off
setlocal
cd /d "%~dp0"
node relay\android.mjs
if errorlevel 1 pause
