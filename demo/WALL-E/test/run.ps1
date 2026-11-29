param([string]$Clang='E:\zx\llvm\bin\clang.exe',[string]$Board=(Join-Path $PSScriptRoot '..\..\..'),[string]$FontRom='E:\zx\ft812_rom\ft812_rom_1E0000.bin')
$ErrorActionPreference='Stop'
$roomRoot=Split-Path $PSScriptRoot
$roomOut=Join-Path $roomRoot 'build'
New-Item -ItemType Directory -Force $roomOut | Out-Null
# Сопроцессор BL616 — тот же, что в прошивке: Tang Nano 20k/BL616/copro репозитория VDAC4
$roomVendor=Join-Path $Board 'Tang Nano 20k\BL616\copro'
$roomFlags=@('-std=c11','-O2','-Wall','-Wextra','-Wno-unused-function','-D_CRT_SECURE_NO_WARNINGS',"-I$roomVendor","-I$roomRoot/src")
$roomSources=@("$roomVendor/ft_copro.c","$roomVendor/ft_3d.c","$roomVendor/ft_image.c","$roomVendor/ft_inflate.c")
# WebP (sopro BL616 40+): libwebp files from vdac4_sources.txt, same as the firmware build
$roomWebp=Join-Path $roomVendor 'third_party\libwebp'
$roomFlags+=@('-DHAVE_CONFIG_H','-DWEBP_REDUCE_SIZE','-DWEBP_REDUCE_CSP',"-I$roomWebp")
$roomSources+=@(Get-Content (Join-Path $roomWebp 'vdac4_sources.txt') | Where-Object {$_.Trim()} | ForEach-Object {Join-Path $roomWebp $_.Trim()})
& $Clang @roomFlags "$PSScriptRoot/host.c" "$roomRoot/src/scene.c" @roomSources -o "$roomOut/room-host.exe"
if($LASTEXITCODE){throw 'Host build failed'}
& "$roomOut/room-host.exe" "$roomOut/room-on.ppm" "$roomOut/room-off.ppm"
if($LASTEXITCODE){throw 'Renderer validation failed'}
$roomSdk=Join-Path $Board 'ESP32 S3 Zero N8R8\Firmware\modules\sdk\include'
& $Clang @roomFlags "-I$roomSdk" "$PSScriptRoot/app_test.c" "$roomRoot/src/scene.c" @roomSources -o "$roomOut/app-test.exe"
if($LASTEXITCODE){throw 'App transport test build failed'}
& "$roomOut/app-test.exe" $FontRom
if($LASTEXITCODE){throw 'App transport validation failed'}
# Конвейер кадров: сопроцессор выполняет кольцо лишь при каждом пятом опросе, кадры копятся
& "$roomOut/app-test.exe" $FontRom lazy
if($LASTEXITCODE){throw 'App frame pipeline validation failed'}
