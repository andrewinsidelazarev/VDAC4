# Тестовое ПЗУ модели ПК VDAC4 (22.12.2026). Процессор исполняет его вместо BIOS и по шагам проверяет машину.
# Каждый пройденный шаг — код в порт 80h (модель их печатает); AAh — всё прошло, EEh и EFh — отказ.
#   01 процессор жив          02 память: запись и чтение     03 текст на экране
#   04 таймер считает         05 прерывание таймера через контроллер прерываний
#   06 CMOS: порт «с ожиданием» ESP          07 диск: сектор 0 через буфер IDE
#   10 контроллер клавиатуры отвечает        11 клавиша опросом        12 клавиша по прерыванию
#   13 программа меняет свой код (кэш кода обязан это заметить)
#   14 то же через второй адрес той же памяти при выключенной линии A20 (FFFF:0610 — это 0000:0600)
#   08 линия A20              15 программа меняет свой код при включённой линии A20
#   16 короткий вход в защищённый режим без смены сегмента кода (так делает HimemX) не портит регистр CS
#   17 AdLib отвечает таймером, Sound Blaster играет блок через DMA и даёт прерывание 5
#   18 сетевая карта: ПЗУ с адресом, 3000 байт в её память и назад, кадр уходит и возвращается, прерывание 3
#   19 запрос мыши снят — гаснет и на первом контроллере прерываний (иначе придёт пустое прерывание 15)
#   09 защищённый режим, память выше 1 МБ        AA конец
# После кодов 10 и 11 модель «нажимает» клавишу (A, затем Enter).
# Собирается clang (встроенный ассемблер) и ld.lld — sim/run_model.py.
.intel_syntax noprefix
.code16
.section .text, "ax"
.globl start
start:
    cli
    cld
    mov al, 0x01
    out 0x80, al
    xor ax, ax
    mov ss, ax
    mov sp, 0x7c00
    mov ds, ax
    mov es, ax

# ---- 02: память — 512 слов записать, затем сверить
    mov di, 0x1000
    mov cx, 0x0200
    mov ax, 0x1234
m_wr:
    mov [di], ax
    add ax, 0x0111
    add di, 2
    loop m_wr
    mov di, 0x1000
    mov cx, 0x0200
    mov ax, 0x1234
m_rd:
    cmp [di], ax
    jne fail
    add ax, 0x0111
    add di, 2
    loop m_rd
    mov al, 0x02
    out 0x80, al

# ---- 03: текст на экран (видеопамять B800:0000, знак и цвет)
    mov ax, 0xb800
    mov es, ax
    xor di, di
    mov si, offset msg
    mov ah, 0x1f
t_lp:
    mov al, cs:[si]
    test al, al
    jz t_done
    stosw
    inc si
    jmp t_lp
t_done:
    xor ax, ax
    mov es, ax
    mov al, 0x03
    out 0x80, al

# ---- 04: таймер, канал 0: режим 2, делитель 1193 (1 кГц); счётчик должен идти
    mov al, 0x34
    out 0x43, al
    mov al, 0xa9
    out 0x40, al
    mov al, 0x04
    out 0x40, al
    mov al, 0x00
    out 0x43, al            # защёлкнуть счётчик
    in al, 0x40
    mov bl, al
    in al, 0x40
    mov bh, al
    mov cx, 200
d1: loop d1
    mov al, 0x00
    out 0x43, al
    in al, 0x40
    mov dl, al
    in al, 0x40
    mov dh, al
    cmp bx, dx
    je fail
    mov al, 0x04
    out 0x80, al

# ---- 05: прерывание таймера: контроллер прерываний, вектор 8, три тика
    mov word ptr ds:[0x20], offset irq0
    mov word ptr ds:[0x22], cs
    mov word ptr ds:[0x0500], 0
    mov al, 0x11
    out 0x20, al
    mov al, 0x08
    out 0x21, al
    mov al, 0x04
    out 0x21, al
    mov al, 0x01
    out 0x21, al
    mov al, 0xfe
    out 0x21, al            # открыт только IRQ 0
    sti
    mov bx, 40
i_out:
    mov cx, 0xffff
i_in:
    cmp word ptr ds:[0x0500], 3
    jae i_ok
    loop i_in
    dec bx
    jnz i_out
    jmp fail
i_ok:
    cli
    mov al, 0x05
    out 0x80, al

# ---- 06: CMOS — чтение «с ожиданием»: ячейка 15h — младший байт основной памяти (640 КБ = 0280h)
    mov al, 0x15
    out 0x70, al
    in al, 0x71
    cmp al, 0x80
    jne fail
    mov al, 0x16
    out 0x70, al
    in al, 0x71
    cmp al, 0x02
    jne fail
    mov al, 0x06
    out 0x80, al

# ---- 07: диск: READ SECTORS, сектор 0, 256 слов через буфер; сумма слов известна модели
    mov dx, 0x1f6
    mov al, 0xe0
    out dx, al
    mov dx, 0x1f2
    mov al, 1
    out dx, al
    mov dx, 0x1f3
    xor al, al
    out dx, al
    inc dx
    out dx, al
    inc dx
    out dx, al
    mov dx, 0x1f7
    mov al, 0x20
    out dx, al
    in al, dx               # сразу после команды — «занят»
    test al, 0x80
    jz fail
ide_w:
    in al, dx
    test al, 0x80
    jnz ide_w
    test al, 0x01
    jnz fail
    test al, 0x08
    jz fail
    mov dx, 0x1f0
    mov di, 0x2000
    mov cx, 256
    rep insw
    mov dx, 0x1f7
    in al, dx
    cmp al, 0x50            # блок выбран — диск свободен
    jne fail
    mov si, 0x2000
    mov cx, 256
    xor bx, bx
s_lp:
    lodsw
    add bx, ax
    loop s_lp
    cmp bx, 0x7f80
    jne fail
    mov al, 0x07
    out 0x80, al

# ---- 10: контроллер клавиатуры: самопроверка (команда AAh, ответ 55h)
    mov al, 0xaa
    out 0x64, al
k_st:
    in al, 0x64
    test al, 0x01
    jz k_st
    in al, 0x60
    cmp al, 0x55
    jne fail
    mov al, 0x10
    out 0x80, al            # модель нажимает клавишу A
# ---- 11: клавиша опросом: ждём байт, код набора 1 для A — 1Eh
    mov bx, 20
k_po:
    mov cx, 0xffff
k_pi:
    in al, 0x64
    test al, 0x01
    jnz k_got
    loop k_pi
    dec bx
    jnz k_po
    jmp fail
k_got:
    in al, 0x60
    cmp al, 0x1e
    jne fail
# ---- 12: клавиша по прерыванию: IRQ 1, вектор 9; Enter — 1Ch
    mov word ptr ds:[0x24], offset irq1
    mov word ptr ds:[0x26], cs
    mov byte ptr ds:[0x0502], 0
    mov al, 0xfd
    out 0x21, al            # открыт только IRQ 1
    sti
    mov al, 0x11
    out 0x80, al            # модель нажимает Enter
    mov bx, 20
k_io:
    mov cx, 0xffff
k_ii:
    cmp byte ptr ds:[0x0502], 0
    jne k_irq
    loop k_ii
    dec bx
    jnz k_io
    jmp fail
k_irq:
    cli
    cmp byte ptr ds:[0x0502], 0x1c
    jne fail
    mov al, 0x12
    out 0x80, al

#ifdef CAD_IRQ
# 1B. Полная модель нажимает SEND CTRL+ALT+DEL из F11 после POST 12h.
# Каждое чтение порта 60h должно вызвать следующий IRQ1.
    mov word ptr ds:[0x24], offset irq_cad
    xor si, si
    sti
    mov bx, 20
cad_outer:
    mov cx, 0xffff
cad_next:
    cmp si, 8
    jae cad_got
    loop cad_next
    dec bx
    jnz cad_outer
    jmp fail
cad_got:
    cli
    cmp si, 8
    jne fail
    cmp dword ptr ds:[0x0510], 0x53e0381d
    jne fail
    cmp dword ptr ds:[0x0514], 0x9db8d3e0
    jne fail
    in al, 0x64
    test al, 1
    jnz fail
    mov al, 0x1b
    out 0x80, al
#endif

# ---- 13: программа меняет свой код. В память кладём подпрограмму «mov ax, число / retf» и в цикле меняем
# число прямо в команде. Кэш кода процессора держит строку с этой командой; если он не заметит запись,
# подпрограмма вернёт старое число. Два места: с разными номерами строки кэша.
    xor ax, ax
    mov ds, ax
    mov bx, 0x0000
    .byte 0xe8                          # call smc (байтами: clang собирает call и ret на 32 бита)
    .word smc - . - 2
    mov bx, 0x1230
    .byte 0xe8
    .word smc - . - 2
    mov al, 0x13
    out 0x80, al

# ---- 14: линия A20 выключена, и адрес FFFF:0610 — та же память, что 0000:0600. Подпрограмма лежит в
# 0000:0600; число меняем по одному адресу, а вызываем по другому, и наоборот. Кэши процессора должны
# видеть одну и ту же память под обоими адресами.
    xor ax, ax
    mov es, ax
    mov byte ptr es:[0x0600], 0xb8      # mov ax, число
    mov word ptr es:[0x0601], 0x0000
    mov byte ptr es:[0x0603], 0xcb      # retf
    mov ax, 0xffff
    mov es, ax
    mov cx, 200
a_lp:
    mov es:[0x0611], cx                 # пишем через FFFF:0611 — это 0000:0601
    .byte 0x9a                          # call far 0000:0600
    .word 0x0600, 0x0000
    cmp ax, cx
    jne fail
    mov dx, cx
    not dx
    mov ds:[0x0601], dx                 # пишем через 0000:0601
    .byte 0x9a                          # call far FFFF:0610
    .word 0x0610, 0xffff
    cmp ax, dx
    jne fail
    loop a_lp
    mov al, 0x14
    out 0x80, al

# ---- 08: линия A20. Выключена: FFFF:0010 — это адрес 0. Включаем портом 92h — это уже 1 МБ.
    mov ax, 0xffff
    mov es, ax
    mov word ptr ds:[0x0000], 0x1111
    mov word ptr es:[0x0010], 0x2222
    cmp word ptr ds:[0x0000], 0x2222
    jne fail
    in al, 0x92
    or al, 0x02
    out 0x92, al
    mov word ptr ds:[0x0000], 0x1111
    mov word ptr es:[0x0010], 0x3333
    cmp word ptr ds:[0x0000], 0x1111
    jne fail
    cmp word ptr es:[0x0010], 0x3333
    jne fail
    mov al, 0x08
    out 0x80, al

# ---- 15: программа меняет свой код при включённой линии A20
    mov bx, 0x0460
    .byte 0xe8
    .word smc - . - 2
    mov al, 0x15
    out 0x80, al

# ---- 16: вход в защищённый режим на миг, без смены сегмента кода. Так HimemX ставит сегментам данных
# большой предел при каждом копировании в верхнюю память. Регистр CS при этом меняться не должен.
# Подпрограмму кладём в сегмент 1002h — нарочно не кратный четырём: исходный z386 обнулял два младших
# бита CS (1002h стал бы 1000h), и после первого же прерывания программа читала свои данные не оттуда.
    push cs
    pop ds
    mov ax, 0x1002
    mov es, ax
    mov si, offset pm_touch
    xor di, di
    mov cx, offset pm_touch_end
    sub cx, si
    rep movsb
    .byte 0x9a                          # call far 1002h:0000h
    .word 0x0000, 0x1002
    cmp ax, 0x1002                      # что подпрограмма увидела в CS после выхода из защищённого режима
    jne fail
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov al, 0x16
    out 0x80, al

# ---- 17: звук. AdLib ищут по таймеру: сбросить флаги, пустить таймер 1, подождать — должен встать флаг C0h.
    mov dx, 0x388
    mov al, 4
    out dx, al
    inc dx
    mov al, 0x60
    out dx, al
    mov al, 0x80
    out dx, al
    dec dx
    in al, dx
    and al, 0xe0
    jnz fail
    mov al, 2
    out dx, al
    inc dx
    mov al, 0xff
    out dx, al
    dec dx
    mov al, 4
    out dx, al
    inc dx
    mov al, 0x21
    out dx, al
    dec dx
    mov cx, 2000
o_w:
    in al, dx
    loop o_w
    and al, 0xe0
    cmp al, 0xc0
    jne fail
# Sound Blaster: сброс (записать 1, потом 0), ответ AAh
    mov dx, 0x226
    mov al, 1
    out dx, al
    xor al, al
    out dx, al
    mov dx, 0x22e
    in al, dx
    test al, 0x80
    jz fail
    mov dx, 0x22a
    in al, dx
    cmp al, 0xaa
    jne fail
# прерывание 5 → irq5 (вектор 0Dh), линия открыта, DMA 1: 64 байта с адреса 05000h
    mov word ptr ds:[0x0d*4], offset irq5
    mov word ptr ds:[0x0d*4+2], cs
    mov byte ptr ds:[0x0508], 0
    in al, 0x21
    and al, 0xdf
    out 0x21, al
    mov al, 5
    out 0x0a, al
    xor al, al
    out 0x0c, al
    mov al, 0x49
    out 0x0b, al
    xor al, al
    out 0x02, al
    mov al, 0x50
    out 0x02, al
    xor al, al
    out 0x83, al
    mov al, 63
    out 0x03, al
    xor al, al
    out 0x03, al
    mov al, 1
    out 0x0a, al
    mov dx, 0x22c
    mov al, 0x40                        # частота 22 кГц
    out dx, al
    mov al, 211
    out dx, al
    mov al, 0x14                        # один блок, 64 байта
    out dx, al
    mov al, 63
    out dx, al
    xor al, al
    out dx, al
    sti
    mov ecx, 400000
b_w:
    cmp byte ptr ds:[0x0508], 0
    jne b_ok
    dec ecx
    jnz b_w
    cli
    jmp fail
b_ok:
    cli
    in al, 0x08                         # у канала 1 встал флаг конца
    test al, 2
    jz fail
    mov al, 0x17
    out 0x80, al

# ---- 18: сетевая карта NE2000 (порты 300h…31Fh). Модель возвращает отправленный кадр обратно.
    mov dx, 0x31f                       # сброс: прочитать порт
    in al, dx
    mov dx, 0x307
    in al, dx
    test al, 0x80
    jz fail
    push cs
    pop ds
    mov si, offset n_init
    mov cx, offset n_init_end
    sub cx, si
    shr cx, 1
n_i:
    lodsw                               # AL — номер регистра, AH — значение
    mov dx, 0x300
    add dl, al
    mov al, ah
    out dx, al
    loop n_i
    mov ax, 0x1000                      # дальше DS и ES — буферы в памяти: 0 — образец, 1000h — прочитанное
    mov ds, ax
    mov es, ax
    # ПЗУ с адресом: 32 байта, каждый байт повторён, в конце метка 57h
    xor ax, ax
    mov cx, 32
    mov bl, 0x0a
    .byte 0xe8
    .word n_dma - . - 2
    mov di, 0x1000
    mov cx, 16
    rep insw
    .byte 0xe8
    .word n_rdc - . - 2
    cmp word ptr ds:[0x1000], 0x0202
    jne fail
    cmp word ptr ds:[0x101e], 0x5757
    jne fail
    # образец: 3000 байт, первые шесть — адрес «всем»; длиннее буфера ПЛИС, значит обмен идёт двумя частями
    xor di, di
    mov cx, 1500
    mov ax, 0x1234
n_p:
    stosw
    add ax, 0x0b0d
    loop n_p
    mov dword ptr ds:[0], 0xffffffff
    mov word ptr ds:[4], 0xffff
    mov ax, 0x4000
    mov cx, 3000
    mov bl, 0x12
    .byte 0xe8
    .word n_dma - . - 2
    xor si, si
    mov cx, 1500
    rep outsw
    .byte 0xe8
    .word n_rdc - . - 2
    mov ax, 0x4000
    mov cx, 3000
    mov bl, 0x0a
    .byte 0xe8
    .word n_dma - . - 2
    mov di, 0x1000
    mov cx, 1500
    rep insw
    .byte 0xe8
    .word n_rdc - . - 2
    xor si, si
    mov di, 0x1000
    mov cx, 1500
    repe cmpsw
    jne fail
    # отправить первые 1500 байт; кадр вернётся в кольцо приёма, карта поднимет прерывание 3
    mov dx, 0x304
    mov al, 0x40
    out dx, al
    inc dx
    mov al, 0xdc
    out dx, al
    inc dx
    mov al, 0x05
    out dx, al
    mov dx, 0x300
    mov al, 0x26
    out dx, al
    mov dx, 0x307
    mov cx, 50000
n_w:
    in al, dx
    and al, 3
    cmp al, 3                           # и «отправлен», и «принят»
    je n_ok
    loop n_w
    jmp fail
n_ok:
    mov al, 0x0a                        # контроллер прерываний: какие запросы ждут
    out 0x20, al
    in al, 0x20
    test al, 0x08
    jz fail
    mov al, 3                           # погасить оба признака
    out dx, al
    mov ax, 0x4d00                      # заголовок кадра в кольце: состояние, следующая страница, длина
    mov cx, 4
    mov bl, 0x0a
    .byte 0xe8
    .word n_dma - . - 2
    in ax, dx
    cmp ax, 0x5321
    jne fail
    in ax, dx
    cmp ax, 1504
    jne fail
    .byte 0xe8
    .word n_rdc - . - 2
    mov ax, 0x4d04
    mov cx, 1500
    mov bl, 0x0a
    .byte 0xe8
    .word n_dma - . - 2
    mov di, 0x1000
    mov cx, 750
    rep insw
    .byte 0xe8
    .word n_rdc - . - 2
    xor si, si
    mov di, 0x1000
    mov cx, 750
    repe cmpsw
    jne fail
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov al, 0x18
    out 0x80, al

# ---- 19: мышь сидит на втором контроллере прерываний (линия 12), а он — на линии 2 первого. Прерывания запрещены,
# программа сама забирает байт мыши: запрос обязан погаснуть на обоих контроллерах, иначе позже придёт пустое IRQ 15.
    mov al, 0x11                        # второй контроллер: начало настройки
    out 0xa0, al
    mov al, 0x70                        # его прерывания — с номера 70h
    out 0xa1, al
    mov al, 0x02                        # подключён к линии 2
    out 0xa1, al
    mov al, 0x01
    out 0xa1, al
    mov al, 0xef                        # разрешена только линия 12
    out 0xa1, al
    mov al, 0x60                        # контроллер клавиатуры: разрешить прерывание мыши
    out 0x64, al
    mov al, 0x47
    out 0x60, al
    mov al, 0xd3                        # «считать следующий байт пришедшим от мыши»
    out 0x64, al
    mov al, 0x55
    out 0x60, al
    mov al, 0x0a                        # читать с порта 20h запросы, которые ждут
    out 0x20, al
    mov cx, 50000
c_w:
    in al, 0x20
    test al, 0x04                       # запрос дошёл до первого контроллера
    jnz c_1
    loop c_w
    jmp fail
c_1:
    in al, 0x60                         # забрать байт
    cmp al, 0x55
    jne fail
    mov cx, 1000
c_2:
    in al, 0x20
    test al, 0x04                       # и запроса больше нет
    jz c_ok
    loop c_2
    jmp fail
c_ok:
    mov al, 0xff                        # вернуть как было
    out 0xa1, al
    mov al, 0x60
    out 0x64, al
    mov al, 0x45
    out 0x60, al
    mov al, 0x19
    out 0x80, al

# ---- 1A: сопроцессора нет, и программа должна это увидеть: fninit, fnstcw — и в памяти FFFFh вместо 037Fh. Команда при этом не
# смеет писать в чужую память. У автора fninit и fnstcw писали два байта по адресу, оставшемуся от прошлой команды сложения.
    mov di, 0x0a00
    mov cx, 32
    mov ax, 0x5a5a
    cld
    rep stosw
    mov bx, 0x0a00
    add bx, 0x10
    fninit
    mov bx, 0x0a00
    add bx, 0x20
    fnstcw [0x0a40]
    cmp word ptr [0x0a40], 0xffff
    jne fail
    fnstsw ax
    cmp ax, 0xffff
    jne fail
    mov di, 0x0a00
    mov cx, 32
    mov ax, 0x5a5a
    repe scasw
    jne fail
    mov al, 0x1a
    out 0x80, al

# ---- 09: защищённый режим: таблица сегментов, бит PE, дальний переход в 32-битный код
    mov ax, cs
    mov ds, ax
    lgdt [gdtr]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    .byte 0x66, 0xea
    .long pm32 + 0xf0000
    .word 0x0008

fail:
    mov al, 0xee
    out 0x80, al
f_h:
    hlt
    jmp f_h

# Подпрограмма шага 16 (исполняется из сегмента 1002h): войти в защищённый режим, загрузить сегмент данных
# из таблицы ПЗУ, выйти и вернуть в AX содержимое CS.
pm_touch:
    push ds
    mov ax, 0xf000
    mov ds, ax
    lgdt [gdtr]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp pm_t1
pm_t1:
    mov bx, 0x10
    mov es, bx
    and al, 0xfe
    mov cr0, eax
    mov ax, cs
    pop ds
    .byte 0xcb                          # retf
pm_touch_end:

# Шаг 18: настройка карты — пары «регистр, значение» (что значит каждый — в esp/main/pc_net.h и pc_net.c).
n_init:
    .byte 0x00,0x21, 0x0e,0x49, 0x0a,0x00, 0x0b,0x00, 0x0c,0x04, 0x0d,0x00, 0x01,0x4c, 0x02,0x80, 0x03,0x4c
    .byte 0x07,0xff, 0x0f,0x03, 0x00,0x61, 0x07,0x4d, 0x00,0x22
n_init_end:
# Начать обмен с памятью карты: AX — адрес, CX — байт, BL — команда (0Ah — читать, 12h — писать). DX = порт данных.
n_dma:
    mov dx, 0x308
    out dx, al
    inc dx
    mov al, ah
    out dx, al
    inc dx
    mov al, cl
    out dx, al
    inc dx
    mov al, ch
    out dx, al
    mov dx, 0x300
    mov al, bl
    out dx, al
    mov dx, 0x310
    .byte 0xc3                          # ret
# Дождаться конца обмена и погасить его признак.
n_rdc:
    mov dx, 0x307
    mov cx, 50000
n_r:
    in al, dx
    test al, 0x40
    jnz n_rok
    loop n_r
    jmp fail
n_rok:
    mov al, 0x40
    out dx, al
    .byte 0xc3

# Подпрограмма шагов 13 и 15: код «mov ax, число / retf» по адресу 3000h:BX, число меняется 300 раз.
# Число пишется то словом, то двумя байтами подряд (две записи в память одна за другой).
smc:
    mov ax, 0x3000
    mov es, ax
    mov byte ptr es:[bx], 0xb8          # mov ax, число
    mov word ptr es:[bx+1], 0x0000
    mov byte ptr es:[bx+3], 0xcb        # retf
    mov ds:[0x0504], bx                 # дальний адрес подпрограммы: 3000h:BX
    mov word ptr ds:[0x0506], 0x3000
    mov cx, 300
m_lp:
    test cl, 1
    jz m_two
    mov es:[bx+1], cx
    jmp m_go
m_two:
    mov es:[bx+1], cl
    mov es:[bx+2], ch
m_go:
    .byte 0xff, 0x1e                    # call far [0504h]
    .word 0x0504
    cmp ax, cx
    jne fail
    loop m_lp
    .byte 0xc3                          # ret

irq0:
    push ax
    inc word ptr ds:[0x0500]
    mov al, 0x20
    out 0x20, al
    pop ax
    iret

irq5:
    push ax
    push dx
    inc byte ptr ds:[0x0508]
    mov dx, 0x22e
    in al, dx                           # чтение подтверждает прерывание карты
    mov al, 0x20
    out 0x20, al
    pop dx
    pop ax
    iret

#ifdef CAD_IRQ
irq_cad:
    push ax
    in al, 0x60
    mov ds:[si+0x0510], al
    inc si
    mov al, 0x20
    out 0x20, al
    pop ax
    iret
#endif
irq1:
    push ax
    in al, 0x60
    mov ds:[0x0502], al
    mov al, 0x20
    out 0x20, al
    pop ax
    iret

msg:
    .asciz "VDAC4 PC 386: test ROM running"

.code32
pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x7c00
    mov dword ptr [0x00200000], 0x12345678
    mov dword ptr [0x00000400], 0x9abcdef0
    cmp dword ptr [0x00200000], 0x12345678
    jne fail32
    cmp dword ptr [0x00000400], 0x9abcdef0
    jne fail32
    # 4 КБ выше 3 МБ: запись и сверка (кэш данных, пачки чтения)
    mov edi, 0x00300000
    mov ecx, 1024
    mov eax, 0xa5a50000
p_wr:
    mov [edi], eax
    add eax, 0x00010203
    add edi, 4
    loop p_wr
    mov edi, 0x00300000
    mov ecx, 1024
    mov eax, 0xa5a50000
p_rd:
    cmp [edi], eax
    jne fail32
    add eax, 0x00010203
    add edi, 4
    loop p_rd
    mov al, 0x09
    out 0x80, al
    mov al, 0xaa
    out 0x80, al
# После конца — состояние «как внутри игры»: защищённый режим, частый таймер, процессор навсегда в обработчике
# прерывания (подтверждения контроллеру нет) и без остановки пишет в порты VGA. Из него модель перезапускает
# ПК (PC_MODEL_RESTARTS) — и ПЗУ обязано пройти всё с начала. Так нашлось: RESET PC из Doom срабатывал не сразу.
    mov edi, 0x2000
    mov ecx, 64
    xor eax, eax
    rep stosd
    mov eax, offset busy_irq + 0xf0000
    mov word ptr [0x2000 + 8*8], ax
    mov word ptr [0x2000 + 8*8 + 2], 0x0008
    mov word ptr [0x2000 + 8*8 + 4], 0x8e00
    shr eax, 16
    mov word ptr [0x2000 + 8*8 + 6], ax
    mov word ptr [0x1ff0], 0x00ff
    mov dword ptr [0x1ff2], 0x2000
    lidt [0x1ff0]
    mov al, 0x36
    out 0x43, al
    mov al, 0x00
    out 0x40, al
    mov al, 0x20
    out 0x40, al
    mov al, 0xfe
    out 0x21, al
    sti
b_idle:
    jmp b_idle
busy_irq:
    mov edx, 0x3c5
b_io:
    mov al, 0x0f
    out dx, al
    in al, dx
    jmp b_io
halt:
    hlt
    jmp halt
fail32:
    mov al, 0xef
    out 0x80, al
    jmp halt

.balign 8
gdt:
    .quad 0
    .word 0xffff, 0x0000
    .byte 0x00, 0x9a, 0xcf, 0x00        # 08h: код, 4 ГБ, 32 бита
    .word 0xffff, 0x0000
    .byte 0x00, 0x92, 0xcf, 0x00        # 10h: данные, 4 ГБ
gdtr:
    .word 23
    .long gdt + 0xf0000

.code16
.section .reset, "ax"
    .byte 0xea                          # дальний переход F000:start
    .word start
    .word 0xf000
