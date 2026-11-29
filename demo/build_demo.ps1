# Сборка демы VDAC4: приложение ESP (проект ESP-IDF с project_elf, Firmware/components/elf_loader)
# и его запускатель с Evo.
#
#   .\build_demo.ps1 demo3d   # -> demo3d\_SD\DEMO3D.SPG
#   .\build_demo.ps1 boing    # -> boing\_SD\BOING.SPG
#
# ELF — build\app\ИМЯ.ELF демы; Sound\tools\check_module_symbols.py сверяет его внешние символы с
# тем, что даёт ядро ESP (с чужим символом на плате не свяжется), ищет секции, которых загрузчик
# не кладёт, и указатели вне загружаемых секций. Затем ESP App SPG\build.bat собирает ИМЯ.SPG с
# этим ELF внутри; готовый SPG для карты — в _SD демы, рядом — его ELF (на карте он не нужен:
# он внутри SPG).
param(
    [Parameter(Mandatory = $true)]
    [string]$Name
)

$ErrorActionPreference = 'Stop'
$demoName = $Name
if (-not (Test-Path (Join-Path $PSScriptRoot "$demoName\CMakeLists.txt"))) { throw "no demo $demoName" }

if (-not ($env:IDF_PATH -and $env:IDF_PYTHON_ENV_PATH)) {
    $scripts = @($env:ZIFI_IDF_ENV, 'E:\zx\esp\idf-env.ps1') | Where-Object { $_ -and (Test-Path $_) }
    if (-not $scripts) { throw 'ESP-IDF was not found: set ZIFI_IDF_ENV to an environment script' }
    . @($scripts)[0]
}
Remove-Item Env:MSYSTEM -ErrorAction SilentlyContinue
# скрипт окружения исполняется в этой области и затирает переменные ($Name и др.): пути — после него
$Name = $demoName
$dir = Join-Path $PSScriptRoot $Name
$esp = Join-Path $PSScriptRoot '..\ESP32 S3 Zero N8R8'
$file = $Name.ToUpper()
$python = Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
$idf = Join-Path $env:IDF_PATH 'tools\idf.py'

if (-not (Test-Path (Join-Path $dir 'sdkconfig'))) {
    & $python $idf -C $dir set-target esp32s3
    if ($LASTEXITCODE -ne 0) { throw "set-target $Name failed" }
}
& $python $idf -C $dir build
if ($LASTEXITCODE -ne 0) { throw "build $Name failed" }
# не build\ИМЯ.ELF: на диске без регистра букв это сам ELF ESP-IDF (build\имя.elf)
$elf = Join-Path $dir "build\app\$file.ELF"
New-Item -ItemType Directory -Force (Split-Path $elf) | Out-Null
Copy-Item (Join-Path $dir "build\$Name.app.elf") $elf -Force
& $python (Join-Path $esp 'Sound\tools\check_module_symbols.py') $elf
if ($LASTEXITCODE -ne 0) { throw "$file.ELF failed the loader check (symbols, sections, pointers)" }
Write-Host ("{0}.ELF: {1} bytes" -f $file, (Get-Item $elf).Length)

$spg = Join-Path $esp 'Network\ESP App SPG'
& cmd /c "`"$(Join-Path $spg 'build.bat')`" `"$elf`""
if ($LASTEXITCODE -ne 0) { throw "$file.SPG build failed" }
$sd = Join-Path $dir '_SD'
New-Item -ItemType Directory -Force $sd | Out-Null
Copy-Item (Join-Path $spg "build\$file.SPG") (Join-Path $sd "$file.SPG") -Force
Copy-Item $elf (Join-Path $sd "$file.ELF") -Force
Write-Host ("_SD\{0}.SPG: {1} bytes" -f $file, (Get-Item (Join-Path $sd "$file.SPG")).Length)
