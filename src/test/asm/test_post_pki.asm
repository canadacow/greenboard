; test_post_pki.asm -- POST PKI: Keyboard Interrupt test
;
; Faithful reproduction of the GLABIOS POST keyboard interrupt test.
;
; The BIOS resets the keyboard by:
;   1. Holding KB clock LOW via PPI port B (bits 7,6) for 20+ ms
;   2. Re-enabling KB clock
;   3. Unmasking IRQ1 in PIC
;   4. Waiting (STI + poll loop) for INT 09h to fire with scan code 0xAA
;
; The temporary INT 09h handler (INT_09_POST) reads PPI_A (port 60h),
; checks for 0xAA, and sets the PKI flag if matched.
;
; After the wait loop, the PKI flag is INVERTED: 1 = error (no interrupt
; received), 0 = success (0xAA received).
;
; On our simulator, the keyboard controller should respond with 0xAA
; on IRQ1 after the clock is re-enabled. If it doesn't, this test fails
; exactly like the real POST error.
;
; Expected results:
;   [0500] = 0x0001   PKI test passed (0xAA received via IRQ1)
;   [0502] = 0x00AA   Scan code read from PPI_A (should be 0xAA)
;   [0504] = 0x0001   IRQ1 handler actually fired

; @name POST PKI (keyboard interrupt)
; @expect 0500 0001 PKI test passed
; @expect 0502 00AA Scan code from PPI_A
; @expect 0504 0001 IRQ1 handler fired

cpu 8086
org 0x0100

%define PPI_A     0x60
%define PPI_B     0x61
%define PIC_CMD   0x20
%define PIC_DATA  0x21

    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    ; Zero results
    mov word [0x0500], 0x0000   ; PKI pass/fail
    mov word [0x0502], 0x0000   ; scan code received
    mov word [0x0504], 0x0000   ; IRQ1 fired flag

    ; Install temporary INT 09h handler (IRQ1 = INT 9 with vector base 8)
    mov word [9*4],     int09_post
    mov word [9*4+2],   0x0100

    ; Initialize PIC: edge-triggered, single, ICW4, vector base 8
    mov al, 0x13
    out PIC_CMD, al
    mov al, 0x08
    out PIC_DATA, al
    mov al, 0x01
    out PIC_DATA, al
    mov al, 0xFF            ; mask all initially
    out PIC_DATA, al

    ; ---- BIOS keyboard reset sequence (POST_KB_RESET) ----

    ; Step 1: Hold keyboard clock LOW, enable keyboard read
    ; PPI_B bits: 7=PBKB (1=clear KB), 6=PBKC (1=enable clock)
    ; To reset: clear both bits 7 and 6 (hold clock LOW, enable read)
    in al, PPI_B
    and al, 0x3F            ; clear bits 7,6 (PBKB=0, PBKC=0)
    out PPI_B, al
    mov si, ax              ; save PPI_B value

    ; Step 2: Delay 20+ ms (simulated with loop)
    mov cx, 0xFFFF
.kb_hold_delay:
    nop
    loop .kb_hold_delay

    ; Step 3: Re-enable keyboard clock and clear
    mov ax, si
    or al, 0xC0             ; set bits 7,6 (PBKB=1, PBKC=1)
    out PPI_B, al

    ; Brief delay
    mov cx, 100
.kb_post_clear:
    nop
    loop .kb_post_clear

    ; Clear keyboard (PBKB low = enable read)
    and al, 0x7F            ; clear bit 7 (PBKB=0, enable keyboard)
    out PPI_B, al

    ; Step 4: Unmask IRQ1 only
    mov al, 0xFD            ; unmask IRQ1 (clear bit 1)
    out PIC_DATA, al

    ; Step 5: Wait for INT 09h to fire (BIOS STI + poll loop)
    ; PKI flag at [0x05E0]: handler sets it to 1 if 0xAA received
    mov byte [0x05E0], 0    ; clear PKI flag
    mov cx, 0xFFFF          ; timeout
    sti

.kb_reset_test:
    test byte [0x05E0], 1   ; PKI flag set?
    jnz .kb_got_it
    loop .kb_reset_test
    ; Timeout -- PKI stays 0 (fail)
    jmp .kb_check

.kb_got_it:
    ; PKI flag was set by handler

.kb_check:
    cli

    ; BIOS inverts PKI: after the loop, flag=1 means it was SET (pass).
    ; If timeout and flag=0, that's fail. We record directly.
    cmp byte [0x05E0], 1
    jne .pki_fail
    mov word [0x0500], 0x0001   ; PKI test passed
.pki_fail:

    int3

; =====================================================================
; INT 09h handler -- faithful INT_09_POST reproduction
; Reads PPI_A, checks for 0xAA, sets PKI flag
; =====================================================================
int09_post:
    push ax
    push ds
    xor ax, ax
    mov ds, ax

    ; Record that IRQ1 fired
    mov word [0x0504], 0x0001

    ; Read keyboard scan code from PPI port A
    in al, PPI_A
    mov [0x0502], al        ; store scan code for test verification
    mov byte [0x0503], 0    ; clear high byte

    ; Check for 0xAA (keyboard self-test passed)
    cmp al, 0xAA
    jne .int09_not_aa
    mov byte [0x05E0], 1    ; set PKI flag
.int09_not_aa:

    ; Clear keyboard: set PBKB+PBKC, then clear PBKB
    in al, PPI_B
    or al, 0xC0             ; PBKB=1, PBKC=1 (clear + enable clock)
    out PPI_B, al

    ; Send EOI
    mov al, 0x20
    out PIC_CMD, al

    pop ds
    pop ax
    iret
