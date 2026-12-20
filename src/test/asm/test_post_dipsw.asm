; test_post_dipsw.asm -- Full BIOS DIP switch decode (10/27/82 BIOS faithful)
;
; Reproduces the EXACT logic from the 10/27/82 PCBIOS.ASM to read SW1 and
; SW2 through the PPI and decode every field the BIOS derives from them.
;
; 10/27/82 PCBIOS.ASM references:
;   C10 (line ~380): PPI init, Port B = 0xFC
;   C18B (line 511): IN PORT_A, base RAM = ((SW1 & 0x0C) + 4) << 12 bytes
;   C20 (line 525-535): PB2 toggle to read SW2 switch 5 + switches 1-4
;   E6  (line ~820): EQUIP_FLAG = Port A
;   E19 (line 930-951): Planar RAM, IO_RAM_SIZE, MEMORY_SIZE
;
; SW2 5-bit read (lines 525-535):
;   OUT PORT_B, 0xF8    ; PB2=0 -> U80 buffer enabled -> switch 5 readable
;   IN  PORT_C          ; bit 0 = switch 5
;   ROL AX, 12          ; move to bit 4 of AH
;   OUT PORT_B, 0xFC    ; PB2=1 -> sense line active -> switches 1-4
;   IN  PORT_C          ; bits 3:0 = switches 1-4
;   OR  AL, AH          ; combine -> 5-bit bank count
;
; EQUIP_FLAG bit layout (INT 11h):
;   Bit  0    = IPL from diskette (1=diskettes present)
;   Bit  1    = 8087 coprocessor
;   Bits 3,2  = planar RAM size (00=16K, 01=32K, 10=48K, 11=64K)
;   Bits 5,4  = video mode (00=none, 01=CGA40, 10=CGA80, 11=MDA)
;   Bits 7,6  = diskette drives (00=1, 01=2, 10=3, 11=4) if bit0=1
;
; @name POST DIP switches (10/27/82 BIOS memory sizing)
; @dump 0500 Port B after init
; @dump 0502 Port A raw (EQUIP_FLAG)
; @dump 0504 IPL from diskette (bit 0)
; @dump 0506 8087 coprocessor (bit 1)
; @dump 0508 Planar RAM code (bits 3:2)
; @dump 050A Planar RAM KB
; @dump 050C Video mode (bits 5:4)
; @dump 050E Floppy count (bits 7:6 decoded)
; @dump 0510 SW2 switch 5 raw (PB2=Low read)
; @dump 0512 SW2 switches 1-4 raw (PB2=High read)
; @dump 0514 SW2 combined 5-bit value
; @dump 0516 IO_RAM_SIZE KB
; @dump 0518 MEMORY_SIZE KB

cpu 8086
org 0x0100

%define PORT_A      0x60
%define PORT_B      0x61
%define PORT_C      0x62
%define CMD_PORT    0x63

    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    ; Zero result slots
    mov di, 0x0500
    mov cx, 16
    xor ax, ax
    cld
    rep stosw

; =====================================================================
; PPI init (PCBIOS.ASM C10)
; =====================================================================
    mov al, 0x99                ; A=input, B=output, C=input
    out CMD_PORT, al
    mov al, 0xFC
    out PORT_B, al

    in al, PORT_B
    xor ah, ah
    mov [0x0500], ax

; =====================================================================
; EQUIP_FLAG = Port A (PCBIOS.ASM E6)
; =====================================================================
    in al, PORT_A
    xor ah, ah
    mov [0x0502], ax
    mov bl, al                  ; BL = equip byte

; =====================================================================
; Bit 0: IPL from diskette
; =====================================================================
    mov al, bl
    and ax, 0x0001
    mov [0x0504], ax

; =====================================================================
; Bit 1: 8087 coprocessor
; =====================================================================
    mov al, bl
    and al, 0x02
    shr al, 1
    xor ah, ah
    mov [0x0506], ax

; =====================================================================
; Bits 3:2 = planar RAM code + KB (PCBIOS.ASM E19, lines 935-941)
; =====================================================================
    mov al, bl
    and al, 0x0C
    shr al, 1
    shr al, 1
    xor ah, ah
    mov [0x0508], ax            ; raw code 0-3

    mov al, bl
    and al, 0x0C
    mov ah, 4
    mul ah                      ; AX = 4 * (bits 2-3 value)
    add al, 16                  ; planar KB
    mov [0x050A], ax

    push ax                     ; save planar KB

; =====================================================================
; Bits 5:4 = video mode
; =====================================================================
    mov al, bl
    and al, 0x30
    shr al, 1
    shr al, 1
    shr al, 1
    shr al, 1
    xor ah, ah
    mov [0x050C], ax

; =====================================================================
; Bits 7:6 = floppy count (only if bit 0 = 1)
; =====================================================================
    mov al, bl
    shr al, 1
    shr al, 1
    shr al, 1
    shr al, 1
    shr al, 1
    shr al, 1
    and al, 0x03
    inc al                      ; 0->1, 1->2, 2->3, 3->4
    test bl, 0x01
    jnz .has_floppy
    xor al, al
.has_floppy:
    xor ah, ah
    mov [0x050E], ax

; =====================================================================
; SW2 5-bit read (PCBIOS.ASM lines 525-535 EXACTLY)
;
;   MOV AL, 0F8H       ; ENABLE SWITCH 5 (PB2=0)
;   OUT PORT_B, AL
;   IN  AL, PORT_C     ; READ SWITCHES
;   AND AL, 00000001B  ; ISOLATE SWITCH 5
;   MOV CL, 12D
;   ROL AX, CL         ; bit0 -> bit12 of AX (= bit4 of AH)
;   MOV AL, 0FCH       ; DISABLE SW. 5 (PB2=1)
;   OUT PORT_B, AL
;   IN  AL, PORT_C
;   AND AL, 0FH        ; SWITCHES 1-4
;   OR  AL, AH         ; COMBINE
; =====================================================================
    mov al, 0xF8                ; PB2=0: enable switch 5
    out PORT_B, al
    in al, PORT_C
    and al, 00000001b           ; isolate switch 5
    xor ah, ah
    mov [0x0510], ax            ; dump raw switch 5 value

    mov cl, 12
    rol ax, cl                  ; bit0 -> AH bit4

    mov al, 0xFC                ; PB2=1: enable switches 1-4
    out PORT_B, al
    in al, PORT_C
    and al, 0x0F

    push ax                     ; save before combining (AL=low nibble)
    xor ah, ah
    mov [0x0512], ax            ; dump switches 1-4
    pop ax

    or al, ah                   ; combine: 5-bit bank count
    xor ah, ah
    mov [0x0514], ax            ; combined value

    ; IO_RAM_SIZE = combined * 32 KB
    mov ah, 32
    mul ah
    mov [0x0516], ax

; =====================================================================
; MEMORY_SIZE (PCBIOS.ASM E19, lines 946-951)
; =====================================================================
    pop bx                      ; BX = planar KB
    cmp bx, 0x0040              ; planar == 64 KB?
    je .add_io
    sub ax, ax
.add_io:
    add ax, bx
    mov [0x0518], ax

    int3
