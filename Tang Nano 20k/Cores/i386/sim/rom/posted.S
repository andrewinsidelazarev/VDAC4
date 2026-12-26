# Проверка очереди записи. Сначала пишем в кэш, затем вытесняем строку
# адресом с тем же индексом, читаем из SDRAM и сверяем с расчётом.
# Оба прохода используют данные с разным выравниванием, вплоть до
# 32-битной операции на стыке страниц. В конце исполняем изменённый код.
.intel_syntax noprefix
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
    .long pm + 0xf0000
    .word 8

.code32
pm:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x7c00
    mov al, 0x31
    out 0x80, al
    mov edi, 0x140000
    mov ecx, 8192
    mov eax, 0x11223344
    rep stosd
    mov edi, 0x140000
    mov ecx, 8192
    repe scasd
    jne fail
    mov al, 0x32
    out 0x80, al
    mov ecx, 2048
    mov edi, 0x140000
    mov ebx, 0x70
update:
    mov dword ptr [edi], 0x12345678
    mov dword ptr [edi+4], 0x12345678
    mov dword ptr [edi+8], 0x12345678
    mov dword ptr [edi+12], 0x12345678
    mov byte ptr [edi+1], 0xaa
    mov word ptr [edi+3], 0xbbcc
    mov dword ptr [edi+6], 0x88776655
    mov dword ptr [edi+11], 0x99887766
    mov byte ptr [edi+15], bl
    # Последнее двойное слово вытесняется сразу. Чтение через порт
    # встроенного таймера и кэш не должны опережать запись на шине.
    mov dword ptr [edi+0x1000c], ebx
    mov dx, 0x50c
    in eax, dx
    mov eax, [edi+12]
    shl eax, 8
    cmp eax, 0x99887700
    jne fail
    cmp byte ptr [edi+15], bl
    jne fail
    add edi, 16
    inc ebx
    loop update
    mov al, 0x33
    out 0x80, al
    mov ecx, 2048
    mov edi, 0x140000
    mov ebx, 0x70
verify:
    cmp dword ptr [edi], 0xcc34aa78
    jne fail
    cmp dword ptr [edi+4], 0x665556bb
    jne fail
    cmp dword ptr [edi+8], 0x66348877
    jne fail
    cmp dword ptr [edi+11], 0x99887766
    jne fail
    cmp byte ptr [edi+15], bl
    jne fail
    cmp dword ptr [edi+0x1000c], ebx
    jne fail
    inc ebx
    add edi, 16
    loop verify
    mov al, 0x34
    out 0x80, al
    # MOV EAX,imm32 / RET, операнд пересекает страницу и две строки кэша.
    mov edi, 0x17fffd
    mov byte ptr [edi], 0xb8
    mov byte ptr [edi+5], 0xc3
    mov ecx, 1024
    mov ebx, 0x84218eca
modify:
    mov dword ptr [edi+1], ebx
    call edi
    cmp eax, ebx
    jne fail
    add ebx, 0x0105090d
    loop modify
    mov al, 0xaa
    out 0x80, al
halt:
    hlt
    jmp halt
fail:
    mov al, 0xef
    out 0x80, al
    jmp halt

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
