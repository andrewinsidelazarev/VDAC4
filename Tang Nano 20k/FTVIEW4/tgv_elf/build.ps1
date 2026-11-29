# Сборка модуля ESP TGV.ELF — звук роликов TGV видеоплеера FTVIEW4 (банк TGV, ..\src\tgv.c).
# ESP-IDF и SDK приложений — из проекта VDAC4. Модуль хранится в репозитории готовым (dist\TGV.ELF);
# на карту Evo он идёт в /WC/ESP/, FTVIEW4 сам кладёт его в кэш ESP. Пересобирать — после правки
# main\app.c.
#   powershell -ExecutionPolicy Bypass -File build.ps1
param(
    [string]$IdfEnv = 'E:\zx\esp\idf-env.ps1',
    [string]$IdfBuild = 'E:\zx\cache\tmp\tgv_elf_build'   # стадия сборки — вне дерева исходников
)
$ErrorActionPreference = 'Stop'
$Src = $PSScriptRoot
# Корень проекта платы (папка, в которой лежит VDAC4): tgv_elf → FTVIEW4 → Tang Nano 20k → VDAC4 → он
$Vdac4 = Split-Path (Split-Path (Split-Path $Src))
$Board = Split-Path $Vdac4
$env:PYTHONUTF8 = '1'; $env:PYTHONIOENCODING = 'utf-8'
. $IdfEnv
$Python = Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
& $Python (Join-Path $env:IDF_PATH 'tools\idf.py') -C $Src -B $IdfBuild "-DVDAC_ROOT=$($Board.Replace('\','/'))" build
if ($LASTEXITCODE) { throw 'ESP-IDF build failed: TGV.ELF' }
$Elf = Join-Path $Src 'dist\TGV.ELF'
Copy-Item -LiteralPath (Join-Path $IdfBuild 'tgv.app.elf') -Destination $Elf -Force
# Все внешние символы даёт прошивка, все секции загрузчик кладёт
& $Python (Join-Path $Vdac4 'ESP32 S3 Zero N8R8\Sound\tools\check_module_symbols.py') $Elf
if ($LASTEXITCODE) { throw 'ELF loader validation failed: TGV.ELF' }
# «Адрес минус смещение» в данных: загрузчик перевёл бы его на шину команд
& $Python (Join-Path $Vdac4 'Tang Nano 20k\Cores\MD\tests\check_elf_pointers.py') $Elf
if ($LASTEXITCODE) { throw 'ELF pointer check failed: TGV.ELF' }
$Hash = (Get-FileHash -LiteralPath $Elf -Algorithm SHA256).Hash
Write-Host "Ready: $Elf ($((Get-Item $Elf).Length) bytes) SHA-256 $Hash"
