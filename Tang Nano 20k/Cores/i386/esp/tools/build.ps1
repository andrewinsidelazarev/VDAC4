# I386.ELF build (ESP layer of the VDAC4 PC 386 core) and the ELF loader compatibility checks.
# Messages in Latin: Windows PowerShell 5.1 reads BOM-less files as ANSI.
# Run from a stage copy on E: (E:\zx\cache\tmp\i386\elf\esp): build/ and dist/ appear next to tools/.
param([string]$Vdac4='E:\zx\Tang Nano 20k VDAC\VDAC4')
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
if (-not $env:IDF_PYTHON_ENV_PATH) { . 'E:\zx\esp\idf-env.ps1' }
$python=Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
& $python "$env:IDF_PATH\tools\idf.py" -B build -D IDF_TARGET=esp32s3 -D "VDAC4_ROOT=$Vdac4" reconfigure
if($LASTEXITCODE) { throw 'ESP configure failed' }
& cmake --build build --target elf
if($LASTEXITCODE) { throw 'ESP build failed' }
New-Item -ItemType Directory -Force dist | Out-Null
Copy-Item build/i386_vdac4.app.elf dist/I386.ELF -Force
# Card for the VDAC4 Cores screen (COREMENU.ELF): card/card.bin (make_card.py from card.json and PNG,
# needs Pillow; drawn by Codex, card/README.md) as section .vdac4.card without ALLOC; the ELF loader skips it.
if (Test-Path card/card.bin) {
  & $python -W ignore "$Vdac4/ESP32 S3 Zero N8R8/Network/VDAC4 Cores/cores_ui/tools/add_card.py" dist/I386.ELF card/card.bin
  if($LASTEXITCODE) { throw 'card insert failed' }
}
& $python "$Vdac4\ESP32 S3 Zero N8R8\Sound\tools\check_module_symbols.py" dist/I386.ELF
if($LASTEXITCODE) { throw 'ELF loader compatibility check failed' }
& $python "$Vdac4\Tang Nano 20k\Cores\MD\tests\check_elf_pointers.py" dist/I386.ELF
if($LASTEXITCODE) { throw 'ELF pointer check failed' }
Get-Item dist/I386.ELF | Format-Table Name, Length
