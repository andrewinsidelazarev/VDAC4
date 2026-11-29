; ROOMTEST input: 16 key bits, little endian, and one reserved byte.
ReadInput:
        ld hl,0
        ld bc,#FDFE                  ; A S D F G
        in a,(c)
        cpl
        bit 0,a
        jr z,.a
        set 0,l
.a:     bit 1,a
        jr z,.s
        set 3,l
.s:     bit 2,a
        jr z,.d
        set 1,l
.d:     bit 3,a
        jr z,.f
        set 3,h                      ; F = SSAA
.f:     ld bc,#FBFE                  ; Q W E R T
        in a,(c)
        cpl
        bit 1,a
        jr z,.w
        set 2,l
.w:     bit 2,a
        jr z,.e
        set 7,l                      ; E = orbit
.e:     bit 3,a
        jr z,.r
        set 5,l
.r:     ld bc,#DFFE                  ; P O I U Y
        in a,(c)
        cpl
        bit 0,a
        jr z,.p
        set 6,l                      ; P = pause
.p:     ld bc,#BFFE                  ; Enter L K J H
        in a,(c)
        cpl
        bit 1,a
        jr z,.l
        set 4,h                      ; L = native LIGHT
.l:     ld bc,#7FFE                  ; Space Symbol M N B
        in a,(c)
        cpl
        bit 0,a
        jr z,.space
        set 4,l
.space: bit 4,a
        jr z,.b
        set 5,h                      ; B = automatic robot path
.b:     ld bc,#F7FE                  ; 1 2 3 4 5
        in a,(c)
        cpl
        and 7
        or h
        ld h,a
        ld (InputPacket),hl
        xor a
        ld (InputPacket+2),a
        ret
InputPacket: ds 3
