; test_post_pkey.asm -- POST PKEY: Key Stuck test
;
; Faithful reproduction of the GLABIOS POST key-stuck test.
;
; After the keyboard reset (PKI test), the BIOS reads PPI port A (0x60)
; and checks that it reads 0x00 (no extraneous key pressed). If PPI_A
; is non-zero, the PKEY flag is set indicating a stuck key.
;
; This test:
;   1. Resets the keyboard (hold clock low, re-enable)
;   2. Clears keyboard via PPI_B
;   3. Reads PPI_A -- should be 0x00
;   4. If non-zero, PKEY error
;
; Expected results:
;   [0500] = 0x0001   PKEY test passed (PPI_A reads 0x00)
;   [0502] = 0x0000   Raw PPI_A value after KB clear

; @name POST PKEY (key stuck)
; @expect 0500 0001 PKEY test passed (no stuck key)
; @expect 0502 0000 PPI_A reads zero

cpu 8086
org 0x0100

%define PPI_A     0x60
%define PPI_B     0x61

    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    ; Zero results
    mov word [0x0500], 0x0000
    mov word [0x0502], 0xFFFF   ; sentinel

    ; ---- Keyboard reset sequence ----
    ; Hold clock LOW
    in al, PPI_B
    and al, 0x3F            ; PBKB=0, PBKC=0 (hold clock low)
    out PPI_B, al

    ; Delay
    mov cx, 0x8000
.hold_delay:
    nop
    loop .hold_delay

    ; Re-enable clock and clear keyboard
    in al, PPI_B
    or al, 0xC0             ; PBKB=1, PBKC=1 (clear KB + enable clock)
    out PPI_B, al

    ; Brief delay for keyboard to settle
    mov cx, 0x1000
.settle_delay:
    nop
    loop .settle_delay

    ; Enable keyboard read (PBKB=0)
    in al, PPI_B
    and al, 0x7F            ; clear PBKB (enable keyboard read)
    out PPI_B, al

    ; More delay
    mov cx, 0x1000
.read_delay:
    nop
    loop .read_delay

    ; ---- PKEY test: read PPI_A, check for extraneous key ----
    ; (GLABIOS line 4927: IN AL, PPI_A / TEST AL, AL / JZ KB_HAPPY)
    in al, PPI_A
    xor ah, ah
    mov [0x0502], ax        ; store raw PPI_A value

    test al, al             ; should be 0x00
    jnz .pkey_fail
    mov word [0x0500], 0x0001   ; PKEY test passed
.pkey_fail:

    int3
