@echo off
setlocal
rem %~dp0 is taken before any cd: after "cd /d" cmd may resolve it
rem against the new current directory when the script was called by a relative path.
set "HERE=%~dp0"
chcp 65001
rem Put all generated files under build.
if not exist "%HERE%build" mkdir "%HERE%build"
set "SHARED_Z80=%HERE%..\shared\z80"
rem File requests are served by the FTP plugin modules (vfs.asm, fs.asm), as in WC Update.
set "FTP_SRC=%HERE%..\FTP Server\src"
if not exist "%SHARED_Z80%\proto.asm" (
  echo Error: shared sources were not found: %SHARED_Z80%
  exit /b 1
)
cd /d "%HERE%src"

set "SJASM="
if defined SJASMPLUS if exist "%SJASMPLUS%" set "SJASM=%SJASMPLUS%"
if not defined SJASM if exist "C:\z80\zuma\sjasmplus.exe" set "SJASM=C:\z80\zuma\sjasmplus.exe"
if not defined SJASM if exist "E:\zx\z80\zuma\sjasmplus.exe" set "SJASM=E:\zx\z80\zuma\sjasmplus.exe"
if not defined SJASM (
  where sjasmplus.exe
  if not errorlevel 1 set "SJASM=sjasmplus.exe"
)
if not defined SJASM (
  echo Error: sjasmplus.exe was not found.
  exit /b 1
)

rem The plugin is built for the VDAC4 board only: SPI link with the fast DMA exchange, as FTP and SMB (2.1).
if not exist "%HERE%build\vdac4" mkdir "%HERE%build\vdac4"
"%SJASM%" -DZIFI_SPI -DZIFI_SPI_DMA --inc="%SHARED_Z80%" --inc="%FTP_SRC%" --sym=..\build\vdac4\VDAC4UPD.sym --lst=..\build\vdac4\VDAC4UPD.lst main.asm
if errorlevel 1 exit /b 1

echo Built: %HERE%build\vdac4\VDAC4UPD.WMF
