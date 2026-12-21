; test_card_read_refresh.asm -- Read an ISA card port while refresh is
; running.
;
; On any port read with A9 Low the system board turns U13 toward the CPU
; and drives the D bus from XD, whether or not a board device is
; selected. A card decoded below 0x200 therefore shares the bus with
; U13 on every read. With refresh on, a request is pending every 72
; clocks, and reads that land there returned U13's stale byte instead of
; the card's: that is how HostFS file loads (then at port 0xE1) went bad.
; The card now sits at 0x300-0x31F, where A9 is High and U13 stays out.
;
; Each pass writes a byte to the card's scratch latch and reads it back.
; A different byte is written to an on-board port in between so XD holds
; something else, and a short variable delay walks the read across the
; refresh period.
;
; The harness runs every test twice, the second time with refresh on.
;
; Loaded at 0100:0100 (physical 0x01100).
;
; Expected results:
;   [0500] = 0x0000   passes whose read-back differed
;   [0502] = 0x07D0   passes completed (2000)

; @name ISA card port read under refresh
; @expect 0500 0000 Card byte reached the CPU every time
; @expect 0502 07D0 All 2000 passes ran
;
cpu 8086
org 0x0100

CARD_LATCH  equ 0x318       ; test card scratch latch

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

    mov dx, CARD_LATCH
    mov al, bl
    xor al, 0xA5
    mov ah, al              ; AH = byte the card must return
    out dx, al

    not al                  ; leave the complement on XD
    out 0x81, al            ; DMA page register (write-only, unused here)

    in al, dx
    cmp al, ah
    je .ok
    inc word [0x0500]
.ok:
    inc bx
    cmp bx, 2000
    jne .next

    mov [0x0502], bx
    int3
