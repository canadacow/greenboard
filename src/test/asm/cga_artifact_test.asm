; cga_artifact_test.asm -- CGA 640x200 hires composite artifact test pattern
;
; Builds 16 horizontal bands, top to bottom, each filled with a specific
; 4-bit pattern repeated across all 640 dots. With composite color burst
; enabled, each band shows the artifact color produced by that nibble.
;
; Build:  nasm -f bin cga_artifact_test.asm -o cgatest.com
; Run:    cgatest.com   (press any key to exit)
;
; Bands (top -> bottom):  0000, 0001, 0010, ..., 1111

cpu 8086
org 0x100

    ; --- Set mode 6: 640x200, 1bpp, hires graphics ---
    mov ax, 0x0006
    int 0x10

    ; --- Force mode register: hires + gfx + enable, BW bit clear ---
    ; 0x3D8 bits: 0=80col 1=gfx 2=BW 3=enable 4=hires 5=blink
    ; 0x1A = 0001 1010 -> color burst ON (BW=0)
    mov dx, 0x3D8
    mov al, 0x1A
    out dx, al

    xor bx, bx                  ; bx = band 0..15
.next_band:
    ; AL = byte pattern with nibble doubled (e.g. 0x3 -> 0x33)
    mov al, bl
    mov cl, 4
    shl al, cl
    or  al, bl
    mov ah, al                  ; AX = pattern:pattern for stosw

    ; SI = first scanline for this band = bx * 12
    mov si, bx
    mov cl, 3
    shl si, cl                  ; bx*8
    mov di, bx
    mov cl, 2
    shl di, cl                  ; bx*4
    add si, di                  ; si = bx*12

    mov cx, 12                  ; 12 scanlines per band
.next_line:
    push cx
    push si
    push ax                     ; preserve pattern across mul

    ; bank: even line -> 0xB800, odd line -> 0xBA00
    mov dx, 0xB800
    test si, 1
    jz .even
    mov dx, 0xBA00
.even:
    mov es, dx

    ; di = (line >> 1) * 80
    shr si, 1
    mov ax, si
    mov dx, 80
    mul dx
    mov di, ax

    pop ax                      ; restore pattern
    mov cx, 40                  ; 40 words = 80 bytes per scanline
    rep stosw

    pop si
    inc si
    pop cx
    loop .next_line

    inc bx
    cmp bx, 16
    jb .next_band

    ; Wait for keypress
    mov ah, 0
    int 0x16

    ; Restore text mode and exit
    mov ax, 0x0003
    int 0x10
    int 0x20
