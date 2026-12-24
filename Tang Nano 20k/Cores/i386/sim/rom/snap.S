# Продолжить работу ПК с середины (23.12.2026): заготовка для «снимка» быстрого эмулятора (pc_fast.cpp, snap=).
#
# ЗАЧЕМ. Модель ядра идёт в сто раз медленнее платы, а эмулятор — быстрее. Эмулятор доходит до нужного места, кладёт в файл
# память и состояние устройств, а модель начинает с этой памяти. Но регистры процессора модели снаружи не
# выставить — их после сброса загружает эта маленькая программа, а последней командой IRETD прыгает туда, где эмулятор
# остановился. Лежит она по адресу D000:0000 (там у нашего ПК пусто), данные — с D000:0400, их пишет эмулятор.
.intel_syntax noprefix
.code16
.section .text, "ax"
.globl start
start:
    cli
    mov ax, cs
    mov ds, ax
    mov ss, ax
    mov sp, 0x0FF0
    mov si, 0x0600              # список портов: номер, значение; номер с битом 15 — прочитать; FFFFh — конец
1:  lodsw
    cmp ax, 0xFFFF
    je 3f
    mov dx, ax
    lodsb
    test dh, 0x80
    jnz 2f
    out dx, al
    jmp 1b
2:  and dh, 0x7F
    in al, dx
    jmp 1b
3:  lgdt fword ptr [0x0400]     # своя временная таблица сегментов
    .byte 0x66                  # база таблицы — все 32 бита: без приставки 386 берёт только 24, а у Windows она в верхней памяти
    lidt fword ptr [0x0410]     # (приставка — байтом: слово data32 ассемблер clang молча выбрасывает)
    mov eax, dword ptr [0x0424]         # таблицы страниц. Если программа шла со страницами, дальше каждый адрес — через них;
    mov cr3, eax                        # само это место Windows отображает один к одному (это сверяет эмулятор)
    mov eax, dword ptr [0x0420]
    mov cr0, eax
    .byte 0xEA                  # дальний переход 0008h:pm
    .word pm, 0x0008
pm: mov ax, 0x0010
    mov ds, ax
    mov ss, ax
    mov esp, 0x0440
    .byte 0x66
    lgdt fword ptr [0x0408]     # настоящая таблица; временные сегменты остаются в регистрах
    lldt word ptr [0x0418]
    ltr word ptr [0x041A]
    mov es, word ptr [0x0430]
    mov fs, word ptr [0x0432]
    mov gs, word ptr [0x0434]
    popad                       # EDI ESI EBP (ESP) EBX EDX ECX EAX — с 0440h
    mov ds, word ptr cs:[0x0436]
    iretd                       # EIP CS EFLAGS ESP SS — с 0460h
