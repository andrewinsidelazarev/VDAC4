# Обработчики для случайной проверки процессора (cpu_random.py), кольцо 0, сегмент 16-битный (23.12.2026).
# Отказ (деление на ноль, граница сегмента…) — не ошибка проверки: обработчик записывает регистры, номер и адрес отказа в запись
# текущего опыта и возвращается сразу к началу следующего.
.intel_syntax noprefix
.code16
.set CUR, 0x5000                # сегмент 10h начинается с 100000h; здесь — смещение в нём записи текущего опыта
.set NEXT, 0x5004               # куда идти после отказа (EIP следующего опыта)
.macro noerr n
    .balign 16
    .byte 0x66, 0x6A, 0, 0x66, 0x6A, \n    # push dword 0; push dword n
    jmp common
.endm
.macro witherr n
    .balign 16
    .byte 0x66, 0x6A, \n
    jmp common
.endm
.section .text, "ax"
.globl start
start:
    noerr 0                     # каждая точка входа — по 16 байт: адрес = номер в списке * 16
    noerr 5
    noerr 6
    witherr 11
    witherr 12
    witherr 13
    noerr 1
    .balign 16                  # 70h: таймер
    jmp timer
    .balign 16                  # 80h: INT 30h — ничего не делает
    iretd
    .balign 16                  # 90h: INT 31h — конец проверки
    mov al, 0xAA
    out 0x80, al
1:  jmp 1b
# Таймер. Заодно проверяет, где он прервал программу: сразу после MOV SS или POP SS нельзя (стек ещё наполовину старый).
# Опыт вида ss ставит перед такой точкой приметные байты: 8C D0 8E D0 (mov ax,ss; mov ss,ax) или 16 17 (push ss; pop ss).
.set BADSS, 0x5010              # сколько раз прерывание попало в запретное место
timer:
    push eax
    push ebx
    push bp
    push ds
    mov bp, sp                          # не ESP: стек 16-битный, и старшая половина ESP осталась от прерванной программы
    mov ebx, dword ptr ss:[bp+12]       # адрес возврата: выше лежат DS и BP (по 2 байта), EBX и EAX
    mov ax, word ptr ss:[bp+16]
    mov ds, ax
    cmp ebx, 4
    jb 4f
    cmp dword ptr [ebx-4], 0xD08ED08C
    je 3f
    cmp word ptr [ebx-2], 0x1716
    jne 4f
3:  mov ax, 0x10
    mov ds, ax
    inc dword ptr [BADSS]
4:  mov al, 0x20
    out 0x20, al
    pop ds
    pop bp
    pop ebx
    pop eax
    iretd
    .balign 16
common:
    pushad
    push ds
    push es
    mov bp, sp
    mov ax, 0x10
    mov ds, ax
    mov ebx, dword ptr [CUR]
    mov si, 4
    mov cx, 8
2:  mov eax, dword ptr ss:[bp+si]       # регистры из PUSHAD
    mov dword ptr [ebx], eax
    add ebx, 4
    add si, 4
    loop 2b
    mov eax, dword ptr ss:[bp+36]       # номер отказа
    add eax, 0x10000
    mov dword ptr [ebx+16], eax
    mov eax, dword ptr ss:[bp+40]       # код ошибки
    mov dword ptr [ebx+20], eax
    mov eax, dword ptr ss:[bp+44]       # адрес команды
    mov dword ptr [ebx+24], eax
    mov eax, dword ptr ss:[bp+52]       # флаги
    mov dword ptr [ebx], eax
    mov eax, dword ptr [NEXT]
    mov dword ptr ss:[bp+44], eax
    movzx eax, word ptr [NEXT+4]        # и сегмент кода: отказ мог случиться в подпрограмме другого сегмента
    mov dword ptr ss:[bp+48], eax
    pop es
    pop ds
    popad
    add sp, 8
    iretd
