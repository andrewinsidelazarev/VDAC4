# Board — корень репозитория VDAC4 (по умолчанию — две папки выше: demo/WALL-E лежит в нём).
param([string]$Board=(Join-Path $PSScriptRoot '..\..'),[string]$IdfEnv='E:\zx\esp\idf-env.ps1',[string]$Sjasm='E:\zx\z80\zuma\sjasmplus.exe')
$ErrorActionPreference='Stop'
$roomRoot=$PSScriptRoot
$roomBoard=$Board
$roomSjasm=$Sjasm
$env:PYTHONUTF8='1';$env:PYTHONIOENCODING='utf-8'
. $IdfEnv
$roomPython=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
$roomIdfBuild=Join-Path $roomRoot 'build\idf'
& $roomPython (Join-Path $env:IDF_PATH 'tools\idf.py') -C $roomRoot -B $roomIdfBuild "-DVDAC_ROOT=$($roomBoard.Replace('\','/'))" build
if($LASTEXITCODE){throw 'ESP-IDF build failed'}
$roomSd=Join-Path $roomRoot '_SD'
New-Item -ItemType Directory -Force $roomSd | Out-Null
$roomElf=Join-Path $roomSd 'ROOMTEST.ELF'
Copy-Item -LiteralPath (Join-Path $roomIdfBuild 'roomtest.app.elf') -Destination $roomElf -Force
$roomEsp=Join-Path $roomBoard 'ESP32 S3 Zero N8R8'
& $roomPython (Join-Path $roomEsp 'Sound\tools\check_module_symbols.py') $roomElf
if($LASTEXITCODE){throw 'ELF loader validation failed'}
$roomLauncher=Join-Path $roomRoot 'launcher'
New-Item -ItemType Directory -Force (Join-Path $roomLauncher '_spg') | Out-Null
Push-Location $roomLauncher
try {
    & $roomPython prep.py $roomElf
    if($LASTEXITCODE){throw 'SPG preparation failed'}
    & $roomSjasm --nologo "--inc=$(Join-Path $roomEsp 'Network\shared\z80')" '--sym=build/esp_app.sym' esp_app.asm
    if($LASTEXITCODE){throw 'Z80 assembly failed'}
    $roomSpgTools=Join-Path $roomEsp 'Network\ZiFi SPG\_spg'
    $env:PATH=$roomSpgTools+';'+$env:PATH
    Set-Location (Join-Path $roomLauncher '_spg')
    & (Join-Path $roomSpgTools 'spgbld.exe') -b (Join-Path $roomLauncher 'build\spgbld.ini') (Join-Path $roomSd 'ROOMTEST.SPG')
    if($LASTEXITCODE){throw 'SPG packaging failed'}
} finally {Pop-Location}
Get-FileHash -LiteralPath (Join-Path $roomSd 'ROOMTEST.SPG'),$roomElf -Algorithm SHA256 | Format-Table
Write-Host "Ready: $roomSd\ROOMTEST.SPG"
