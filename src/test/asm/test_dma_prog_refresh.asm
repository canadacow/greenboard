; test_dma_prog_refresh.asm -- Program and read back 8237A registers while
; refresh is running.
;
; Between asserting HRQ and receiving HLDA the 8237A is still an ordinary
; peripheral: the CPU can finish (or start) a register access in that gap.
; A refresh request every 72 clocks makes the gap land on every part of
; an OUT or IN sooner or later. If the controller ignores an access there,
; one byte of an address/count pair is dropped, the byte flip-flop goes
; out of step, and the next byte lands in the wrong half or the wrong
; register. That is how a floppy read ended up with a 65283-byte count.
;
; Each pass writes a 16-bit address and count to channel 2 (masked, so it
; never transfers), reads both back, and compares. A short variable delay
; walks the accesses across the refresh period.
;
; The harness runs every test twice, the second time with refresh on;
; without refresh this passes trivially.
;
; Loaded at 0100:0100 (physical 0x01100).
;
; Expected results:
;   [0500] = 0x0000   passes whose read-back differed
;   [0502] = 0x07D0   passes completed (2000)

; @name DMA register access under refresh
; @expect 0500 0000 No register access lost
; @expect 0502 07D0 All 2000 passes ran
;
cpu 8086
org 0x0100

    xor ax, ax
    mov ds, ax
    mov ss, ax
    mov sp, 0x0800
    mov word [0x0500], 0x0000
    mov word [0x0502], 0x0000
    xor bx, bx              ; pass number

.next:
    ; 1..8 trips round an empty loop: shifts this pass against refresh
    mov cx, bx
    and cx, 7
    inc cx
.delay:
    loop .delay

    mov di, bx              ; address for this pass
    xor di, 0x5AA5
    mov si, bx              ; count for this pass
    add si, 0x1234
    not si

    out 0x0C, al            ; clear byte flip-flop
    mov ax, di
    out 0x04, al            ; ch2 address low
    mov al, ah
    out 0x04, al            ; ch2 address high
    mov ax, si
    out 0x05, al            ; ch2 count low
    mov al, ah
    out 0x05, al            ; ch2 count high

    out 0x0C, al            ; clear byte flip-flop
    in al, 0x04
    mov dl, al
    in al, 0x04
    mov dh, al
    cmp dx, di
    jne .bad
    in al, 0x05
    mov dl, al
    in al, 0x05
    mov dh, al
    cmp dx, si
    je .ok
.bad:
    inc word [0x0500]
.ok:
    inc bx
    cmp bx, 2000
    jne .next

    mov [0x0502], bx
    int3
