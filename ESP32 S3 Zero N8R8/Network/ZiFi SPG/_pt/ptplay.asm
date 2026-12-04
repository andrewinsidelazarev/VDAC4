; Сборка плеера музыки zifi: _spg/ptplay.bin, страница 3 программы, адрес #C000.
; Входы: #C003 — запуск (D, E — страницы модулей), #C005 — кадр, #C008 — тишина.
; Собирает build.bat из папки ZiFi SPG: sjasmplus _pt\ptplay.asm.

        DEVICE ZXSPECTRUM128
        ORG #C000
player_start
        include "ptx.asm"
player_end
        ASSERT player_end <= #10000, плеер с буферами не помещается в страницу
        SAVEBIN "_spg/ptplay.bin",player_start,player_end-player_start
