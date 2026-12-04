      ifndef _ptx_asm_defined
      define _ptx_asm_defined

; Плеер zifi: PT2, PT3 и TurboSound С. В. Булбы (PTSPlay.asm), модуль — в
; страницах ОЗУ (VDAC4, 2026-12-03). Входы прежние: +3 — запуск, +5 — кадр,
; +8 — тишина; SETUP (PTS.SETUP) — флаги, бит 7 — пройдена точка петли.
;
; Прежде zifi включал страницы музыки в окна #0000-#7FFF, и модуль больше
; 32 КБ не помещался. Теперь модуль лежит в страницах ОЗУ подряд, а плеер
; сам подключает нужные страницы в окна #0000/#4000 на время чтения: поток
; паттерна (PTS.PTDECW), сэмпл и орнамент (PTS.MAPW в CHREGS), номера
; позиций и строку таблицы паттернов (PTS.RDHL, PTS.COPYV).
; Предел остаётся только у самого формата: PT3 и PT2 адресуют данные
; 16-битными смещениями, поэтому модуль — до 64 КБ; у TurboSound два модуля,
; каждый — в своих страницах.

      module PTX
      ld hl,End
      jr Init
Play  jp 0
Mute  jp 0

; Запуск. D — страница ОЗУ, с которой начинается модуль; E — страница
; второго модуля TurboSound (0 — модуль один). Модуль начинается с начала
; страницы. Формат проверяется по копии заголовка (PTS.HDR): прежде проверка
; читала модуль прямо из окна, а TurboSound искался перебором памяти —
; теперь его по метке «02TS» в конце файла находит zifi.
; Модуль неизвестного формата не играется: Play и Mute — пустые.
Init
      ld a,d
      ld (PTS.BasePg1),a
      ld a,e
      ld (PTS.BasePg2),a
      ld a,d
      ld hl,0
      ld de,PTS.HDR
      ld bc,512
      call PTS.COPYP            ; первые 512 байтов модуля — в HDR
      ld a,(PTS.BasePg2)
      and a
      jr z,.single
      ld hl,PTS.HDR
      call PT3.CheckFormat      ; TurboSound: два модуля PT3
      jr nz,.single
      ld a,PTS.SETUP.TS02
      jr .start
.single
      ld hl,PTS.HDR
      call PT2.CheckFormat
      ld a,PTS.SETUP.PT2
      jr z,.start
      ld hl,PTS.HDR
      call PT3.CheckFormat
      ld a,PTS.SETUP.TSPT3      ; PT3, TurboSound AlCo внутри модуля — сам
      jr nz,.none
.start
      ld hl,0                   ; модуль 1 — со смещения 0 своих страниц
      ld de,0                   ; модуль 2 — тоже
      call PTS.INIT
      ld hl,PTS.PLAY
      ld de,PTS.MUTE
      jr .addr
.none ld hl,.ex
      ld d,h,e,l
.addr ld (Play+1),hl
      ld (Mute+1),de
.ex   ret

      endmod

      define HaveFormatCheck
      define NoPrologue
      include "PTSPlay.asm"
      include "pt3.asm"
      include "pt2.asm"
PTX.End
      display "PTX module size: ",PTX.End-PTX.Init
      endif
