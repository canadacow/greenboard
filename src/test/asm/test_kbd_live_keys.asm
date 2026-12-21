; test_kbd_live_keys.asm -- live keys must queue, never overwrite
;
; Loaded at 0100:0100 (physical 0x01100). DS=0 after reset.
;
; Live keys reach the keyboard from the UI thread whenever the host
; delivers them: several within microseconds when they land in one
; frame, and at any point relative to the system's interrupt handler.
; The keyboard holds one scancode on Port A with IRQ1 High until the
; system clears it with the PB7 pulse, and only then sends the next.
;
; The handler here acknowledges with PB7 only, as a BIOS does.
;
; Phase 1: four live keys arrive back to back with interrupts off.
;          The first must still be on Port A when interrupts come back;
;          all four must then arrive in order.
; Phase 2: a slow handler. Two more live keys arrive while the handler
;          for the first is still running (before its PB7 pulse).
; Phase 3: two live keys arrive between the PB7 pulse and the EOI.
;
; Results:
;   [0500] = 0x0008   Scancodes received
;   [0502] = 0x9E1E   Phase 1, first and second
;   [0504] = 0xB030   Phase 1, third and fourth
;   [0506] = 0xAE2E   Phase 2
;   [0508] = 0xA020   Phase 3
;   [050A] = 0x001E   Port A before interrupts were enabled (first key)

; @name Keyboard live keys queue (PB7 acknowledge only)
; @expect 0500 0008 Scancodes received (8)
; @expect 0502 9E1E Phase 1 first pair, in order
; @expect 0504 B030 Phase 1 second pair, in order
; @expect 0506 AE2E Phase 2 pair (arrived during handler)
; @expect 0508 A020 Phase 3 pair (arrived after PB7 pulse)
; @expect 050A 001E First key still on Port A with interrupts off
;
cpu 8086
org 0x0100

%macro card_out 1
    push dx
    mov dx, %1
    out dx, al
    pop dx
%endmacro

%macro LIVE 1
    mov al, %1
    card_out 0x31D
%endmacro

PPI_A   equ 0x60
PPI_B   equ 0x61

mov ax, 0x0000
mov ds, ax
mov es, ax
mov ss, ax
mov sp, 0x0800

mov di, 0x0500
mov cx, 8
xor ax, ax
rep stosw

mov word [0x05E0], 0            ; scancode count
mov word [0x05E2], 0x0502       ; write pointer
mov byte [0x05E4], 0            ; handler mode (0 plain, 1 slow, 2 late)

mov al, 0x99                    ; Port A in, Port B out
out 0x63, al

mov word [9*4],   irq1_handler
mov word [9*4+2], 0x0100

mov al, 0x13
out 0x20, al
mov al, 0x08
out 0x21, al
mov al, 0x01
out 0x21, al
mov al, 0xFD                    ; unmask IRQ1 only
out 0x21, al

; ---------------------------------------------------------------------
; Phase 1: four live keys with interrupts off
; ---------------------------------------------------------------------
cli
LIVE 0x1E
LIVE 0x9E
LIVE 0x30
LIVE 0xB0

mov cx, 0x0800                  ; let them all reach the keyboard
.settle:
    loop .settle

xor ax, ax
in al, PPI_A                    ; must still be the first key
mov [0x050A], ax

sti
mov ax, 4
call wait_count

; ---------------------------------------------------------------------
; Phase 2: two keys arrive while the handler is still running
; ---------------------------------------------------------------------
mov byte [0x05E4], 1
LIVE 0x2E                       ; handler for this one injects 0xAE early
mov ax, 6
call wait_count

; ---------------------------------------------------------------------
; Phase 3: two keys arrive after the PB7 pulse, before EOI
; ---------------------------------------------------------------------
mov byte [0x05E4], 2
LIVE 0x20                       ; handler for this one injects 0xA0 late
mov ax, 8
call wait_count

cli
mov ax, [0x05E0]
mov [0x0500], ax
int3

; Wait until the scancode count reaches AX, or give up.
wait_count:
    mov bx, 4
.outer:
    mov cx, 0xFFFF
.inner:
    cmp [0x05E0], ax
    je .done
    loop .inner
    dec bx
    jnz .outer
.done:
    ret

irq1_handler:
    push ax
    push di

    cmp byte [0x05E4], 1
    jne .read
    mov byte [0x05E4], 0
    LIVE 0xAE                   ; arrives before this scancode is read

.read:
    in al, PPI_A
    mov di, [0x05E2]
    mov [di], al
    inc word [0x05E2]
    inc word [0x05E0]

    in al, PPI_B
    or al, 0x80
    out PPI_B, al
    and al, 0x7F
    out PPI_B, al

    cmp byte [0x05E4], 2
    jne .eoi
    mov byte [0x05E4], 0
    LIVE 0xA0                   ; arrives after the acknowledge

.eoi:
    mov al, 0x20
    out 0x20, al
    pop di
    pop ax
    iret
