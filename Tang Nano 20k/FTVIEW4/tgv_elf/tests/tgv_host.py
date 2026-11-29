"""Сборка TGV.ELF для ПК (DLL tests/tgv_dll.c) и общие помощники тестов звука TGV на плате VDAC4.

DLL — тот же main/app.c и тот же декодер MP3 (mp3_source.c музыкального плеера VDAC4 + Helix),
что в модуле ESP; вместо ядра прошивки — заглушки и модель ЦАП (tests/tgv_dll.c). Helix для ПК —
своя копия с переносимым real/assembly.h (tests/helix_host_assembly.h): в Helix для Windows вставки
MSVC x86, у clang x64 их нет. Нужны clang (E:/zx/llvm/bin/clang.exe или CLANG) и проект VDAC4
(VDAC4_ROOT, по умолчанию — репозиторий, в котором лежит этот файл).
"""
from __future__ import annotations

import ctypes
import os
import shutil
import struct
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
PLUGIN = HERE.parent                      # FTVIEW4/tgv_elf
# Стадия сборки DLL — вне дерева исходников: E:\zx\cache\tmp (или TGV_HOST_BUILD)
BUILD = Path(os.environ.get('TGV_HOST_BUILD', r'E:\zx\cache\tmp\tgv_host'))
CLANG = os.environ.get('CLANG', r'E:\zx\llvm\bin\clang.exe')
VDAC4 = Path(os.environ.get('VDAC4_ROOT', str(PLUGIN.parents[2])))   # корень репозитория VDAC4
SDK = VDAC4 / 'ESP32 S3 Zero N8R8' / 'Firmware' / 'modules' / 'sdk' / 'include'
MP3_SOURCE = VDAC4 / 'ESP32 S3 Zero N8R8' / 'Sound' / 'modules' / 'mp3' / 'main' / 'mp3_source.c'
HELIX = (VDAC4 / 'ESP32 S3 Zero N8R8' / 'Firmware' / 'managed_components' / 'chmorgan__esp-libhelix-mp3'
         / 'libhelix-mp3')
FFMPEG = Path(os.environ.get('FFMPEG', r'C:\Users\andre\AppData\Local\FTViewConvert\ffmpeg-9.0.2.exe'))
APP = PLUGIN / 'main' / 'app.c'

CMD_OPEN, CMD_DATA, CMD_CTL, CMD_STAT = 0xE0, 0xE1, 0xE2, 0xE3
RESP_OPEN, RESP_STAT = 0xF4, 0xF5
CTL_PLAY, CTL_PAUSE, CTL_RESUME, CTL_STOP = 1, 2, 3, 4
ST_WANT, ST_PLAYING, ST_READY, ST_DONE, ST_ERROR = 1, 2, 4, 8, 16


def missing() -> str | None:
    for need in (Path(CLANG), SDK / 'zm_app.h', MP3_SOURCE, HELIX / 'mp3dec.c'):
        if not need.exists():
            return f'нет {need}'
    return None


def build_dll() -> Path:
    BUILD.mkdir(parents=True, exist_ok=True)
    dll = BUILD / 'tgv_esp.dll'
    sources = [HERE / 'tgv_dll.c', APP, HERE / 'helix_host_assembly.h', MP3_SOURCE]
    if dll.exists() and dll.stat().st_mtime >= max(p.stat().st_mtime for p in sources):
        return dll
    helix = BUILD / 'helix'
    if helix.exists():
        shutil.rmtree(helix)
    shutil.copytree(HELIX, helix)
    shutil.copyfile(HERE / 'helix_host_assembly.h', helix / 'real' / 'assembly.h')
    objs = []

    def cc(src: Path, obj: str, *flags: str) -> None:
        out = BUILD / obj
        cmd = [CLANG, '-c', '-O2', '-w', '-D_CRT_SECURE_NO_WARNINGS', '-I' + str(SDK),
               '-I' + str(helix / 'pub'), '-I' + str(helix / 'real'), *flags, str(src), '-o', str(out)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            raise AssertionError(f'{src.name}:\n{r.stdout}{r.stderr}')
        objs.append(str(out))

    for i, src in enumerate(sorted(helix.glob('*.c')) + sorted((helix / 'real').glob('*.c'))):
        cc(src, f'h{i}.o')
    cc(MP3_SOURCE, 'mp3_source.o', '-Dmain=mp3_main')
    cc(HERE / 'tgv_dll.c', 'tgv_dll.o', '-Wall')
    r = subprocess.run([CLANG, '-shared', *objs, '-o', str(dll)], capture_output=True, text=True)
    if r.returncode:
        raise AssertionError('link:\n' + r.stdout + r.stderr)
    return dll


_LIB: ctypes.CDLL | None = None


def lib() -> ctypes.CDLL:
    global _LIB
    if _LIB is None:
        _LIB = ctypes.CDLL(str(build_dll()))
        u8p, u16p = ctypes.POINTER(ctypes.c_uint8), ctypes.POINTER(ctypes.c_uint16)
        _LIB.u_command.argtypes = [ctypes.c_uint8, ctypes.c_char_p, ctypes.c_uint16, u8p, ctypes.c_char_p, u16p]
        _LIB.d_stats.argtypes = [ctypes.POINTER(ctypes.c_double)]
        _LIB.d_take.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.c_size_t]
        _LIB.d_take.restype = ctypes.c_size_t
    return _LIB


class TgvApp:
    """TGV.ELF в DLL: как его видит прошивка (main → start → command → stop)."""

    def __init__(self) -> None:
        self.dll = lib()
        assert self.dll.u_load() >= 1
        assert (self.dll.u_command_first(), self.dll.u_command_last()) == (CMD_OPEN, CMD_STAT)
        assert self.dll.u_start() == 0

    def command(self, cmd: int, payload: bytes = b'') -> tuple[int, bytes]:
        code = ctypes.c_uint8()
        out = ctypes.create_string_buffer(1100)
        length = ctypes.c_uint16()
        rc = self.dll.u_command(cmd, payload, len(payload), ctypes.byref(code), out, ctypes.byref(length))
        assert rc == 0, f'command() вернула {rc}'
        return code.value, out.raw[:length.value]

    def status(self, reply: bytes) -> dict:
        flags, free, received, ms, starves = struct.unpack('<BIIIH', reply[:15])
        out = dict(flags=flags, free=free, received=received, ms=ms, starves=starves)
        if len(reply) > 15:
            out['volume'] = reply[15]                 # TGV.ELF 1.1
        return out

    def stats(self) -> dict:
        out = (ctypes.c_double * 8)()
        self.dll.d_stats(out)
        keys = ('written', 'played', 'rate', 'channels', 'underruns', 'first_ms', 'open', 'paused')
        return dict(zip(keys, list(out)))

    def samples(self) -> list[float]:
        n = self.dll.d_take(None, 0)
        buf = (ctypes.c_float * n)()
        self.dll.d_take(buf, n)
        return list(buf)

    def stop(self) -> None:
        assert self.dll.u_stop() == 0, 'задача TGV.ELF не кончилась'


def beeps_pcm(seconds: float, rate: int, at: list[float], freq: int = 1000, length: float = 0.08) -> bytes:
    """PCM 16 бит моно: тишина и писки freq Гц длиной length с в моменты at."""
    import math
    total = int(seconds * rate)
    pcm = [0] * total
    for t in at:
        start = int(t * rate)
        for i in range(int(length * rate)):
            if start + i < total:
                pcm[start + i] = int(20000 * math.sin(2 * math.pi * freq * i / rate))
    return struct.pack(f'<{total}h', *pcm)


def encode_mp3(pcm: bytes, rate: int, workdir: Path, bitrate: str = '64k', channels: int = 1) -> bytes:
    workdir.mkdir(parents=True, exist_ok=True)
    raw, mp3 = workdir / 'beeps.raw', workdir / 'beeps.mp3'
    raw.write_bytes(pcm)
    subprocess.run([str(FFMPEG), '-v', 'error', '-y', '-f', 's16le', '-ar', str(rate), '-ac', '1', '-i', str(raw),
                    '-ac', str(channels), '-c:a', 'libmp3lame', '-b:a', bitrate, '-write_xing', '0', str(mp3)],
                   check=True)
    return mp3.read_bytes()


def onsets(samples: list[float], channels: int, rate: int, threshold: float = 0.3) -> list[float]:
    """Моменты начала писков (с): первый отсчёт громче threshold после ≥ 0,2 с тишины."""
    out, quiet = [], rate
    for i in range(0, len(samples) // channels):
        v = abs(samples[i * channels])
        if v > threshold:
            if quiet >= rate // 5:
                out.append(i / rate)
            quiet = 0
        else:
            quiet += 1
    return out
