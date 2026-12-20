; test_post_fdc_detect.asm -- Faithful GLABIOS 5150 POST FDC detection
;
; Reproduces the EXACT BIOS state at the time FDC_POST runs, including
; the critical detail that INT 08h (timer) writes 0x0C to DOR when
; FD_MOTOR_CT reaches 0. This happens early in POST (step [15]) and
; may fire a spurious IRQ6 before FDC_POST even runs.
;
; BIOS sequence reproduced:
;   [15] FD_MOTOR_CT = 1  (line 3751: base RAM test sets motor shutoff)
;   [19] PIC init: ICW1=0x13, ICW2=0x08, ICW4=0x09, mask all (0xFF)
;   [22] Unmask IRQ0 only (0xFE)
;   [23] PIT ch0: mode 3, count 0 (18.2 Hz) -- starts IRQ0 ticking
;        INT 08h runs: decrements FD_MOTOR_CT, hits 0, writes 0x0C to DOR
;        -> SPURIOUS IRQ6 from FDC (DOR 0x00 -> 0x0C = reset deassert)
;   [25] IVT installed (INT 08h = BIOS timer, INT 0Eh = floppy)
;   [9-13] DMA init (ch0 refresh, ch1-3 defaults)
;   ...keyboard test, video init (skipped)...
;   [27] Unmask IRQ0+IRQ1+IRQ6
;   [31] STI
;   [30] FDC_POST: INT 13h AH=0 (DISK_RESET)
;        DOR reset toggle, FDC_WAIT_INT (STI+HLT), SENSE, check ST0

; @name POST FDC detect (full BIOS state)
; @dump   0500 PPI_A (SW1 raw)
; @dump   0502 IPL flag
; @expect 0504 0001 FDC_WAIT_INT got IRQ6
; @dump   0506 ST0 from SENSE
; @expect 0508 0001 FDC reset succeeded
; @dump   050A FLP drive count

cpu 8086
org 0x0100

%define PPI_A     0x60
%define PPI_B     0x61
%define PPI_CW    0x63
%define PIC_P0    0x20
%define PIC_P1    0x21
%define PIT_CH0   0x40
%define PIT_CH1   0x41
%define PIT_CTRL  0x43
%define DMA_0_C   0x01
%define DMA_CMD   0x08
%define DMA_MODE  0x0B
%define DMA_RESET 0x0D
%define DMA_MASKR 0x0E
%define FDC_DOR   0x3F2
%define FDC_MSR   0x3F4
%define FDC_FIFO  0x3F5

%define BDA_EQUIP    0x0410  ; 40:10h
%define FD_CAL_ST    0x043E  ; 40:3Eh
%define FD_MOTOR_ST  0x043F  ; 40:3Fh
%define FD_MOTOR_CT  0x0440  ; 40:40h
%define TIMER_LW     0x046C  ; 40:6Ch

    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    ; Zero results
    mov di, 0x0500
    mov cx, 8
    rep stosw

    ; Zero BDA floppy area
    mov byte [FD_CAL_ST], 0
    mov byte [FD_MOTOR_ST], 0
    mov word [TIMER_LW], 0

    ; ================================================================
    ; [15] Base RAM test sets FD_MOTOR_CT = 1 (GLABIOS line 3751)
    ; On the very next timer tick, INT 08h will decrement this to 0
    ; and write 0x0C to FDC DOR (motor off), which our FDC interprets
    ; as a reset deassert and fires a spurious IRQ6.
    ; ================================================================
    mov byte [FD_MOTOR_CT], 1

    ; ================================================================
    ; [19] PIC init (GLABIOS line 3803)
    ; ================================================================
    mov al, 0x13            ; ICW1
    out PIC_P0, al
    mov al, 0x08            ; ICW2
    out PIC_P1, al
    mov al, 0x09            ; ICW4 (buffered slave, 8086)
    out PIC_P1, al

    ; Mask all (line 3829)
    mov al, 0xFF
    out PIC_P1, al

    ; [22] Unmask IRQ0 only (line 3866)
    mov al, 0xFE
    out PIC_P1, al

    ; ================================================================
    ; [23] PIT ch0: mode 3, count 0 (line 3880)
    ; This starts the 18.2 Hz timer. INT 08h will fire shortly.
    ; ================================================================
    mov al, 0x36            ; ch0, lo/hi, mode 3
    out PIT_CTRL, al
    xor al, al
    out PIT_CH0, al
    out PIT_CH0, al

    ; ================================================================
    ; [25] Install IVT (GLABIOS line 3905)
    ; INT 08h = real BIOS timer handler (decrements FD_MOTOR_CT,
    ;           writes DOR on motor shutoff)
    ; INT 0Eh = floppy interrupt handler (sets FWIF)
    ; ================================================================
    mov word [0x08*4],     int08_handler
    mov word [0x08*4+2],   0x0100
    mov word [0x0E*4],     int0e_handler
    mov word [0x0E*4+2],   0x0100

    ; ================================================================
    ; [9] Disable DMA (line 3503)
    ; ================================================================
    mov al, 0x04
    out DMA_CMD, al

    ; ================================================================
    ; [10] PIT ch1: mode 2, test (line 3529)
    ; ================================================================
    mov al, 0x74
    out PIT_CTRL, al
    out PIT_CH1, al
    out PIT_CH1, al

    ; ================================================================
    ; [12] DMA master reset (line 3607)
    ; ================================================================
    out DMA_RESET, al

    ; ================================================================
    ; [13] DMA ch0 refresh (lines 3625-3640)
    ; ================================================================
    mov al, 0xFF
    out DMA_0_C, al
    nop
    out DMA_0_C, al
    mov al, 0x58
    out DMA_MODE, al

    ; [13B] PIT ch1 divisor 18 (line 3645)
    mov al, 18
    out PIT_CH1, al

    ; [13C] Enable DMA, unmask all (line 3656)
    mov al, 0x00
    out DMA_CMD, al
    mov cl, 3
    out DMA_MASKR, al

    ; [13D] DMA ch1-3 defaults (line 3673)
    mov al, 0x41
.dma_ch_setup:
    out DMA_MODE, al
    inc ax
    loop .dma_ch_setup

    ; ================================================================
    ; Between [13D] and [30], the BIOS runs keyboard test, video init,
    ; ROM scan, etc. During this time, many timer ticks fire. The very
    ; first tick after PIT ch0 starts (step [23]) decrements FD_MOTOR_CT
    ; from 1 to 0 and writes 0x0C to DOR. We simulate this elapsed
    ; time with a brief delay to let that first timer tick fire.
    ; ================================================================
    sti
    mov cx, 5000
.post_delay:
    nop
    loop .post_delay
    cli

    ; ================================================================
    ; [27] Unmask IRQ0+IRQ1+IRQ6 (line 5017)
    ; ================================================================
    in al, PIC_P1
    and al, 0xBC
    out PIC_P1, al

    ; ================================================================
    ; [31] STI (line 5043)
    ; ================================================================
    sti

    ; ================================================================
    ; Read equipment flags
    ; ================================================================
    mov al, 0x99
    out PPI_CW, al
    in al, PPI_B
    or al, 0x84
    out PPI_B, al
    in al, PPI_A
    xor ah, ah
    mov [0x0500], ax
    mov [BDA_EQUIP], al
    and al, 0x01
    mov [0x0502], ax
    mov al, [BDA_EQUIP]
    mov cl, 6
    shr al, cl
    xor ah, ah
    mov [0x050A], ax

    ; ================================================================
    ; [30] FDC_POST: DISK_RESET (GLABIOS lines 7697-7769)
    ; ================================================================
    mov dx, FDC_DOR
    mov al, 0x08
    cli
    out dx, al
    mov byte [FD_CAL_ST], 0

    or al, 0x04             ; 0x0C
    out dx, al
    sti

    ; FDC_WAIT_INT
    call fdc_wait_int
    jc .reset_fail

    mov word [0x0504], 0x0001

    ; SENSE INTERRUPT STATUS
    mov ah, 0x08
    call nec_out
    jc .reset_fail
    call nec_in
    jc .reset_fail
    mov bl, al
    xor bh, bh
    mov [0x0506], bx
    call nec_in
    jc .reset_fail

    cmp bl, 0xC0
    jne .reset_fail

    ; SPECIFY
    mov ah, 0x03
    call nec_out
    jc .reset_fail
    mov ah, 0xCF
    call nec_out
    jc .reset_fail
    mov ah, 0x02
    call nec_out
    jc .reset_fail

    mov word [0x0508], 0x0001
.reset_fail:
    int3

; =====================================================================
; fdc_wait_int -- GLABIOS FDC_WAIT_INT (line 8615)
; =====================================================================
fdc_wait_int:
    sti
    push ax
    push cx
    mov cx, 37
.loop1:
    mov ax, [TIMER_LW]
.loop2:
    test byte [FD_CAL_ST], 0x80
    jnz .ok
    hlt
    cmp ax, [TIMER_LW]
    jz .loop2
    loop .loop1
    pop cx
    pop ax
    stc
    ret
.ok:
    and byte [FD_CAL_ST], 0x7F
    pop cx
    pop ax
    clc
    ret

; =====================================================================
nec_out:
    push cx
    push dx
    mov dx, FDC_MSR
    xor cx, cx
.dir:
    in al, dx
    test al, 0x40
    jz .rqm
    loop .dir
    jmp .timeout
.rqm:
    xor cx, cx
.poll:
    in al, dx
    test al, 0x80
    jnz .send
    loop .poll
.timeout:
    pop dx
    pop cx
    stc
    ret
.send:
    mov dx, FDC_FIFO
    mov al, ah
    out dx, al
    pop dx
    pop cx
    clc
    ret

; =====================================================================
nec_in:
    push cx
    push dx
    mov dx, FDC_MSR
    xor cx, cx
.poll:
    in al, dx
    test al, 0x80
    jz .next
    test al, 0x40
    jnz .read
.next:
    loop .poll
    pop dx
    pop cx
    stc
    ret
.read:
    mov dx, FDC_FIFO
    in al, dx
    pop dx
    pop cx
    clc
    ret

; =====================================================================
; INT 0Eh -- floppy interrupt (GLABIOS line 8593)
; =====================================================================
int0e_handler:
    push ax
    push ds
    xor ax, ax
    mov ds, ax
    or byte [FD_CAL_ST], 0x80
    mov al, 0x20
    out PIC_P0, al
    pop ds
    pop ax
    iret

; =====================================================================
; INT 08h -- BIOS timer (GLABIOS line 12497)
; Increments TIMER, decrements FD_MOTOR_CT, writes DOR on motor off.
; This is the handler that causes the spurious IRQ6.
; =====================================================================
int08_handler:
    push ax
    push dx
    push ds
    push di
    mov ax, 0x0040
    mov ds, ax

    ; Increment timer (40:6Ch)
    add word [0x006C], 1
    adc word [0x006E], 0

    ; Decrement FD_MOTOR_CT (40:40h)
    sti
    mov di, ds              ; DI = 0x40
    dec byte [di]           ; [0040:0040] = FD_MOTOR_CT
    jz .motor_off
    jmp .done

.motor_off:
    ; Turn off all motors: clear FMOT in FD_MOTOR_ST, write DOR
    and byte [di-1], 0x0F   ; [0040:003F] = FD_MOTOR_ST, clear motor bits
    mov al, 0x0C            ; FDCEN + FDDMA, no motors
    mov dx, 0x03F2
    out dx, al              ; THIS writes DOR, may trigger spurious IRQ6

.done:
    cli
    mov al, 0x20
    out PIC_P0, al
    pop di
    pop ds
    pop dx
    pop ax
    iret
