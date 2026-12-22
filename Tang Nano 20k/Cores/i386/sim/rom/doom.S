# ПЗУ-секундомер «как в игре» для модели ПК VDAC4 (22.12.2026): сколько тактов уходит на циклы того вида,
# из которых состоит кадр 3D-игры 90-х (Doom): точка стены, точка пола, умножение с фиксированной точкой,
# вызов функции на C, хождение по указателям. Прогон самой игры в модели идёт четверть часа, этот — секунды.
# Код — свой, это не код игры. Условия те же, что у неё: защищённый режим, 32 бита, плоская память, видеопамять
# в режиме «по плоскостям» (Mode X). Отметки в порту 80h — как в speed.S: номер опыта и номер + 80h в конце.
# Запуск: python sim/run_model.py --rom doom
.intel_syntax noprefix
.set TEX,   0x40000         # текстуры
.set CMAP,  0x60000         # таблица яркости, 256 байт, адрес кратен 256
.set HEAP,  0x100000        # «куча»: цепочка указателей
.set VRAM,  0xA0000
.set RAMBUF,0x70000         # тот же рисунок — в обычную память, для сравнения

.macro mark v
    mov al, \v
    out 0x80, al
.endm

.code16
.section .text, "ax"
.globl start
start:
    cli
    cld
    in al, 0x92
    or al, 2
    out 0x92, al
    mov ax, cs
    mov ds, ax
    lgdt [gdtr]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    .byte 0x66, 0xea
    .long pm32 + 0xf0000
    .word 8

.code32
pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x7c00
    # опыты копируем в обычную память: 10000h
    mov esi, offset body + 0xf0000
    mov edi, 0x10000
    mov ecx, offset body_end
    sub ecx, offset body
    rep movsb
    # VGA: 256 цветов, четыре плоскости (как Mode X)
    mov dx, 0x3c4
    mov ax, 0x0604
    out dx, ax
    mov dx, 0x3ce
    mov ax, 0x4005
    out dx, ax
    mov ax, 0x0506
    out dx, ax
    mov ax, 0x0003
    out dx, ax
    mov ax, 0x0001
    out dx, ax
    mov ax, 0xff08
    out dx, ax
    mov dx, 0x3c4
    mov ax, 0x0102
    out dx, ax
    # текстуры и таблица яркости: номер байта; цепочка указателей с большим шагом по 512 КБ
    mov edi, TEX
    mov ecx, 0x8000/4
    mov eax, 0x03020100
    rep stosd
    mov edi, CMAP
    xor eax, eax
c_l:
    mov [edi+eax], al
    inc eax
    cmp eax, 256
    jb c_l
    xor eax, eax
h_l:
    lea ebx, [eax+0x5a4c]
    and ebx, 0x7fffc
    lea edx, [ebx+HEAP]
    mov [eax+HEAP], edx
    mov eax, ebx
    dec dword ptr [0x500]
    cmp ebx, 0
    jne h_l
    mov eax, 0x10000
    jmp eax

.balign 16, 0x90
body:
# 61 пустой цикл
    mark 0x61
    mov ecx, 2000
    .balign 16, 0x90
1:  dec ecx
    jnz 1b
    mark 0xe1
# 62 стена: колонка из 64 точек в видеопамять, 32 колонки
    mark 0x62
    xor edi, edi
2:  push edi
    mov esi, edi
    shl esi, 7
    add esi, TEX
    add edi, VRAM
    mov ecx, 64
    mov ebp, 0x01234567
    mov edx, 0x02345678
    mov eax, CMAP
    call column
    pop edi
    inc edi
    cmp edi, 32
    jb 2b
    mark 0xe2
# 63 то же, но рисуем в обычную память
    mark 0x63
    xor edi, edi
3:  push edi
    mov esi, edi
    shl esi, 7
    add esi, TEX
    add edi, RAMBUF
    mov ecx, 64
    mov ebp, 0x01234567
    mov edx, 0x02345678
    mov eax, CMAP
    call column
    pop edi
    inc edi
    cmp edi, 32
    jb 3b
    mark 0xe3
# 64 пол: 2048 точек подряд
    mark 0x64
    mov edi, VRAM
    mov esi, TEX
    mov ebp, 0x12345678
    mov edx, 0x00890123
    mov eax, CMAP
    mov ebx, 2048
    .balign 16, 0x90
4:  shld ecx, ebp, 22
    shld ecx, ebp, 6
    and ecx, 0x0fff
    add ebp, edx
    mov al, [esi+ecx]
    mov al, [eax]
    mov [edi], al
    inc edi
    dec ebx
    jnz 4b
    mark 0xe4
# 65 умножение с фиксированной точкой: два числа из памяти, 64 бита, сдвиг, запись
    mark 0x65
    mov ecx, 1000
    mov dword ptr [0x600], 0x00018000
    mov dword ptr [0x604], 0x00024000
    .balign 16, 0x90
5:  mov eax, [0x600]
    imul dword ptr [0x604]
    shrd eax, edx, 16
    mov [0x608], eax
    dec ecx
    jnz 5b
    mark 0xe5
# 66 деление 64 на 32
    mark 0x66
    mov ecx, 500
    .balign 16, 0x90
6:  mov eax, 0x12345678
    cdq
    idiv dword ptr [0x604]
    dec ecx
    jnz 6b
    mark 0xe6
# 67 вызов функции, как её собирает компилятор C: шесть регистров в стек, место под переменные, работа, назад
    mark 0x67
    mov ecx, 500
    .balign 16, 0x90
7:  call cfunc
    dec ecx
    jnz 7b
    mark 0xe7
# 68 хождение по указателям мимо кэша: каждый следующий адрес далеко от прошлого
    mark 0x68
    mov ecx, 1000
    mov esi, HEAP
    .balign 16, 0x90
8:  mov esi, [esi]
    dec ecx
    jnz 8b
    mark 0xe8
# 69 разбор структуры: шесть полей подряд из новой строки памяти, две записи
    mark 0x69
    mov ecx, 500
    mov esi, HEAP
    .balign 16, 0x90
9:  mov eax, [esi+4]
    mov ebx, [esi+8]
    add eax, [esi+12]
    cmp ebx, [esi+16]
    mov [esi+20], eax
    mov [esi+24], ebx
    mov edx, [esi+28]
    mov esi, [esi]
    dec ecx
    jnz 9b
    mark 0xe9
    mark 0x7f
stop:
    hlt
    jmp stop

.balign 16, 0x90
column:
1:  mov ebx, ebp
    add ebp, edx
    shr ebx, 25
    mov al, [esi+ebx]
    mov al, [eax]
    mov [edi], al
    add edi, 80
    dec ecx
    jnz 1b
    ret
.balign 16, 0x90
cfunc:
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push ebp
    mov ebp, esp
    sub esp, 24
    mov eax, [0x600]
    mov [ebp-4], eax
    mov ebx, [0x604]
    mov [ebp-8], ebx
    cmp eax, ebx
    jge 1f
    mov eax, [ebp-4]
    add eax, [ebp-8]
    mov [0x60c], eax
1:  mov esp, ebp
    pop ebp
    pop edi
    pop esi
    pop edx
    pop ecx
    pop ebx
    ret
body_end:

.balign 8
gdt:
    .quad 0
    .word 0xffff, 0
    .byte 0, 0x9a, 0xcf, 0
    .word 0xffff, 0
    .byte 0, 0x92, 0xcf, 0
gdtr:
    .word 23
    .long gdt + 0xf0000

.code16
.section .reset, "ax"
    .byte 0xea
    .word start
    .word 0xf000
