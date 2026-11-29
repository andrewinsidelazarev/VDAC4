@echo off
rem Builds BOING.ELF (ESP app of the Boing Ball demo, build\) and its Evo launcher _SD\BOING.SPG.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\build_demo.ps1" boing
exit /b %errorlevel%
