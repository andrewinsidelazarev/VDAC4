; Текстовое окно состояния для Wild Commander.
;
; UiText — готовый шаблон с полями фиксированной ширины. Обновление состояния
; меняет байты прямо в шаблоне, после чего WC_TXTPR перерисовывает всё окно.
; Такой подход не требует хранить координаты каждой строки и предсказуемо работает
; с кодировкой экрана Wild Commander.

UI_FIELD_STATUS equ 30
; Байтов поля Status: видимая ширина и пять кодов цвета шкалы Wi-Fi
; (wifi_signal.asm), которые места на экране не занимают.
UI_STATUS_BYTES equ UI_FIELD_STATUS+5
UI_FIELD_IP     equ 32
UI_FIELD_FW     equ 30
UI_FIELD_CLIENT equ 30
UI_FIELD_LAST   equ 30
UI_FIELD_PORT   equ 5
UI_FIELD_ROOT   equ 16                  ; имя отдаваемого тома (0.18)
UI_VOL_NAME_W   equ 16                  ; окно выбора тома: поле имени
UI_VOL_DESC_W   equ 22                  ; и поле пояснения
UI_VOL_W        equ 46                  ; ширина окна выбора: 44 знака внутри рамки
        ASSERT 1+3+UI_VOL_NAME_W+UI_VOL_DESC_W+1+1 == UI_VOL_W-2, полоса — во всю ширину, по знаку поля

; Создать окно, сохранить закрываемую им область экрана и заполнить динамические
; поля начальными значениями.
Ui_Open:
        ; Центрирует сам PRWOW: X/Y=#FF он заменяет серединой ТЕКУЩЕГО
        ; текстового режима WC (80/90 колонок, 25/30/36 строк) — и записывает
        ; вычисленное обратно в дескриптор. Поэтому #FF ставится перед каждым
        ; показом: страница плагина живёт между запусками, и без этого окно
        ; вставало бы по координатам прошлого режима. Прежде они были зашиты
        ; (13,5), и окно стояло по центру только в 80x25.
        ;
        ; Буфер фона сбрасывается по той же причине: ненулевой адрес PRWOW
        ; считает уже выделенным и фон не сохраняет, а адрес от прошлого
        ; запуска к нынешнему экрану отношения не имеет.
        ld ix,FtpWindow
        ld (ix+2),#FF
        ld (ix+3),#FF
        ld (ix+8),0
        ld (ix+9),0
        call WC_PRWOW
        ld hl,UiClientNone
        call Ui_SetClient
        ld hl,UiLastNone
        call Ui_SetLast
        ld hl,UiFirmwareUnknown
        call Ui_SetFirmware
        call Ui_BuildPort
        IFDEF ZIFI_SPI
        xor a                            ; том по умолчанию — карта Evo (страница живёт между запусками)
        call Ui_SetRoot
        ENDIF
        ret

; Перерисовать содержимое окна с позиции (1,1) относительно его клиентской части.
Ui_Draw:
        ld ix,FtpWindow
        ld hl,UiText
        ld de,#0101
        jp WC_TXTPR

; HL — нуль-терминированная строка нового состояния. Поле очищается целиком,
; вместе с местом под коды цвета шкалы Wi-Fi.
Ui_SetStatus:
        push hl
        call Ui_ClearStatus
        pop hl
        ld de,UiStatusField
        ld b,UI_FIELD_STATUS
        jp Ui_CopyField

; HL — строка версии нативной прошивки либо явная пометка об отсутствии SYS_INFO.
Ui_SetFirmware:
        ld de,UiFirmwareField
        ld b,UI_FIELD_FW
        jp Ui_CopyField

; HL — описание управляющего FTP-клиента.
Ui_SetClient:
        ld de,UiClientField
        ld b,UI_FIELD_CLIENT
        jp Ui_CopyField

; HL — последняя принятая FTP-команда; управляющие байты заменяются точками.
Ui_SetLast:
        ld de,UiLastField
        ld b,UI_FIELD_LAST
        jp Ui_CopyField

; HL — исходная строка с нулём, DE — поле, B — ширина поля.
Ui_CopyField:
        push hl
        push de
        push bc
        ld a,' '
.clear:
        ld (de),a
        inc de
        djnz .clear
        pop bc
        pop de
        pop hl
.copy:
        ld a,b
        or a
        ret z
        ld a,(hl)
        or a
        ret z
        cp 32
        jr nc,.printable
        ld a,'.'
.printable:
        ld (de),a
        inc de
        inc hl
        dec b
        jr .copy

; Перевести порт из тела FTP_START в десятичный текст без ведущих нулей.
; Поле использует тот же LinkFtpPort, который реально отправляется ESP.
Ui_BuildPort:
        ld de,UiPortField
        ld b,UI_FIELD_PORT
        ld a,' '
.clear:
        ld (de),a
        inc de
        djnz .clear
        ld de,UiPortField
        ld hl,(LinkFtpPort)
        jp U16_ToDec

; Собрать отображаемый IPv4 без схемы и порта. Поле предварительно очищается
; пробелами, чтобы короткий новый адрес не оставил хвост старого.
;
; ВАЖНО: LocalIp — это ЧЕТЫРЕ ДВОИЧНЫХ БАЙТА от ESP, а не строка. Прежний код
; копировал их через CopyZNoTerm, то есть до первого нулевого байта: он вылетал
; за пределы четырёх байт, гнал мусор в поле, переполнял его и затирал чужую
; память (мусор на экране и следы после выхода из плагина). Теперь каждый октет
; переводится в десятичный текст явно.
Ui_BuildIp:
        ld de,UiIpField
        ld b,UI_FIELD_IP
        ld a,' '
.clear:
        ld (de),a
        inc de
        djnz .clear
        ld de,UiIpField
        ld hl,LocalIp
        ld b,4                         ; четыре октета через точку
.octet:
        push bc
        push hl
        ld l,(hl)
        ld h,0
        call U16_ToDec                 ; DE сдвигается за записанные цифры
        pop hl
        pop bc
        inc hl
        dec b
        ret z
        ld a,'.'
        ld (de),a
        inc de
        jr .octet

        IFDEF ZIFI_SPI
; (0.18) Выбор тома при старте сервера. Пользователь: «FTP сервер при старте если находит SD-Card
; Tang и/или Flash Drive ESP должен выводить список выбора что расшаривать - ZX Evo, SD Card Tang,
; USB Drive ESP32», «Если выбран ZX-Evo - расшарка как и раньше».
; Вход: A — маска томов из ответа ESP (бит 0 — карта Evo, 1 — microSD Tang, 2 — флешка USB-C).
; Кроме карты Evo ничего нет — окна нет, сразу A=0. Иначе — окно в стиле окна VDAC4 VFS: строки —
; только тома, что есть; ↑↓ — выбор, Enter — отдать выбранный, Esc — выйти из плагина.
; Выход: CF=0 и A — номер тома; CF=1 — Esc.
Ui_ChooseVolume:
        ld c,a
        and %00000110
        ret z                            ; одна карта Evo: A=0, CF=0
        ld de,UiVolList
        ld b,0                           ; сколько строк
        xor a                            ; номер тома
.collect:
        srl c                            ; бит тома — в CF
        jr nc,.absent
        ld (de),a
        inc de
        inc b
.absent:
        inc a
        cp FTP_VOLUMES
        jr c,.collect
        ld a,b
        ld (UiVolRows),a
        xor a
        ld (UiVolSel),a                  ; полоса — на первой строке: карта Evo
        call WC_WAITUP                   ; Enter, которым запустили плагин, — не выбор
        ld ix,VolWindow
        ld a,(UiVolRows)
        add a,8
        ld (ix+5),a                      ; высота: строки + 8, как у окна VDAC4 VFS
        ld (ix+2),#FF                    ; центр текущего режима, как Ui_Open
        ld (ix+3),#FF
        ld (ix+8),0
        ld (ix+9),0
        call WC_PRWOW
.draw:
        call Ui_VolBuild
        ld ix,VolWindow
        ld hl,ProtoBuf
        ld de,#0101
        call WC_TXTPR
.wait:
        ei
        halt
        call WC_ESC
        jr nz,.cancel
        call WC_ENTER
        jr nz,.chosen
        call WC_DOWN
        jr nz,.down
        call WC_UP
        jr z,.wait
        ld a,(UiVolSel)
        sub 1
        jr c,.wait
        jr .moved
.down:
        ld a,(UiVolRows)
        ld b,a
        ld a,(UiVolSel)
        inc a
        cp b
        jr nc,.wait
.moved:
        ld (UiVolSel),a
        jr .draw
.chosen:
        call .close
        ld a,(UiVolSel)
        ld e,a
        ld d,0
        ld hl,UiVolList
        add hl,de
        ld a,(hl)
        or a                             ; CF=0
        ret
.cancel:
        call .close
        scf
        ret
.close:
        call WC_WAITUP                   ; та же клавиша не уйдёт в WC
        ld ix,VolWindow
        jp WC_RRESB

; Текст окна выбора — в ProtoBuf: пока окно открыто, ответов ESP плагин не ждёт. Каждая строка
; выбора — одной ширины в обоих видах: полоса, ушедшая со строки, затирается целиком.
Ui_VolBuild:
        ld de,ProtoBuf
        ld hl,UiVolHead
        call CopyZNoTerm
        ld b,0                           ; номер строки
.row:
        ld a,(UiVolRows)
        cp b
        jr z,.foot
        ld a,' '                         ; поле слева — цветом окна
        ld (de),a
        inc de
        ld a,(UiVolSel)
        sub b
        ld c,a                           ; 0 — строка под полосой
        ld hl,UiVolBar                   ; полоса: чёрный по голубому и « ► »
        jr z,.bar
        ld hl,UiVolLead
.bar:
        call CopyZNoTerm
        push bc
        ld hl,UiVolList
        ld c,b
        ld b,0
        add hl,bc
        ld a,(hl)                        ; номер тома этой строки
        call Ui_VolName
        pop bc
        call Ui_PutRow
        ld hl,UiVolEnd                   ; пробел и новая строка
        call CopyZNoTerm
        inc b
        jr .row
.foot:
        ld hl,UiVolFoot
        call CopyZNoTerm
        xor a
        ld (de),a
        ret

; HL — строка тома A (0…2): [7,7][имя][5][пояснение],0.
Ui_VolName:
        add a,a
        ld l,a
        ld h,0
        push de
        ld de,UiVolNames
        add hl,de
        pop de
        ld a,(hl)
        inc hl
        ld h,(hl)
        ld l,a
        ret

; Строку HL до нуля — в DE; C=0 (строка под полосой) — без кодов цвета 1…9: строка полосы — одним
; её цветом.
Ui_PutRow:
        ld a,(hl)
        inc hl
        or a
        ret z
        cp #0A
        jr nc,.char
        inc c
        dec c
        jr z,Ui_PutRow                   ; под полосой код пропустить
.char:
        ld (de),a
        inc de
        jr Ui_PutRow

; Имя отдаваемого тома A (0…2) — в строку Root окна сервера.
Ui_SetRoot:
        call Ui_VolName
        inc hl
        inc hl                           ; за кодами цвета 7,7
        ld de,UiRootField
        ld b,UI_FIELD_ROOT
        jp Ui_CopyField

VolWindow:
        db #81,0                         ; тень и рамка стиля 1 (двойная)
        db #FF,#FF                       ; X,Y: центр
        db UI_VOL_W,10                   ; высоту ставит Ui_ChooseVolume
        db #17,0                         ; белые знаки по синему, как окно сервера
        dw 0
        db 2,0                           ; разделитель ╟──╢ — над строкой клавиш
        dw UiHeader
        dw 0
        dw 0
UiVolHead:
        db #0D
        db #0E,7,7,"Share over FTP",#0D
        db #0D,0
UiVolBar:       db 6,1," ",#10," ",0
UiVolLead:      db "   ",0
UiVolEnd:       db " ",#0D,0
; Тома: имя ярко-белым (7,7) в UI_VOL_NAME_W знаков, пояснение голубым (5) в UI_VOL_DESC_W
UiVolEvo:
.n:     db 7,7,"ZX Evo"
        ds UI_VOL_NAME_W-($-.n-2),' '
.d:     db 5,"card of the WC panel"
        ds UI_VOL_DESC_W-($-.d-1),' '
        db 0
UiVolTang:
.n:     db 7,7,"SD Card Tang"
        ds UI_VOL_NAME_W-($-.n-2),' '
.d:     db 5,"Tang microSD via ESP"
        ds UI_VOL_DESC_W-($-.d-1),' '
        db 0
UiVolUsb:
.n:     db 7,7,"USB Drive ESP32"
        ds UI_VOL_NAME_W-($-.n-2),' '
.d:     db 5,"ESP32 USB-C flash"
        ds UI_VOL_DESC_W-($-.d-1),' '
        db 0
UiVolNames:     dw UiVolEvo,UiVolTang,UiVolUsb
UiVolFoot:
        db #0D                           ; пустая строка
        db #0D                           ; строка разделителя (его рисует PRWOW)
        db #0E,6,6,#18,#19,7," choose    "
        db 6,6,"Enter",7," share    "
        db 6,6,"Esc",7," exit",0
UiVolList:      ds FTP_VOLUMES           ; номера томов по строкам окна
UiVolRows:      db 0
UiVolSel:       db 0

; Отказ запуска: включён VDAC4 VFS (как у SMB). Своё окно — только причина и что сделать; полей
; сервера нет, ESP не трогали. Закрывается любой клавишей (фон восстанавливает RRESB).
Ui_VfsRefuse:
        ld ix,VfsWindow
        ld (ix+2),#FF                    ; центр текущего режима, как Ui_Open
        ld (ix+3),#FF
        ld (ix+8),0
        ld (ix+9),0
        call WC_PRWOW
        ld ix,VfsWindow
        ld hl,UiVfsText
        ld de,#0101
        call WC_TXTPR
        call WC_WAITUP                   ; клавиша запуска плагина ещё может быть нажата
.wait:
        ei
        halt
        call WC_ESC
        jr nz,.done
        call WC_ANYK                     ; любая клавиша (KBSCN с обычной таблицей её не видит)
        jr z,.wait
.done:
        call WC_WAITUP                   ; отпущена — WC её не примет за свою команду
        ld ix,VfsWindow
        jp WC_RRESB

VfsWindow:
        db #81                         ; тень и рамка стиля 1
        db 0
        db #FF,#FF                     ; X,Y: центр, см. Ui_VfsRefuse
        db 40,9                        ; ширина и высота: 7 строк текста
        db #2F                         ; окно ошибки: ярко-белые символы по красному
        db 0
        dw 0
        db 0,0
        dw UiHeader
        dw 0
        dw 0

UiVfsText:                             ; #0E — строка по центру окна
        db #0E,"FTP cannot start: VDAC4 VFS is on.",#0D
        db #0E,"SD2 is the Tang microSD or the VFS",#0D
        db #0E,"volume, both served by the ESP.",#0D,#0D
        db #0E,"Turn it off: F10 - VDAC4 VFS,",#0D
        db #0E,"then start FTP again.",#0D
        db #0E,"Any key - return to WC",0
        ENDIF

; Дескриптор окна формата Wild Commander. Текст не привязан к дескриптору:
; содержимое печатается отдельно через TXTPR, а RRESB восстанавливает фон.
FtpWindow:
        db #81                         ; тень и рамка стиля 1
        db 0
        db #FF,#FF                     ; X,Y: центр, см. Ui_Open
        db 52,19                       ; ширина и высота
        db #17                         ; синий фон, ярко-белые символы
        db 0
        dw 0
        db 0,0
        dw UiHeader
        dw 0
        dw 0                           ; содержимое выводится через TXTPR

UiHeader:
        IFDEF ZIFI_SPI
        db #0E,9," VDAC4 FTP Server ",0
        ELSE
        db #0E,9," ZiFi FTP Server ",0
        ENDIF

UiText:
        db #0E,"FTP server for ZX Evolution / TS-Config",#0D,#0D
        db "Status : "
UiStatusField:
        ds UI_STATUS_BYTES,' '
        db #0D
        db "IP     : "
UiIpField:
        ds UI_FIELD_IP,' '
        db #0D
        db "Port   : "
UiPortField:
        ds UI_FIELD_PORT,' '
        db #0D
        db "Firmware: "
UiFirmwareField:
        ds UI_FIELD_FW,' '
        db #0D,#0D
        IFDEF ZIFI_SPI
        db "Root   : / of "
UiRootField:
        ds UI_FIELD_ROOT,' '
        db #0D
        ELSE
        db "Root   : /  (whole selected SD card)",#0D
        ENDIF
        db "Access : read / write",#0D
        db "Data   : passive FTP (active fallback)",#0D,#0D
        db "Client : "
UiClientField:
        ds UI_FIELD_CLIENT,' '
        db #0D
        db "Last   : "
UiLastField:
        ds UI_FIELD_LAST,' '
        db #0D,#0D
        db #0E,"ESC - stop server and return to WC",0

UiStageConfig:     db "Reading /zifi/zifi.ini",0
        IFDEF ZIFI_SPI
UiStageZifi:       db "Detecting ESP",0
        ELSE
UiStageZifi:       db "Detecting ZiFi",0
        ENDIF
UiStageWifiJoin:   db "Connecting to Wi-Fi",0
UiStageFtp:        db "Starting FTP listener",0
UiWifiWaiting:     db "Wi-Fi [................]   0%",0
UiErrorSd:         db "ERROR: no readable SD volume",0
UiErrorDir:        db "ERROR: /zifi directory missing",0
UiErrorIni:        db "ERROR: /zifi/zifi.ini missing",0
UiErrorConfig:     db "ERROR: invalid zifi.ini",0
        IFDEF ZIFI_SPI
UiErrorNoZifi:     db "ERROR: no ESP on the SPI",0
        ELSE
UiErrorNoZifi:     db "ERROR: ZiFi not detected",0
        ENDIF
UiErrorServer:     db "ERROR: FTP listener failed",0
UiErrorFirmware:   db "ERROR: ESP does not answer (no READY)",0
UiClientNone:      db "not connected",0
UiClientConnected: db "connected, login required",0
UiClientLogged:    db "connected and logged in",0
UiLastNone:        db "-",0
UiFirmwareUnknown: db "detecting...",0
UiFirmwareSilent:  db "ESP silent: no SYS_INFO",0
