; test_fdc_dma_exram.asm -- FDC multi-sector read via DMA + CPU writes to ISA RAM
;
; Loaded at 0100:0100 (physical 0x01100). DS=0 after setup.
;
; This test exercises simultaneous FDC DMA and CPU ISA expansion RAM access:
;   1. Initialize PIC (unmask IRQ0 + IRQ6), PIT (timer tick), FDC
;   2. Set up DMA ch2 for a 3-sector FDC read (1536 bytes) to 0x3000
;   3. Issue FDC READ DATA command (sectors 1-3, cylinder 0, head 0)
;   4. While DMA is in progress, write a pattern to ISA expansion RAM (0x40000+)
;   5. HLT and wait for IRQ6 (FDC completion)
;   6. Drain FDC result phase
;   7. Verify DMA buffer has correct floppy data
;   8. Verify expansion RAM pattern is intact
;
; The DOS 3.30 disk image has:
;   Sector 1 = boot sector (starts with 0xEB = JMP short)
;   Sector 2 = first FAT sector (starts with 0xFD 0xFF 0xFF)
;   Sector 3 = second FAT sector
;
; Results at 0x0500+:
;   [0500] = 0001 if FDC reset succeeded (IRQ6 + sense OK)
;   [0502] = 0001 if DMA read completed (IRQ6 fired)
;   [0504] = 0001 if sector 1 first byte = 0xEB (JMP)
;   [0506] = 0001 if sector 2 first bytes = 0xFD 0xFF 0xFF (FAT)
;   [0508] = 0001 if sector 3 has non-zero data
;   [050A] = 0001 if expansion RAM pattern verified (all 64 bytes correct)
;   [050C] = ST0 from result phase
;   [050E] = ST1 from result phase

; @name FDC 3-sector DMA read + ISA RAM write
; @expect 0500 0001 FDC reset OK
; @expect 0502 0001 DMA read IRQ6 fired
; @expect 0504 0001 sector 1 = boot (0xEB)
; @expect 0506 0001 sector 2 = FAT (0xFD 0xFF 0xFF)
; @expect 0508 0001 sector 3 has data
; @expect 050A 0001 expansion RAM pattern OK
; @dump 050C ST0
; @dump 050E ST1

cpu 8086
org 0x0100

; ---------------------------------------------------------------------------
; Constants
; ---------------------------------------------------------------------------
%define FDC_DOR     0x3F2
%define FDC_MSR     0x3F4
%define FDC_FIFO    0x3F5
%define PIC_CMD     0x20
%define PIC_DATA    0x21
%define PIT_CH0     0x40
%define PIT_CTRL    0x43

%define DMA_ADDR    0x04        ; ch2 base address
%define DMA_CNT     0x05        ; ch2 word count
%define DMA_MODE    0x0B
%define DMA_FF      0x0C
%define DMA_CLEAR   0x0D
%define DMA_MASK    0x0A
%define DMA_PAGE    0x81        ; ch2 page register

%define DMA_BUF     0x3000      ; physical address for FDC DMA buffer
%define SECTOR_SIZE 512
%define NUM_SECTORS 3
%define DMA_TOTAL   (SECTOR_SIZE * NUM_SECTORS)

%define EXRAM_SEG   0x4000      ; segment for ISA expansion RAM (physical 0x40000)
%define EXRAM_COUNT 64          ; bytes to write/verify

%define IRQ_FLAG    0x04F0      ; scratch byte for IRQ6 flag
%define RESULT_BASE 0x0500

; ---------------------------------------------------------------------------
; Entry point
; ---------------------------------------------------------------------------
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    ; Zero result area
    mov di, RESULT_BASE
    mov cx, 16
    xor ax, ax
    rep stosw

    ; Zero IRQ flag
    mov byte [IRQ_FLAG], 0

    ; Zero DMA buffer (3 sectors)
    mov di, DMA_BUF
    mov cx, DMA_TOTAL / 2
    xor ax, ax
    rep stosw

; ---------------------------------------------------------------------------
; BDA init (minimal, for GLABIOS-style FDC)
; ---------------------------------------------------------------------------
    mov byte [0x043E], 0x00     ; FD_CAL_ST
    mov byte [0x043F], 0x00     ; FD_MOTOR_ST
    mov byte [0x0440], 0xFF     ; FD_MOTOR_CT
    mov byte [0x0441], 0x00     ; FD_LAST_OP

; ---------------------------------------------------------------------------
; Install IVT
; ---------------------------------------------------------------------------
    ; INT 08h = timer tick (IRQ0)
    mov word [0x08*4],   int08_handler
    mov word [0x08*4+2], 0x0100

    ; INT 0Eh = floppy IRQ6
    mov word [0x0E*4],   irq6_handler
    mov word [0x0E*4+2], 0x0100

    ; INT 1Eh = disk base table
    mov word [0x1E*4],   dbt
    mov word [0x1E*4+2], 0x0100

; ---------------------------------------------------------------------------
; Init PIC: edge, single, ICW4, base 8, unmask IRQ0 + IRQ6
; ---------------------------------------------------------------------------
    mov al, 0x13
    out PIC_CMD, al
    mov al, 0x08
    out PIC_DATA, al
    mov al, 0x01
    out PIC_DATA, al
    mov al, 0b10111110          ; unmask IRQ0 (timer) + IRQ6 (floppy)
    out PIC_DATA, al

; ---------------------------------------------------------------------------
; Init PIT ch0: mode 3, divisor 0 (65536)
; ---------------------------------------------------------------------------
    mov al, 0x36
    out PIT_CTRL, al
    mov al, 0x00
    out PIT_CH0, al
    out PIT_CH0, al

; =========================================================================
; STEP 1: Reset FDC
; =========================================================================
    ; Assert reset
    mov dx, FDC_DOR
    mov al, 0x00
    out dx, al

    ; Brief delay
    mov cx, 20
.reset_delay:
    loop .reset_delay

    ; Deassert reset, enable DMA + motor A
    mov al, 0x1C                ; motor A on + FDC enable + DMA enable
    out dx, al

    ; Wait for reset IRQ6
    sti
    mov cx, 0xFFFF
.wait_reset_irq:
    cmp byte [IRQ_FLAG], 0
    jne .got_reset_irq
    loop .wait_reset_irq
    jmp .reset_fail             ; timeout
.got_reset_irq:
    mov byte [IRQ_FLAG], 0

    ; Sense interrupt status (drain reset IRQ)
    call fdc_sense
    jc .reset_fail

    ; Send SPECIFY command: SRT=12ms, HUT=0, HLT=1, DMA mode
    mov ah, 0x03
    call fdc_out
    mov ah, 0xDF                ; SRT=D (3ms), HUT=F
    call fdc_out
    mov ah, 0x02                ; HLT=1, DMA mode (bit0=0)
    call fdc_out

    ; Recalibrate drive 0
    mov ah, 0x07                ; RECALIBRATE
    call fdc_out
    mov ah, 0x00                ; drive 0
    call fdc_out

    ; Wait for recal IRQ6
    mov byte [IRQ_FLAG], 0
    mov cx, 0xFFFF
.wait_recal_irq:
    cmp byte [IRQ_FLAG], 0
    jne .got_recal_irq
    loop .wait_recal_irq
    jmp .reset_fail
.got_recal_irq:
    mov byte [IRQ_FLAG], 0
    call fdc_sense
    jc .reset_fail

    mov word [RESULT_BASE], 0x0001  ; FDC reset OK
    jmp .step2

.reset_fail:
    jmp .done

; =========================================================================
; STEP 2: Program DMA ch2 for 3-sector read
; =========================================================================
.step2:
    cli

    ; Master clear
    mov al, 0x00
    out DMA_CLEAR, al

    ; Mask ch2 while programming
    mov al, 0x06
    out DMA_MASK, al

    ; Clear flip-flop
    mov al, 0x00
    out DMA_FF, al

    ; Ch2 base address = DMA_BUF (low, high)
    mov al, DMA_BUF & 0xFF
    out DMA_ADDR, al
    mov al, (DMA_BUF >> 8) & 0xFF
    out DMA_ADDR, al

    ; Clear flip-flop for count
    mov al, 0x00
    out DMA_FF, al

    ; Ch2 count = DMA_TOTAL - 1
    mov al, (DMA_TOTAL - 1) & 0xFF
    out DMA_CNT, al
    mov al, ((DMA_TOTAL - 1) >> 8) & 0xFF
    out DMA_CNT, al

    ; Page register = 0 (DMA_BUF is in page 0)
    mov al, 0x00
    out DMA_PAGE, al

    ; Mode: single, increment, write (device->mem), ch2
    mov al, 0x46
    out DMA_MODE, al

    ; Unmask ch2
    mov al, 0x02
    out DMA_MASK, al

; =========================================================================
; STEP 3: Issue FDC READ DATA command (3 sectors, C=0 H=0 S=1)
; =========================================================================
    mov byte [IRQ_FLAG], 0
    sti

    mov ah, 0x46                ; MFM + READ DATA
    call fdc_out
    mov ah, 0x00                ; head 0, drive 0
    call fdc_out
    mov ah, 0x00                ; cylinder 0
    call fdc_out
    mov ah, 0x00                ; head 0
    call fdc_out
    mov ah, 0x01                ; sector 1 (1-based)
    call fdc_out
    mov ah, 0x02                ; N=2 (512 bytes/sector)
    call fdc_out
    mov ah, 0x03                ; EOT=3 (read sectors 1-3)
    call fdc_out
    mov ah, 0x2A                ; GPL
    call fdc_out
    mov ah, 0xFF                ; DTL (unused)
    call fdc_out

; =========================================================================
; STEP 4: While DMA is in progress, write pattern to expansion RAM
; =========================================================================
    ; Write a repeating pattern 0x00..0x3F to expansion RAM at 0x40000
    push es
    mov ax, EXRAM_SEG
    mov es, ax
    xor bx, bx
.write_exram:
    mov al, bl
    mov [es:bx], al
    inc bx
    cmp bx, EXRAM_COUNT
    jb .write_exram
    pop es

; =========================================================================
; STEP 5: HLT and wait for IRQ6 (FDC read completion)
; =========================================================================
    ; HLT will wake on IRQ6
    hlt

    ; Check if IRQ6 fired
    cmp byte [IRQ_FLAG], 0
    je .no_irq
    mov word [RESULT_BASE + 2], 0x0001  ; DMA read IRQ6 fired
.no_irq:
    mov byte [IRQ_FLAG], 0

; =========================================================================
; STEP 6: Drain FDC result phase (7 bytes)
; =========================================================================
    call fdc_in                 ; ST0
    mov [RESULT_BASE + 0x0C], al
    call fdc_in                 ; ST1
    mov [RESULT_BASE + 0x0E], al
    call fdc_in                 ; ST2 (discard)
    call fdc_in                 ; C (discard)
    call fdc_in                 ; H (discard)
    call fdc_in                 ; R (discard)
    call fdc_in                 ; N (discard)

; =========================================================================
; STEP 7: Verify DMA buffer contents
; =========================================================================
    ; Sector 1 (offset 0): boot sector starts with 0xEB (JMP short)
    cmp byte [DMA_BUF], 0xEB
    jne .skip_s1
    mov word [RESULT_BASE + 4], 0x0001
.skip_s1:

    ; Sector 2 (offset 512): FAT starts with 0xFD 0xFF 0xFF
    cmp byte [DMA_BUF + SECTOR_SIZE], 0xFD
    jne .skip_s2
    cmp byte [DMA_BUF + SECTOR_SIZE + 1], 0xFF
    jne .skip_s2
    cmp byte [DMA_BUF + SECTOR_SIZE + 2], 0xFF
    jne .skip_s2
    mov word [RESULT_BASE + 6], 0x0001
.skip_s2:

    ; Sector 3 (offset 1024): just check non-zero
    cmp byte [DMA_BUF + SECTOR_SIZE * 2], 0x00
    je .skip_s3
    mov word [RESULT_BASE + 8], 0x0001
.skip_s3:

; =========================================================================
; STEP 8: Verify expansion RAM pattern
; =========================================================================
    push es
    mov ax, EXRAM_SEG
    mov es, ax
    xor bx, bx
    xor cx, cx                  ; mismatch counter
.verify_exram:
    mov al, [es:bx]
    cmp al, bl
    je .exram_ok
    inc cx
.exram_ok:
    inc bx
    cmp bx, EXRAM_COUNT
    jb .verify_exram
    pop es

    ; cx = 0 means all matched
    test cx, cx
    jnz .done
    mov word [RESULT_BASE + 0x0A], 0x0001

.done:
    cli
    int3

; =========================================================================
; Subroutines
; =========================================================================

; fdc_out: send AH to FDC FIFO (wait for RQM=1, DIO=0)
fdc_out:
    push cx
    push dx
    mov dx, FDC_MSR
    xor cx, cx
.fdc_out_wait:
    in al, dx
    test al, 0x40               ; DIO must be 0 (command phase)
    jnz .fdc_out_next
    test al, 0x80               ; RQM must be 1
    jnz .fdc_out_send
.fdc_out_next:
    loop .fdc_out_wait
    pop dx
    pop cx
    stc
    ret
.fdc_out_send:
    mov dx, FDC_FIFO
    mov al, ah
    out dx, al
    pop dx
    pop cx
    clc
    ret

; fdc_in: read byte from FDC FIFO into AL (wait for RQM=1, DIO=1)
fdc_in:
    push cx
    push dx
    mov dx, FDC_MSR
    xor cx, cx
.fdc_in_wait:
    in al, dx
    test al, 0x80               ; RQM?
    jz .fdc_in_next
    test al, 0x40               ; DIO?
    jnz .fdc_in_read
.fdc_in_next:
    loop .fdc_in_wait
    pop dx
    pop cx
    stc
    ret
.fdc_in_read:
    mov dx, FDC_FIFO
    in al, dx
    pop dx
    pop cx
    clc
    ret

; fdc_sense: SENSE INTERRUPT STATUS (08h), returns ST0 in AL
fdc_sense:
    mov ah, 0x08
    call fdc_out
    jc .fdc_sense_fail
    call fdc_in                 ; ST0
    jc .fdc_sense_fail
    push ax
    call fdc_in                 ; PCN (discard)
    pop ax
    clc
    ret
.fdc_sense_fail:
    stc
    ret

; =========================================================================
; IRQ handlers
; =========================================================================
irq6_handler:
    push ax
    mov byte [IRQ_FLAG], 0xFF
    mov al, 0x20
    out PIC_CMD, al
    pop ax
    iret

int08_handler:
    push ax
    mov al, 0x20
    out PIC_CMD, al
    pop ax
    iret

; =========================================================================
; Disk Base Table (DBT) -- needed for FDC timing parameters
; =========================================================================
dbt:
    db 0xDF     ; SRT=D, HUT=F
    db 0x02     ; HLT=1, DMA mode
    db 0x25     ; motor shutoff (37 ticks)
    db 0x02     ; N=2 (512 bytes/sector)
    db 0x09     ; EOT=9
    db 0x2A     ; GPL (gap length)
    db 0xFF     ; DTL
    db 0x50     ; GPL for format
    db 0xF6     ; fill byte
    db 0x0F     ; head settle (15ms)
    db 0x08     ; motor start (8 * 125ms = 1s)
