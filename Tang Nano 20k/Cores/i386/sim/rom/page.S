# ПЗУ проверки «отказ страницы посреди команды» для модели ПК VDAC4 (23.12.2026).
#
# ЗАЧЕМ. Windows 95 держит в памяти не всё: обратилась программа к странице, которой нет, — процессор даёт отказ 14,
# Windows подставляет страницу, и команда выполняется ЕЩЁ РАЗ. Чтобы это было незаметно, процессор обязан к моменту
# отказа оставить регистры такими, чтобы повтор дал верный итог. Так нашлась ошибка z386: после отказа посреди
# REP MOVSD копирование продолжалось с верного места приёмника, но с начала источника.
#
# КАК ПРОВЕРЯЕТСЯ. Эталон не нужен: каждая команда сначала исполняется, когда все страницы на месте, и её итог
# (регистры, флаги, память) запоминается. Потом она же — при отсутствующих страницах, во всех сочетаниях; обработчик
# отказа 14 возвращает страницу и повторяет команду. Итог обязан совпасть до байта.
#
# ОКНА ПАМЯТИ, каждое — две соседние страницы, команда работает у границы между ними:
#   40000h источник (ESI, EBX, EBP)   50000h приёмник (EDI)   60000h стек (ESP)   70000h код
# Маска: бит 0, 1 — нет страницы источника (нижней, верхней); 2, 3 — приёмника; 4, 5 — стека; 6, 7 — кода.
# Команды идут в кольце 3 (как программы Windows), обработчики — в кольце 0 со своим стеком.
#
# ПЕЧАТЬ: порт 402h, строка «E tt mm ss nn стало надо»: номер команды, маска, сдвиг кода, что не совпало (0…7 — EAX…EDI, 8 — ESP,
# 9 — флаги, A — память, F — отказ, которого быть не должно). Порт 80h: номер команды по ходу, AAh — всё верно,
# EEh — есть ошибки. Запуск: python sim/run_model.py --rom page   (в эмуляторе: sim/pc_fast.cpp, bios=page.bin)
.intel_syntax noprefix
.set PDIR,  0x10000
.set PTAB,  0x11000
.set IDT,   0x12000
.set TSS,   0x12800
.set GDTR3, 0x12a00
.set VARS,  0x13000
.set v_test, VARS+0
.set v_mask, VARS+4
.set v_bad,  VARS+8
.set v_shift,VARS+12
.set v_pass, VARS+16
.set v_got,  VARS+20
.set v_want, VARS+24
.set v_res,  VARS+0x40          # итог: EDI ESI EBP (ESP ядра) EBX EDX ECX EAX, EIP CS EFLAGS ESP SS
.set v_ref,  VARS+0x80
.set REFMEM, 0x14000            # эталон памяти: три окна по 128 байт
.set KSTACK, 0x1f000
.set DWIN,  0x40000
.set EWIN,  0x50000
.set SWIN,  0x60000
.set CWIN,  0x70000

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
    mov esp, KSTACK
    # таблицы страниц: первые 4 МБ — как есть; программе доступны только окна, поэтому сбившееся копирование ловится сразу
    mov edi, PDIR
    mov ecx, 1024
    xor eax, eax
    rep stosd
    mov dword ptr [PDIR], PTAB + 7
    mov edi, PTAB
    mov eax, 3
    mov ecx, 1024
p_t:
    stosd
    add eax, 0x1000
    loop p_t
    # таблица прерываний: все отказы — в bad_fault, 14 — в page_fault, 30h — конец команды (разрешён кольцу 3)
    mov edi, IDT
    mov ecx, 0x40
i_t:
    mov eax, offset bad_fault + 0xf0000
    call gate
    loop i_t
    mov edi, IDT + 14*8
    mov eax, offset page_fault + 0xf0000
    call gate
    mov edi, IDT + 0x30*8
    mov eax, offset test_end + 0xf0000
    call gate
    mov byte ptr [IDT + 0x30*8 + 5], 0xee
    mov word ptr [GDTR3], 0x40*8-1
    mov dword ptr [GDTR3+2], IDT
    lidt [GDTR3]
    # TSS: только стек кольца 0
    mov edi, TSS
    mov ecx, 32
    xor eax, eax
    rep stosd
    mov dword ptr [TSS+4], KSTACK
    mov word ptr [TSS+8], 0x10
    mov ax, 0x30
    ltr ax
    mov eax, PDIR
    mov cr3, eax
    mov eax, cr0
    or eax, 0x80000000
    mov cr0, eax
    jmp pg_on
pg_on:
    mov dword ptr [v_bad], 0
    mov dword ptr [v_test], 0
    mov dword ptr [v_pass], 0

next_test:
    mov eax, [v_test]
    lea edx, [eax+1]
    mov al, dl
    out 0x80, al
    mov dword ptr [v_mask], 0
    mov dword ptr [v_shift], 0
next_mask:
    mov eax, 7                          # все страницы на месте
    call pages
    call fill
    call put_code
    mov eax, [v_mask]
    call hide
    # регистры и вход в кольцо 3
    mov esp, KSTACK
    mov eax, [v_test]
    lea eax, [eax+eax*2]
    lea ebp, [eax*8 + tests + 0xf0000]  # описание команды: 24 байта
    mov bl, cs:[ebp+1]                  # признаки
    mov ecx, 0x2b                       # SS кольца 3
    mov eax, SWIN + 0x1000
    test bl, 8
    jz f_5
    mov cl, 0x53                        # стек в 16 битах; в старшей половине ESP — мусор, он обязан уцелеть
    mov eax, 0x7e7e1000
f_5:
    test bl, 16
    jz f_6
    push 0                              # режим V86: GS, FS, DS, ES лежат в кадре
    push 0
    push DWIN >> 4
    push EWIN >> 4
    mov ecx, SWIN >> 4
    mov eax, 0x1000
f_6:
    push ecx
    movsx edx, byte ptr cs:[ebp+2]      # сдвиг ESP от границы
    add eax, edx
    push eax
    mov eax, 0x3202                     # IF=1, IOPL=3
    sub eax, 0x200                      # прерывания не нужны
    test bl, 2
    jz f_1
    or eax, 0x400                       # DF = 1
f_1:
    test bl, 16
    jz f_7
    or eax, 0x20000                     # VM = 1
f_7:
    push eax
    mov eax, CWIN + 0x1000
    push 0x1b
    test bl, 16
    jz f_8
    mov dword ptr [esp], CWIN >> 4
    mov eax, 0x1000
f_8:
    test bl, 4
    jz f_4
    mov dword ptr [esp], 0x4b           # сегмент кода в 16 битах, как у программ Windows 3.x
    mov eax, 0x1000
f_4:
    mov edx, [v_shift]
    test edx, edx
    jnz f_2
    mov edx, 0x800                      # обычно код далеко от границы страницы
f_2:
    sub eax, edx
    push eax
    movzx ecx, byte ptr cs:[ebp+3]
    mov esi, DWIN + 0x1000
    movsx edx, byte ptr cs:[ebp+4]
    add esi, edx
    mov edi, EWIN + 0x1000
    movsx edx, byte ptr cs:[ebp+5]
    add edi, edx
    mov dx, 0x23
    mov ds, dx
    mov es, dx
    mov fs, dx
    mov gs, dx
    test bl, 1
    jz f_3
    # адреса в 16 битах: сегменты с базами окон, в старших половинах регистров — мусор, он обязан уцелеть
    and esi, 0xffff
    and edi, 0xffff
    or esi, 0x5a5a0000
    or edi, 0xa5a50000
    or ecx, 0x3c3c0000
    mov dx, 0x3b
    mov ds, dx
    mov dx, 0x43
    mov es, dx
f_3:
    mov ebx, esi
    mov eax, 0x81c3a5f7
    mov edx, 0x1234fedc
    mov ebp, DWIN + 0x1000 + 0x10
    iretd

test_end:                               # INT 30h: программа кольца 3 отработала
    pushad
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    cld
    mov esi, esp
    mov edi, v_res
    mov ecx, 13
    rep movsd
    mov esp, KSTACK
    mov eax, 7
    call pages
    mov dword ptr [v_res+12], 0         # ESP внутри PUSHAD и EIP не сравниваем
    mov dword ptr [v_res+32], 0
    # Проход «код»: отказ бывает и на самой INT 30h, и тогда в её кадре законно стоит RF. В проходе «данные» между
    # отказом и INT 30h прошла проверяемая команда, и RF обязан быть снят.
    cmp dword ptr [v_pass], 0
    je t_rf
    and dword ptr [v_res+40], 0xfffeffff
t_rf:
    # Возврат IRETD в программу с 16-битным стеком ставит только SP: старшая половина ESP остаётся от ядра (так и у
    # настоящего 386), поэтому после отказа она другая.
    mov edx, [v_test]
    lea edx, [edx+edx*2]
    test byte ptr cs:[edx*8 + tests + 0xf0000 + 1], 8
    jz t_sp
    and dword ptr [v_res+44], 0xffff
t_sp:
    cmp dword ptr [v_mask], 0
    jne compare
    mov esi, v_res
    mov edi, v_ref
    mov ecx, 13
    rep movsd
    mov edi, REFMEM
    mov esi, DWIN + 0xfc0
    call win_copy
    mov esi, EWIN + 0xfc0
    call win_copy
    mov esi, SWIN + 0xfc0
    call win_copy
    jmp go_on
win_copy:
    mov ecx, 32
    rep movsd
    ret

compare:
    mov esi, v_res
    mov edi, v_ref
    mov ecx, 13
    xor ebx, ebx
c_r:
    mov eax, [esi+ebx*4]
    cmp eax, [edi+ebx*4]
    je c_n
    mov [v_got], eax
    mov eax, [edi+ebx*4]
    mov [v_want], eax
    movzx eax, byte ptr cs:[ebx + reg_no + 0xf0000]
    call report
c_n:
    inc ebx
    loop c_r
    mov edi, REFMEM
    mov esi, DWIN + 0xfc0
    call win_cmp
    mov esi, EWIN + 0xfc0
    call win_cmp
    mov esi, SWIN + 0xfc0
    call win_cmp
    jmp go_on
# Память ниже ESP — ничья: туда пишет и сам процессор при повторе, поэтому в окне стека сверяем от итогового ESP.
win_cmp:
    mov ecx, 32
w_c:
    mov eax, [esi]
    cmp eax, [edi]
    je w_n
    mov eax, esi
    and eax, 0xf0000
    cmp eax, SWIN
    jne w_b
    mov eax, [v_ref+44]
    and eax, 0xffff                     # стек лежит в начале своих 64 КБ, старшая половина — мусор или 6
    or eax, SWIN
    cmp esi, eax
    jb w_n
w_b:
    push ecx
    mov eax, [esi]
    mov [v_got], eax
    mov eax, [edi]
    mov [v_want], eax
    mov eax, 0x0a
    call report
    pop ecx
    lea edi, [edi+ecx*4]                # один раз на окно хватит
    ret
w_n:
    add esi, 4
    add edi, 4
    loop w_c
    ret

go_on:
    # Проход первый (v_pass = 0): маски 0…63 — страницы данных и стека. Проход второй: маска 0, затем код у границы
    # страниц, сдвиг 1…7 байт: нет верхней (80h) или обеих (C0h). Код отдельно, чтобы зависание не спрятало остальное.
    mov eax, [v_mask]
    cmp dword ptr [v_pass], 0
    jne g_code
    inc eax
    cmp eax, 64
    jb g_set
    jmp g_next
g_code:
    cmp eax, 0x80
    mov eax, 0xc0
    je g_set
    inc dword ptr [v_shift]
    mov eax, 0x80
    cmp dword ptr [v_shift], 8
    jb g_set
g_next:
    inc dword ptr [v_test]
    mov eax, [v_test]
    lea eax, [eax+eax*2]
    lea eax, [eax*8 + tests]
    cmp eax, offset tests_end
    jb next_test
    mov dword ptr [v_test], 0
    inc dword ptr [v_pass]
    cmp dword ptr [v_pass], 2
    jb next_test
    mov al, 0xaa
    cmp dword ptr [v_bad], 0
    je fin
    mov al, 0xee
fin:
    out 0x80, al
f_h:
    jmp f_h
g_set:
    mov [v_mask], eax
    jmp next_mask

# Отказ 14: страница из наших окон — вернуть и повторить команду; иначе ошибка.
page_fault:
    push eax
    push ebx
    push ds
    mov bx, 0x10
    mov ds, bx
    mov eax, cr2
    mov ebx, eax
    shr ebx, 12
    cmp ebx, 0x40
    jb pf_bad
    cmp ebx, 0x72
    jae pf_bad
    test dword ptr [PTAB+ebx*4], 1
    jnz pf_bad
    or dword ptr [PTAB+ebx*4], 1
    mov eax, cr3
    mov cr3, eax
    pop ds
    pop ebx
    pop eax
    add esp, 4
    iretd
pf_bad:
bad_fault:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    cld
    mov eax, 0x0f
    call report
    mov esp, KSTACK
    jmp go_on

gate:                                   # EDI — место, EAX — адрес обработчика; EDI сдвигается на 8
    mov [edi], ax
    mov word ptr [edi+2], 8
    mov word ptr [edi+4], 0x8e00
    shr eax, 16
    mov [edi+6], ax
    add edi, 8
    ret
pages:                                  # всем страницам окон — признаки AL (7 — есть, 6 — нет)
    mov edx, 0x40
p_1:
    and dword ptr [PTAB+edx*4], 0xfffff000
    or dword ptr [PTAB+edx*4], eax
    and dword ptr [PTAB+edx*4+4], 0xfffff000
    or dword ptr [PTAB+edx*4+4], eax
    add edx, 0x10
    cmp edx, 0x80
    jb p_1
    mov edx, cr3
    mov cr3, edx
    ret
hide:                                   # AL — маска: убрать страницы
    mov edx, 0x40
h_1:
    shr eax, 1
    jnc h_2
    and dword ptr [PTAB+edx*4], 0xfffffffe
h_2:
    shr eax, 1
    jnc h_3
    and dword ptr [PTAB+edx*4+4], 0xfffffffe
h_3:
    add edx, 0x10
    cmp edx, 0x80
    jb h_1
    mov edx, cr3
    mov cr3, edx
    ret
fill:                                   # узор в трёх окнах: 128 байт у границы
    mov edx, DWIN + 0xfc0
    mov eax, 0x9e3779b1
l_1:
    mov ecx, 32
l_2:
    mov [edx+ecx*4-4], eax
    rol eax, 5
    add eax, 0x3c6ef372
    loop l_2
    add edx, 0x10000
    cmp edx, 0x70000
    jb l_1
    ret
put_code:                               # команда — в окно кода
    mov eax, [v_test]
    lea eax, [eax+eax*2]
    lea esi, [eax*8 + tests + 0xf0000 + 8]
    mov edi, CWIN + 0x1000
    mov edx, [v_shift]
    test edx, edx
    jnz u_1
    mov edx, 0x800
u_1:
    sub edi, edx
    mov ecx, 16
u_2:
    mov al, cs:[esi]
    mov [edi], al
    inc esi
    inc edi
    loop u_2
    ret
report:                                 # строка «E tt mm nn», AL — что не совпало
    pushad
    inc dword ptr [v_bad]
    mov ebx, eax
    mov dx, 0x402
    mov al, 'E'
    out dx, al
    mov eax, [v_test]
    inc eax
    call hex
    mov eax, [v_mask]
    call hex
    mov eax, [v_shift]
    call hex
    mov eax, ebx
    call hex
    mov ebx, [v_got]
    call hex32
    mov ebx, [v_want]
    call hex32
    mov al, 10
    out dx, al
    popad
    ret
hex32:                                  # EBX — слово
    mov al, ' '
    out dx, al
    mov esi, 8
h_8:
    rol ebx, 4
    mov al, bl
    and al, 15
    call hex1
    dec esi
    jnz h_8
    ret
hex:
    mov ecx, eax
    mov al, ' '
    out dx, al
    mov al, cl
    shr al, 4
    call hex1
    mov al, cl
    and al, 15
hex1:
    add al, '0'
    cmp al, '9'
    jbe x_1
    add al, 7
x_1:
    out dx, al
    ret
reg_no:
    .byte 7, 6, 5, 0x0f, 3, 2, 1, 0, 0x0f, 0x0e, 9, 8, 0x0d

# Описания команд, по 24 байта: номер; признаки (1 — адреса в 16 битах, 2 — DF = 1, 4 — код в 16 битах,
# 8 — стек в 16 битах, 16 — режим V86, как у окна DOS); сдвиг ESP, ECX, сдвиг ESI,
# сдвиг EDI от границы; 2 байта пусто; сама команда (до 14 байт) и INT 30h.
.macro cm n, flags, sp, count, src, dst
    .byte \n, \flags, \sp, \count, \src, \dst, 0, 0
9:
.endm
.macro ce
    int 0x30
    .fill 16 - (. - 9b), 1, 0x90
.endm
.balign 8
tests:
    cm 1, 0, 0, 24, -40, -20;  rep movsd; ce
    cm 2, 0, 0, 30, -20, -40;  rep movsw; ce
    cm 3, 0, 0, 50, -20, -30;  rep movsb; ce
    cm 4, 0, 0, 20, -37, -21;  rep movsd; ce
    cm 5, 0, 0, 20, -40, -40;  rep movsd; ce
    cm 6, 2, 0, 24, 40, 20;  rep movsd; ce
    cm 7, 2, 0, 50, 20, 30;  rep movsb; ce
    cm 8, 2, 0, 30, 18, 34;  rep movsw; ce
    cm 9, 1, 0, 24, -40, -20;  .byte 0x67; rep movsd; ce
    cm 10, 1, 0, 50, -20, -30;  .byte 0x67; rep movsb; ce
    cm 11, 1, 0, 20, -36, -36;  .byte 0x67; rep movsd; ce
    cm 12, 3, 0, 24, 40, 20;  .byte 0x67; rep movsd; ce
    cm 13, 0, 0, 24, 0, -40;  rep stosd; ce
    cm 14, 0, 0, 50, 0, -30;  rep stosb; ce
    cm 15, 1, 0, 24, 0, -38;  .byte 0x67; rep stosd; ce
    cm 16, 0, 0, 20, -40, 0;  rep lodsd; ce
    cm 17, 1, 0, 40, -20, 0;  .byte 0x67; rep lodsb; ce
    cm 18, 0, 0, 40, -20, -20;  repne cmpsb; ce
    cm 19, 0, 0, 24, -40, -20;  repne cmpsd; ce
    cm 20, 0, 0, 24, 0, -40;  repne scasd; ce
    cm 21, 0, 0, 40, 0, -20;  repne scasb; ce
    cm 22, 1, 0, 40, -20, -20;  .byte 0x67; repne cmpsb; ce
    cm 23, 0, 0, 1, -4, -2;  movsd; ce
    cm 24, 0, 0, 1, -2, -4;  movsd; ce
    cm 25, 0, 0, 1, -1, -1;  movsw; ce
    cm 26, 0, 0, 1, -2, -2;  stosd; lodsd; scasd; ce
    cm 27, 0, 0, 5, -2, -2;  mov eax, [ebx]; mov [edi], ebp; ce
    cm 28, 0, 0, 5, -2, -2;  add [ebx], eax; adc [edi], edx; ce
    cm 29, 0, 0, 5, -1, -3;  xchg [ebx], eax; xchg [edi], dx; ce
    cm 30, 0, 0, 5, -3, -1;  inc dword ptr [ebx]; neg word ptr [edi]; not dword ptr [ebx]; ce
    cm 31, 0, 0, 5, -2, -2;  shl dword ptr [ebx], 3; rcr dword ptr [edi], cl; ce
    cm 32, 0, 0, 5, -2, -2;  shld [ebx], eax, 7; shrd [edi], edx, cl; ce
    cm 33, 0, 0, 5, -2, -8;  bts [ebx], ecx; btc [edi], ecx; ce
    cm 34, 0, 0, 70, -8, -8;  bts [ebx], ecx; btr [edi], ecx; ce
    cm 35, 0, 0, 5, -1, -1;  movzx eax, word ptr [ebx]; movsx edx, word ptr [edi]; ce
    cm 36, 0, 0, 5, -2, -2;  imul eax, [ebx]; imul edx, [edi], 77; ce
    cm 37, 0, 0, 5, -2, -2;  mul dword ptr [ebx]; ce
    cm 38, 0, 0, 5, -3, -3;  bsf eax, [ebx]; bsr edx, [edi]; ce
    cm 39, 0, 4, 5, -2, -2;  push eax; push edx; push esi; ce
    cm 40, 0, 2, 5, -2, -2;  push eax; push dword ptr [ebx]; ce
    cm 41, 0, -4, 5, -2, -2;  pop eax; pop dword ptr [ebx]; ce
    cm 42, 0, -2, 5, -2, -2;  pop dword ptr [edi]; pop edx; ce
    cm 43, 0, 16, 5, -2, -2;  pushad; ce
    cm 44, 0, 14, 5, -2, -2;  pushad; ce
    cm 45, 0, -16, 5, -2, -2;  popad; ce
    cm 46, 0, -14, 5, -2, -2;  popad; ce
    cm 47, 0, 2, 5, -2, -2;  pushfd; popfd; ce
    cm 48, 0, 2, 5, -2, -2;  enter 24, 0; leave; ce
    cm 49, 0, 8, 5, -2, -2;  enter 8, 3; ce
    cm 50, 0, -8, 5, -2, -2;  push dword ptr [esp+6]; pop dword ptr [esp+10]; ce
    cm 51, 0, 2, 5, -2, -2;  .byte 0xe8, 0, 0, 0, 0; ce
    cm 52, 0, 2, 5, -2, -2;  push ds; pop es; push 0x77; ce
    cm 53, 0, -2, 5, -2, -2;  mov ebp, esp; leave; ce
    cm 54, 0, 6, 5, -2, -2;  pushaw; popaw; ce
    cm 55, 0, 4, 5, -6, -6;  push ds; push dword ptr [ebx]; mov [esp], ds; lss esp, [esp]; nop; ce
    cm 56, 0, 0, 5, -2, -2;  cmp [ebx], eax; sbb eax, [edi]; setc byte ptr [edi+1]; ce
    cm 57, 0, 0, 5, -2, -2;  mov word ptr [ebx], fs; mov [edi], gs; ce
    cm 58, 0, 0, 5, -3, -2;  sgdt [ebx]; mov byte ptr [edi+2], 5; ce
    cm 59, 5, 0, 24, -40, -20;  .byte 0xf3, 0x66, 0xa5; ce
    cm 60, 5, 0, 30, -40, -20;  .byte 0xf3, 0xa5; ce
    cm 61, 5, 0, 50, -20, -30;  .byte 0xf3, 0xa4; ce
    cm 62, 5, 0, 24, 0, -40;  .byte 0xf3, 0x66, 0xab; ce
    cm 63, 7, 0, 24, 40, 20;  .byte 0xf3, 0x66, 0xa5; ce
    cm 64, 4, 0, 24, -40, -20;  .byte 0xf3, 0x66, 0x67, 0xa5; ce
    cm 65, 5, 2, 5, -2, -2;  .byte 0x66, 0x50, 0x52, 0x8b, 0x07, 0x89, 0x05; ce
# То же в 32 битах с возвратами, затем 16-битный стек (13) и режим V86 (17)
    cm 66, 0, 2, 5, -2, -2;  push cs; .byte 0xe8, 2, 0, 0, 0, 0xeb, 1, 0xcb; ce
    cm 67, 0, 2, 5, -2, -2;  pushfd; push cs; .byte 0xe8, 2, 0, 0, 0, 0xeb, 1, 0xcf; ce
    cm 68, 0, 4, 5, -2, -2;  .byte 0xe8, 2, 0, 0, 0, 0xeb, 3, 0xc2, 8, 0; ce
    cm 69, 13, 2, 5, -2, -2;  .code16; push ax; push edx; push word ptr [bx]; .code32; ce
    cm 70, 13, 2, 5, -1, -1;  .code16; push dword ptr [bx]; push cx; .code32; ce
    cm 71, 13, -2, 5, -2, -2;  .code16; pop ax; pop dword ptr [bx]; pop edx; .code32; ce
    cm 72, 13, -3, 5, -1, -1;  .code16; pop word ptr [di]; pop esi; .code32; ce
    cm 73, 13, 6, 5, -2, -2;  .code16; pushaw; .code32; ce
    cm 74, 13, 18, 5, -2, -2;  .code16; pushad; .code32; ce
    cm 75, 13, -6, 5, -2, -2;  .code16; popaw; .code32; ce
    cm 76, 13, -18, 5, -2, -2;  .code16; popad; .code32; ce
    cm 77, 13, 2, 5, -2, -2;  .code16; .byte 0xe8, 2, 0, 0xeb, 1, 0xc3; .code32; ce
    cm 78, 13, 2, 5, -2, -2;  .code16; push cs; .byte 0xe8, 2, 0, 0xeb, 1, 0xcb; .code32; ce
    cm 79, 13, 4, 5, -2, -2;  .code16; pushf; push cs; .byte 0xe8, 2, 0, 0xeb, 1, 0xcf; .code32; ce
    cm 80, 13, 4, 5, -2, -2;  .code16; .byte 0xe8, 2, 0, 0xeb, 3, 0xc2, 6, 0; .code32; ce
    cm 81, 13, 4, 5, -2, -2;  .code16; enter 8, 0; leave; .code32; ce
    cm 82, 13, 4, 5, -2, -2;  .code16; enter 6, 2; .code32; ce
    cm 83, 13, 2, 5, -2, -2;  .code16; push ds; pop es; pushfd; popfd; .code32; ce
    cm 84, 13, 0, 30, -40, -20;  .code16; rep movsw; .code32; ce
    cm 85, 13, 0, 24, -20, -40;  .code16; rep movsd; .code32; ce
    cm 86, 13, 0, 50, 0, -30;  .code16; rep stosb; .code32; ce
    cm 87, 13, 0, 40, -20, -20;  .code16; repne cmpsb; .code32; ce
    cm 88, 13, 0, 5, -1, -3;  .code16; mov ax, [bx]; add [di], edx; xchg [bx], cx; .code32; ce
    cm 89, 13, 0, 5, -2, -1;  .code16; mov dword ptr [di], 0x12345678; inc word ptr [bx]; .code32; ce
    cm 90, 17, 2, 5, -2, -2;  .code16; push ax; push edx; push word ptr [bx]; .code32; ce
    cm 91, 17, 2, 5, -1, -1;  .code16; push dword ptr [bx]; push cx; .code32; ce
    cm 92, 17, -2, 5, -2, -2;  .code16; pop ax; pop dword ptr [bx]; pop edx; .code32; ce
    cm 93, 17, -3, 5, -1, -1;  .code16; pop word ptr [di]; pop esi; .code32; ce
    cm 94, 17, 6, 5, -2, -2;  .code16; pushaw; .code32; ce
    cm 95, 17, 18, 5, -2, -2;  .code16; pushad; .code32; ce
    cm 96, 17, -6, 5, -2, -2;  .code16; popaw; .code32; ce
    cm 97, 17, -18, 5, -2, -2;  .code16; popad; .code32; ce
    cm 98, 17, 2, 5, -2, -2;  .code16; .byte 0xe8, 2, 0, 0xeb, 1, 0xc3; .code32; ce
    cm 99, 17, 2, 5, -2, -2;  .code16; push cs; .byte 0xe8, 2, 0, 0xeb, 1, 0xcb; .code32; ce
    cm 100, 17, 4, 5, -2, -2;  .code16; pushf; push cs; .byte 0xe8, 2, 0, 0xeb, 1, 0xcf; .code32; ce
    cm 101, 17, 4, 5, -2, -2;  .code16; .byte 0xe8, 2, 0, 0xeb, 3, 0xc2, 6, 0; .code32; ce
    cm 102, 17, 4, 5, -2, -2;  .code16; enter 8, 0; leave; .code32; ce
    cm 103, 17, 4, 5, -2, -2;  .code16; enter 6, 2; .code32; ce
    cm 104, 17, 2, 5, -2, -2;  .code16; push ds; pop es; pushfd; popfd; .code32; ce
    cm 105, 17, 0, 30, -40, -20;  .code16; rep movsw; .code32; ce
    cm 106, 17, 0, 24, -20, -40;  .code16; rep movsd; .code32; ce
    cm 107, 17, 0, 50, 0, -30;  .code16; rep stosb; .code32; ce
    cm 108, 17, 0, 40, -20, -20;  .code16; repne cmpsb; .code32; ce
    cm 109, 17, 0, 5, -1, -3;  .code16; mov ax, [bx]; add [di], edx; xchg [bx], cx; .code32; ce
    cm 110, 17, 0, 5, -2, -1;  .code16; mov dword ptr [di], 0x12345678; inc word ptr [bx]; .code32; ce
tests_end:

.balign 8
gdt:
    .quad 0
    .word 0xffff, 0x0000
    .byte 0x00, 0x9a, 0xcf, 0x00        # 08h: код ядра, 4 ГБ
    .word 0xffff, 0x0000
    .byte 0x00, 0x92, 0xcf, 0x00        # 10h: данные ядра
    .word 0xffff, 0x0000
    .byte 0x00, 0xfa, 0xcf, 0x00        # 18h: код кольца 3
    .word 0xffff, 0x0000
    .byte 0x00, 0xf2, 0xcf, 0x00        # 20h: данные кольца 3
    .word 0xffff, 0x0000
    .byte 0x00, 0xf2, 0xcf, 0x00        # 28h: стек кольца 3
    .word 0x67, TSS & 0xffff
    .byte TSS >> 16, 0x89, 0x00, 0x00   # 30h: TSS
    .word 0xffff, 0x0000
    .byte DWIN >> 16, 0xf2, 0x40, 0x00  # 38h: окно источника, 64 КБ
    .word 0xffff, 0x0000
    .byte EWIN >> 16, 0xf2, 0x40, 0x00  # 40h: окно приёмника
    .word 0xffff, 0x0000
    .byte CWIN >> 16, 0xfa, 0x00, 0x00  # 48h: код кольца 3, 16 бит
    .word 0xffff, 0x0000
    .byte SWIN >> 16, 0xf2, 0x00, 0x00  # 50h: стек кольца 3, 16 бит
gdtr:
    .word 11*8-1
    .long gdt + 0xf0000

.code16
.section .reset, "ax"
    .byte 0xea
    .word start
    .word 0xf000
