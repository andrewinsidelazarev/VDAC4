@echo off
rem Builds DEMO3D.ELF (ESP app of the 3D demo, build\) and its Evo launcher _SD\DEMO3D.SPG.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\build_demo.ps1" demo3d
exit /b %errorlevel%
