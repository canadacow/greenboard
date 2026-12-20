; test_fdc_multi.asm -- 1-sector + 2-sector FDC read via GLABIOS INT 13h
;
; Loaded at 0100:0100 (physical 0x01100). DS=0 after setup.
;
; This test installs the GLABIOS INT 13h handler (and every subroutine
; it calls) translated line-for-line from MASM to NASM, then invokes:
;   1. INT 13h AH=00        -- reset FDC
;   2. INT 13h AH=02, AL=01 -- read 1 sector (boot sector)
;   3. INT 13h AH=02, AL=02 -- read 2 sectors
;
; Configuration matches default GLABIOS build:
;   FDC_ENABLE=1, FDC_ADV_SEEK=1, FDC_HLT_WAIT=1, FDC_ZERO_BDA=0,
;   FDC_ERR_SEC_CT=0, MUSHROOM_HACK=0, UNSAFE_FLOPPY=0, CPU=8088
;
; Results at 0x0500+:
;   -- Single-sector read --
;   [0500] = AH after 1-sector read (0x00 = success)
;   [0502] = AL after 1-sector read (sectors transferred, expect 1)
;   [0504] = first word of sector 1 (boot sector JMP: expect 0x__EB)
;   -- Multi-sector read --
;   [0510] = AH after 2-sector read (0x00 = success)
;   [0512] = AL after 2-sector read (sectors transferred, expect 2)
;   [0514] = first word of sector 1 (boot sector JMP: expect 0x__EB)
;   [0516] = first word of sector 2 (FAT: expect 0xFFFD)
;   [0518] = BDA FD_LAST_OP after call
;   [051A] = BDA FDC_LAST_ST[0] (ST0) after call
;   [051C] = BDA FDC_LAST_ST[1] (ST1) after call

; @name FDC multi-sector (GLABIOS INT 13h wholesale)
; @expect 0500 0000 AH=0 (1-sector) success
; @expect 0502 0001 AL=1 (1-sector) sectors read
; @expect 0510 0000 AH=0 (2-sector) success
; @expect 0512 0002 AL=2 (2-sector) sectors read
; @expect 051C 0000 ST1 no errors
; @dump 0504 1-sec sector 1 word 0
; @dump 0514 2-sec sector 1 word 0
; @dump 0516 2-sec sector 2 word 0
; @dump 0518 FD_LAST_OP
; @dump 051A ST0

cpu 8086
org 0x0100

; =====================================================================
; I/O port constants (from GLABIOS)
; =====================================================================
%define FDC_CTRL   0x3F2          ; DOR - Digital Output Register
%define FDC_STAT   0x3F4          ; MSR - Main Status Register
%define FDC_DATA   0x3F5          ; FIFO - Data Register
%define PIC_P0     0x20           ; 8259A command port
%define PIC_P1     0x21           ; 8259A data port
%define PIT_CH0    0x40           ; PIT counter 0
%define PIT_CTRL   0x43           ; PIT control word
%define DMA_MODE   0x0B
%define DMA_FF     0x0C
%define DMA_MASK   0x0A
%define DMA_2_A    0x04           ; ch2 base address
%define DMA_2_C    0x05           ; ch2 count
%define DMA_P_C2   0x81           ; ch2 page register

; =====================================================================
; BDA offsets (DS = 0x0040 inside INT 13h)
; =====================================================================
%define BDA_SEG      0x0040
%define FD_CAL_ST    0x3E         ; calibration status + FWIF (bit 7)
%define FD_MOTOR_ST  0x3F         ; motor status
%define FD_MOTOR_CT  0x40         ; motor shutoff counter
%define FD_LAST_OP   0x41         ; last operation result
%define FDC_LAST_ST  0x42         ; 7 result bytes (ST0..N)
%define FD_TRACK     0x94         ; 4 bytes: current cylinder per drive
%define TIMER_LO     0x6C         ; timer tick low word

; =====================================================================
; FDC constants
; =====================================================================
%define FDC_CMD_SPEC   0x03
%define FDC_CMD_WR     0x05
%define FDC_CMD_RD     0x06
%define FDC_CMD_RECAL  0x07
%define FDC_CMD_SENSE  0x08
%define FDC_CMD_SEEK   0x0F
%define FDC_CMD_FMT    0x0D

%define FDC_ST_OK      0x00
%define FDC_ST_TIMEOUT 0x80
%define FDC_ST_ERR_FDC 0x20
%define FDC_ST_ERR_SEEK 0x40
%define FDC_ST_DMA_64K 0x09
%define FDC_ST_DMA_OVR 0x08
%define FDC_ST_ERR_SEC 0x04
%define FDC_ST_ERR_CRC 0x10
%define FDC_ST_ERR_WP  0x03
%define FDC_ST_ERR_MARK 0x02

; MSR bits
%define MSR_RQM   0x80
%define MSR_DIO   0x40
%define MSR_FDRW  0x10

; DOR bits
%define FDDMA  0x08              ; DMA/IRQ enable
%define FDCEN  0x04              ; FDC enable (not reset)

; ST0 bits
%define ST0CS  0xC0              ; command status (bits 7:6)
%define ST0_SEEK_END 0x20        ; seek end

; Motor status bits
%define FWIF   0x80              ; working interrupt flag (in FD_CAL_ST)
%define FWRT   0x80              ; write operation (in FD_MOTOR_ST)
%define FMOT   0x0F              ; motor-on bits (in FD_MOTOR_ST)

; DMA buffer
%define DMA_BUF    0x3000        ; physical address (page 0)
%define DMA_PAGE   0x00

; Test results (DS=0 for these)
; -- 1-sector read results --
%define R1_AH    0x0500
%define R1_AL    0x0502
%define R1_DATA1 0x0504
; -- 2-sector read results --
%define R2_AH    0x0510
%define R2_AL    0x0512
%define R2_DATA1 0x0514
%define R2_DATA2 0x0516
%define R2_LASTOP 0x0518
%define R2_ST0   0x051A
%define R2_ST1   0x051C

; =====================================================================
; ENTRY POINT -- set up hardware, BDA, IVT, then INT 13h
; =====================================================================
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    ; Zero result area
    mov di, R1_AH
    mov cx, 32
    rep stosw

    ; Zero DMA buffer (2 sectors = 1024 bytes)
    mov di, DMA_BUF
    mov cx, 512
    rep stosw

    ; Initialize BDA (segment 0, offsets 0x400+)
    mov byte [0x043E], 0x00     ; FD_CAL_ST: all drives need recal, no FWIF
    mov byte [0x043F], 0x00     ; FD_MOTOR_ST: no motors running
    mov byte [0x0440], 0xFF     ; FD_MOTOR_CT: max
    mov byte [0x0441], 0x00     ; FD_LAST_OP: clear
    ; FDC_LAST_ST[0..6] = 0
    mov di, 0x0442
    mov cx, 7
    xor al, al
    rep stosb
    ; FD_TRACK[0..3] = 0
    mov word [0x0494], 0x0000
    mov word [0x0496], 0x0000

    ; ---- Install IVT entries ----
    ; INT 08h = PIT timer tick (IRQ0)
    mov word [0x08*4],   int_08_handler
    mov word [0x08*4+2], 0x0100

    ; INT 0Eh = floppy IRQ6 (GLABIOS INT_0E)
    mov word [0x0E*4],   INT_0E
    mov word [0x0E*4+2], 0x0100

    ; INT 13h = disk services (GLABIOS INT_13)
    mov word [0x13*4],   INT_13
    mov word [0x13*4+2], 0x0100

    ; INT 1Eh = DBT pointer (disk base table)
    mov word [0x1E*4],   dbt_table
    mov word [0x1E*4+2], 0x0100

    ; ---- Initialize PIC: edge, single, ICW4, base 8 ----
    mov al, 0x13
    out PIC_P0, al
    mov al, 0x08
    out PIC_P1, al
    mov al, 0x01
    out PIC_P1, al
    mov al, 0b10111110          ; unmask IRQ0 (timer) + IRQ6 (floppy)
    out PIC_P1, al

    ; ---- Initialize PIT ch0: mode 3, divisor 0 (65536) = ~18.2 Hz ----
    mov al, 0x36
    out PIT_CTRL, al
    mov al, 0x00
    out PIT_CH0, al
    out PIT_CH0, al

    ; ---- First: INT 13h AH=00 to reset FDC ----
    mov ah, 0x00
    mov dl, 0x00
    int 0x13

    ; ---- Read 1 sector: INT 13h AH=02, AL=01 ----
    xor ax, ax
    mov es, ax
    mov bx, DMA_BUF
    mov ch, 0                   ; cylinder 0
    mov cl, 1                   ; sector 1
    mov dh, 0                   ; head 0
    mov dl, 0                   ; drive 0
    mov ax, 0x0201              ; AH=02 (read), AL=01 (1 sector)
    int 0x13

    ; Store 1-sector results (DS=0 from INT 13h exit)
    xor bx, bx
    mov ds, bx
    mov bl, ah
    xor bh, bh
    mov [R1_AH], bx             ; AH = status
    xor ah, ah
    mov [R1_AL], ax             ; AL = sectors
    mov ax, [DMA_BUF]
    mov [R1_DATA1], ax          ; first word of boot sector

    ; ---- Read 2 sectors: INT 13h AH=02, AL=02 ----
    xor ax, ax
    mov es, ax
    mov bx, DMA_BUF
    mov ch, 0                   ; cylinder 0
    mov cl, 1                   ; sector 1
    mov dh, 0                   ; head 0
    mov dl, 0                   ; drive 0
    mov ax, 0x0202              ; AH=02 (read), AL=02 (2 sectors)
    int 0x13

    ; Store 2-sector results (DS=0 from INT 13h exit)
    xor bx, bx
    mov ds, bx
    mov bl, ah
    xor bh, bh
    mov [R2_AH], bx             ; AH = status
    xor ah, ah
    mov [R2_AL], ax             ; AL = sectors

    ; DMA buffer contents
    mov ax, [DMA_BUF]
    mov [R2_DATA1], ax
    mov ax, [DMA_BUF + 512]
    mov [R2_DATA2], ax

    ; BDA fields
    mov al, [0x0441]            ; FD_LAST_OP
    xor ah, ah
    mov [R2_LASTOP], ax
    mov al, [0x0442]            ; ST0
    mov [R2_ST0], ax
    mov al, [0x0443]            ; ST1
    mov [R2_ST1], ax

    cli
    int3

; #####################################################################
;
; GLABIOS INT 13h -- wholesale translation from MASM to NASM
;
; Every procedure below is a line-for-line translation of GLABIOS.ASM.
; Comments reference original line numbers.
;
; #####################################################################

; =====================================================================
; INT_0E -- IRQ6 floppy disk interrupt (GLABIOS line 8593)
; =====================================================================
INT_0E:
    sti                                 ; line 8594
    push ax                             ; line 8595
    push ds                             ; line 8596
    xor ax, ax                          ; line 8597
    mov ds, ax                          ; line 8598 (DS = 0, absolute addr)
    or byte [0x043E], FWIF              ; line 8600: OR FD_CAL_ST_ABS, MASK FWIF
    mov al, 0x20                        ; line 8601: EOI
    out PIC_P0, al                      ; line 8602
    pop ds                              ; line 8603
    pop ax                              ; line 8605
    iret                                ; line 8606

; =====================================================================
; INT_13 -- Disk BIOS entry (GLABIOS line 7624)
; =====================================================================
INT_13:
    sti                                 ; line 7626
    cld                                 ; line 7627
    push ds                             ; line 7628: PUSHX DS, DI
    push di
    mov di, BDA_SEG                     ; line 7629
    mov ds, di                          ; line 7630: DS = 0x0040
    inc di                              ; line 7631: DI = 0x0041 = FD_LAST_OP
    and byte [FD_MOTOR_ST], ~FWRT       ; line 7632: clear write flag
    cmp ah, 1                           ; line 7633
    je INT_13_1                         ; line 7634
    push dx                             ; line 7635: PUSHX DX, CX, BX
    push cx
    push bx
    mov byte [di], FDC_ST_OK            ; line 7636: FD_LAST_OP = 0
    ; FDC_ENABLE=1
    jb INT_13_0                         ; line 7638: AH < 1 → AH=0 → reset
    cmp dl, 3                           ; line 7639
    ja INT_13_BAD_CMD                   ; line 7640
    cmp ah, 6                           ; line 7641
    jb INT_13_2_5                       ; line 7642: AH=2..5
INT_13_BAD_CMD:
    inc byte [di]                       ; line 7645: FD_LAST_OP = 1 (bad cmd)
INT_13_DONE:
    mov ah, [di]                        ; line 7647: AH = FD_LAST_OP
INT_13_SET_MOTOR_CT:
    xchg ax, bx                        ; line 7649: save AL
    mov al, 2                           ; DBT.FMCT index = 2
    call INT_1E_PARAM                   ; line 7651: AL = shutoff count (37)
    mov [FD_MOTOR_CT], al               ; line 7652
    xchg ax, bx                        ; line 7653: restore AL
INT_13_EXIT:
    pop bx                              ; line 7655: POPX BX, CX, DX
    pop cx
    pop dx
INT_13_EXIT_1:
    pop di                              ; line 7657: POPX DI, DS
    pop ds
    cmp ah, FDC_ST_OK+1                 ; line 7658: CF = AH < 1
    cmc                                 ; line 7659: CF = !(AH < 1) = AH >= 1
    retf 2                              ; line 7660: IRET_F (return, drop flags)

; =====================================================================
; INT_13_1 -- Get status (line 7776)
; =====================================================================
INT_13_1:
    mov al, [di]                        ; FD_LAST_OP (DI=0x41 from entry, but
                                        ; DS not set to BDA seg yet for AH=1 path?
                                        ; Actually DS=BDA and DI=0x41 from INT_13 entry)
    mov ah, al
    jmp INT_13_EXIT_1

; =====================================================================
; INT_13_0 -- Reset (line 7697)
; =====================================================================
INT_13_0:
    mov dx, FDC_CTRL                    ; line 7698
    cli                                 ; line 7699
    mov al, [FD_MOTOR_ST]               ; line 7700
    mov ch, al                          ; line 7701
    and al, FMOT                        ; line 7702: isolate motor bits
    jz INT_13_0_2                       ; line 7703: no motors on
    ; Convert motor flags to drive number
    shr al, 1                           ; line 7709
    test al, 0x04                       ; line 7710: FMOT3 >> 1 = bit 2
    jz .no_drv3                         ; line 7711
    mov al, 3                           ; line 7712
.no_drv3:
    ; 8088 path (not V20): SHL CH, CL=4; OR AL, CH
    mov cl, 4                           ; line 7719
    shl ch, cl                          ; line 7720
    or al, ch                           ; line 7721

INT_13_0_2:
    or al, FDDMA                        ; line 7730: enable DMA, reset held
    out dx, al                          ; line 7731
    mov [FD_CAL_ST], ah                 ; line 7732: flag all drives for recal (AH=0)
    ; Re-enable FDC
    or al, FDCEN                        ; line 7738
    out dx, al                          ; line 7739
    sti                                 ; line 7740
    call FDC_WAIT_SENSE                 ; line 7741
    jc .reset_bad                       ; line 7742
    cmp al, 0xC0                        ; line 7743: FDC_ST0 <11B> = 0xC0
    jz .reset_done                      ; line 7744
.reset_bad:
    mov ah, FDC_ST_ERR_FDC              ; line 7746
.reset_done:
    mov [di], ah                        ; line 7748: FD_LAST_OP = AH
    jnz INT_13_SET_MOTOR_CT             ; line 7749: exit on error
    ; SPECIFY
    mov al, FDC_CMD_SPEC                ; line 7754
    call FDC_SEND                       ; line 7755
    jc INT_13_0_DONE                    ; line 7756
    mov al, 0                           ; DBT.SRT index = 0
    call FDC_SEND_PARAM                 ; line 7758
    jc INT_13_0_DONE
    mov al, 1                           ; DBT.HLT_ND index = 1
    call FDC_SEND_PARAM                 ; line 7761
INT_13_0_DONE:
    mov al, 0                           ; line 7767: 0 sectors read
    jmp INT_13_DONE                     ; line 7768

; =====================================================================
; DMA boundary error (line 7785)
; =====================================================================
FDC_DMA_BOUND:
    or byte [di], FDC_ST_DMA_64K       ; line 7786
    stc                                 ; line 7787
    jmp FDC_INIT_DMA_EXIT              ; line 7788

; =====================================================================
; INT_13_2_5 -- Read/Write/Verify/Format (line 7826)
; =====================================================================
INT_13_2_5:
    xchg al, ah                        ; line 7827: AL=func, AH=sectors
    push ax                             ; line 7828
    push dx                             ; line 7829
    ; DMA mode byte
    mov dh, 0x46                        ; line 7834: DMA read
    cmp al, 2                           ; line 7835
    je .setup_dma                       ; line 7836
    mov dh, 0x42                        ; line 7837: DMA verify
    cmp al, 4                           ; line 7838
    je .setup_dma                       ; line 7839
    mov dh, 0x4A                        ; line 7840: DMA write/format
    or byte [FD_MOTOR_ST], FWRT         ; line 7841
.setup_dma:
    mov al, dh                          ; line 7843: AL = DMA mode
    call FDC_SEEK                       ; line 7844
    jc INT_13_2_5_seek_err               ; line 7845

; ---- FDC_INIT_DMA (line 7892) ----
    push cx                             ; line 7893
    out DMA_MODE, al                    ; line 7894: write DMA mode
    xor al, al                          ; line 7895: AX = sectors * 256
    xchg ax, cx                         ; line 7896: CX = sectors*256, AX = scratch
    mov al, 3                           ; DBT.FBPS index = 3
    call INT_1E_PARAM                   ; line 7898: AL = 2 (512 bytes)
    xchg ax, cx                         ; line 7899: AX = sectors*256, CL = shift
    shr ax, 1                           ; line 7900
    shl ax, cl                          ; line 7901: AX = byte count
    dec ax                              ; line 7902: AX = count - 1
    mov dx, es                          ; line 7903
    ; 8088 path (not V20)
    mov cl, 4                           ; line 7913
    rol dx, cl                          ; line 7914
    xchg ax, cx                         ; line 7916: CX = count-1
    mov al, dl                          ; line 7917
    and dl, 0xF0                        ; line 7918
    and al, 0x0F                        ; line 7920: AL = page
    add bx, dx                          ; line 7921: BX = offset
    adc al, 0                           ; line 7922: page with carry
    mov dx, bx                          ; line 7923
    add dx, cx                          ; line 7924: check boundary
    jc FDC_DMA_BOUND                    ; line 7925
    cli                                 ; line 7926
    out DMA_FF, al                      ; line 7927: clear flip-flop
    out DMA_P_C2, al                    ; line 7928: page register
    xchg ax, bx                        ; line 7929: AL = addr low
    out DMA_2_A, al                     ; line 7930
    xchg al, ah                        ; line 7931
    out DMA_2_A, al                     ; line 7932
    xchg ax, cx                        ; line 7933: AL = count low
    out DMA_2_C, al                     ; line 7934
    xchg al, ah                        ; line 7935
    out DMA_2_C, al                     ; line 7936
    sti                                 ; line 7937
    mov al, 0x02                        ; line 7938: unmask ch2
    out DMA_MASK, al                    ; line 7939
FDC_INIT_DMA_EXIT:
    pop cx                              ; line 7941: CL=sector, CH=track
INT_13_2_5_seek_err:
    pop dx                              ; line 7943: DL=drive, DH=head
    pop ax                              ; line 7944: AL=func, AH=sectors
    jc INT_13_0_DONE                    ; line 7945: exit if error

    ; Get FDC command byte from table
    push ax                             ; line 7950
    mov bx, fdc_cmd_tbl - 2            ; line 7951: 2-indexed
    cs xlat                             ; line 7952: AL = cmd byte (CS: override!)
    pop bx                              ; line 7953: BL=func, BH=sectors

; ---- FDC_RWVF: send command bytes (line 7965) ----
    call FDC_SEND                       ; [0] command
    jc FDC_RWV_ERR
    mov al, dh                          ; line 7967: AL = head
    shl al, 1                           ; line 7968
    shl al, 1                           ; line 7969
    or al, dl                           ; line 7970: | drive
    and al, 0x07                        ; line 7971: FC1HD | FC1DS
    call FDC_SEND                       ; [1] HD|DS
    jc FDC_RWV_ERR
    cmp bl, 5                           ; line 7974: format?
    je FDC_FORMAT

; ---- FDC_RWV: send params (line 7988) ----
    mov al, ch                          ; [2] cylinder
    call FDC_SEND
    jc FDC_RWV_ERR
    mov al, dh                          ; [3] head
    call FDC_SEND
    jc FDC_RWV_ERR
    mov al, cl                          ; [4] sector
    call FDC_SEND
    jc FDC_RWV_ERR
    mov al, 3                           ; [5] DBT.FBPS index
    call FDC_SEND_PARAM
    jc FDC_RWV_ERR
    mov al, 4                           ; [6] DBT.SPT index
    call FDC_SEND_PARAM
    jc FDC_RWV_ERR
    mov bl, al                          ; line 8004: BL = SPT
    mov al, 5                           ; [7] DBT.SGAP index
    call FDC_SEND_PARAM
    jc FDC_RWV_ERR
    mov al, 6                           ; [8] DBT.LSEC index
; ---- FDC_RWV_SEND_WAIT (line 8013) ----
FDC_RWV_SEND_WAIT:
    call FDC_SEND_PARAM                 ; line 8014
    jc FDC_RWV_ERR                      ; line 8015
    call FDC_WAIT_STATUS                ; line 8016
    ; FDC_ERR_SEC_CT=0, so no JC here -- fall through to SEC_COUNT

; ---- FDC_SEC_COUNT (line 8039) ----
FDC_SEC_COUNT:
    mov al, [FDC_LAST_ST + 5]          ; line 8040: result R (sector)
    mov dl, ch                          ; line 8041: DL = start track
    cmp dx, word [FDC_LAST_ST + 3]     ; line 8042: compare C,H
    je .sec_count_same                  ; line 8043

    ; Different head or track -- rolled over
    cmp dh, [FDC_LAST_ST + 4]          ; line 8049: same head?
    je .sec_count_diff_trk              ; line 8050
    ; Different head: sectors = (SPT - start_sec + 1) + result_sec
    sub bl, cl                          ; line 8052: BL = SPT - start_sec
    inc bl                              ; line 8053
    add al, bl                          ; line 8054
    jmp .sec_count_done                 ; line 8055
.sec_count_diff_trk:
    ; Different track: full track's worth
    add al, bl                          ; sectors = result + SPT
    sub al, cl
    inc al
    jmp .sec_count_done
.sec_count_same:
    sub al, cl                          ; line 8058: AL = end - start
.sec_count_done:
    jmp INT_13_DONE                     ; line 8065 (INT_13_2_5_EXIT)

FDC_RWV_ERR:
FDC_FORMAT_ERR:
    jmp INT_13_0_DONE                   ; line 8072: exit with AL=0

; ---- FDC_FORMAT (line 8084) ----
FDC_FORMAT:
    mov al, 3                           ; [2] DBT.FBPS
    call FDC_SEND_PARAM
    jc FDC_FORMAT_ERR
    mov al, 4                           ; [3] DBT.SPT
    call FDC_SEND_PARAM
    jc FDC_FORMAT_ERR
    mov al, 7                           ; [4] DBT.FGAP
    call FDC_SEND_PARAM
    jc FDC_FORMAT_ERR
    mov al, 8                           ; [5] DBT.FFILL
    mov cl, 1
    jmp FDC_RWV_SEND_WAIT              ; line 8096

; =====================================================================
; FDC_SEEK (line 8109)
; Input: CH=track, DL=drive, DI=FD_LAST_OP offset
; Output: CF if error
; =====================================================================
FDC_SEEK:
    push ax                             ; line 8110
    push bx                             ; line 8111
    call FDC_RECAL                      ; line 8112
    jc FDC_SEEK_ERR                     ; line 8113

    ; FDC_ADV_SEEK=1
    jnz .check_seek                     ; line 8121: recal not needed, check track
    ; Recal was done, head at track 0
    test ch, ch                         ; line 8127: dest = track 0?
    jz FDC_SEEK_SETTLE                  ; line 8128: yes, just settle
.check_seek:
    xor bh, bh                          ; line 8134
    mov bl, dl                          ; line 8135
    cmp [FD_TRACK + bx], ch             ; line 8136
    je FDC_SEEK_DONE                    ; line 8137: already there

    mov al, FDC_CMD_SEEK                ; line 8140
    call FDC_SEND                       ; line 8141
    jc FDC_SEEK_ERR
    mov al, dl                          ; line 8143: drive
    call FDC_SEND
    jc FDC_SEEK_ERR
    mov al, ch                          ; line 8146: track
    call FDC_SEND
    jc FDC_SEEK_ERR
    call FDC_WAIT_SENSE                 ; line 8149
    jc FDC_SEEK_ERR
    xor al, 0x60                        ; line 8151: FDC_ST0 <01B, 1> = 0x60
    and al, 0x60                        ; line 8152
    jz FDC_SEEK_ERR                     ; line 8153
    ; FDC_ADV_SEEK=1: save track
    mov [FD_TRACK + bx], ch             ; line 8155

FDC_SEEK_SETTLE:
    ; Head settle delay -- use PIT-based delay
    ; ARCH_TYPE != ARCH_EMU, so include settle
    push ax
    mov al, 9                           ; DBT.HDST index = 9
    call INT_1E_PARAM                   ; AL = head settle time (25ms)
    call IO_DELAY_MS                    ; delay AX ms
    pop ax
    clc                                 ; line 8167
FDC_SEEK_DONE:
    pop bx                              ; line 8169
    pop ax                              ; line 8170
    ret                                 ; line 8171

FDC_SEEK_ERR:
    or byte [di], FDC_ST_ERR_SEEK       ; line 8175
    stc
    jmp FDC_SEEK_DONE

; =====================================================================
; FDC_RECAL -- recalibrate if needed (line 8191)
; Input: DL=drive, DI=FD_LAST_OP
; Output: CF if error, ZF from calibration check
; =====================================================================
FDC_RECAL:
    push cx                             ; line 8192

; ---- FDC_MOTOR_ON (line 8205) ----
    mov cl, dl                          ; line 8206: CL = drive number
    mov ax, 0x0110                      ; line 8211: AH=run bit, AL=FDC byte
    shl ax, cl                          ; line 8212
    cli                                 ; line 8213
    mov byte [FD_MOTOR_CT], 255         ; line 8214
    mov ch, [FD_MOTOR_ST]               ; line 8215
    test ch, ah                         ; line 8216: motor already on?
    jnz .drive_started                  ; line 8217

    or al, cl                           ; line 8218: add drive select
    or al, FDDMA | FDCEN               ; line 8219
    push dx
    mov dx, FDC_CTRL                    ; line 8221
    out dx, al                          ; line 8222: turn on motor
    pop dx
    mov al, ch                          ; line 8224: AL = old motor status
    mov ch, ah                          ; line 8225: CH = run bit
    and al, ~FMOT                       ; line 8226: clear motor bits
    or al, ah                           ; line 8227: set new motor bit
    mov [FD_MOTOR_ST], al               ; line 8228
    jns .drive_started                  ; line 8229: skip spinup if not write

    ; Motor spinup delay
    sti                                 ; line 8234
    push ax
    mov al, 10                          ; DBT.FMST index = 10
    call INT_1E_PARAM                   ; line 8236: AL = startup time (4)
    call IO_WAIT_MS_125                 ; line 8237
    pop ax

.drive_started:
    and ch, FMOT                        ; line 8240: isolate motor bits
    sti                                 ; line 8241

    ; Check if recalibration needed
    test ch, [FD_CAL_ST]                ; line 8246
    jnz FDC_RECAL_DONE                  ; line 8247: already calibrated

    mov al, FDC_CMD_RECAL               ; line 8248
    call FDC_SEND                       ; line 8249
    jc FDC_RECAL_ERR
    mov al, cl                          ; line 8251: drive number
    call FDC_SEND                       ; line 8252
    jc FDC_RECAL_ERR
    call FDC_WAIT_SENSE                 ; line 8254
    jc FDC_RECAL_ERR
    xor al, 0x60                        ; line 8256
    and al, 0x60                        ; line 8257
    stc                                 ; line 8258
    jz FDC_RECAL_ERR                    ; line 8259
    or [FD_CAL_ST], ch                  ; line 8260: mark calibrated (clears CF)

    ; FDC_ADV_SEEK=1: save track 0
    xor bh, bh                          ; line 8266
    mov bl, dl                          ; line 8267
    mov [FD_TRACK + bx], bh             ; line 8268: track = 0

FDC_RECAL_ERR:
FDC_RECAL_DONE:
    pop cx                              ; line 8273
    ret                                 ; line 8274

; =====================================================================
; FDC_SEND_PARAM -- send DBT param (line 8298)
; Input: AL = DBT index
; =====================================================================
FDC_SEND_PARAM:
    call INT_1E_PARAM                   ; line 8299: AL = DBT[AL]
    ; fall through to FDC_SEND

; =====================================================================
; FDC_SEND -- send AL to FDC (line 8314)
; Output: CF=0 ok, CF=1 timeout
; =====================================================================
FDC_SEND:
    push bx                             ; line 8315
    mov bl, 1                           ; line 8316: SEND flag
    jmp short FDC_SEND_RECV             ; line 8317

; =====================================================================
; FDC_RECV -- read byte from FDC (line 8288)
; Output: AL = byte, CF=0 ok, CF=1 timeout
; =====================================================================
FDC_RECV:
    push bx                             ; line 8289
    xor bx, bx                          ; line 8290: RECV flag (BL=0)

FDC_SEND_RECV:
    mov bh, al                          ; line 8319: save byte
    push cx
    push dx                             ; line 8321

    mov cx, 5                           ; line 8326: 5-tick timeout
    mov ah, [TIMER_LO]                  ; line 8327: starting tick

.poll:
    mov dx, FDC_STAT                    ; line 8330
    in al, dx                           ; line 8331: AL = MSR
    test al, al                         ; line 8332: RQM = sign bit
    jns .timer                          ; line 8333: RQM=0, check timeout

    ; FDC ready
    inc dx                              ; line 8338: DX = 0x3F5
    test bl, bl                         ; line 8339
    jz .do_recv                         ; line 8340: jump if RECV

    ; SEND: check DIO=0
    test al, MSR_DIO                    ; line 8346
    jnz .timer                          ; line 8347: wrong direction

    ; Send
    mov al, bh                          ; line 8353
    out dx, al                          ; line 8354
    jmp short .done                     ; line 8355

.do_recv:
    ; RECV: check DIO=1
    test al, MSR_DIO                    ; line 8361
    jz .timer                           ; line 8362: wrong direction

    ; Read
    in al, dx                           ; line 8368

.done:
    xor ah, ah                          ; line 8374: success, CF=0
    jmp short .exit

.timer:
    mov al, [TIMER_LO]                  ; line 8386
    cmp al, ah                          ; line 8387
    jz .poll                            ; line 8388: same tick
    mov ah, al                          ; line 8389: new tick
    loop .poll                          ; line 8390

    ; Timeout
    mov ah, FDC_ST_TIMEOUT              ; line 8393
    or [di], ah                         ; line 8394: FD_LAST_OP |= 0x80
    stc                                 ; line 8395

.exit:
    pop dx                              ; line 8376
    pop cx
    pop bx                              ; line 8379
    ret                                 ; line 8380

; =====================================================================
; FDC_WAIT_SENSE -- wait for IRQ, SENSE, read status (line 8411)
; Output: CF if error, NZ if status error, AL = ST0
; =====================================================================
FDC_WAIT_SENSE:
    call FDC_WAIT_INT                   ; line 8412
    jc FDC_WAIT_SENSE_EXIT              ; line 8413
    mov al, FDC_CMD_SENSE               ; line 8414
    call FDC_SEND                       ; line 8415
    ; fall through to FDC_RECV_STATUS

; =====================================================================
; FDC_RECV_STATUS -- read result bytes (line 8427)
; =====================================================================
FDC_RECV_STATUS:
    jc FDC_WAIT_SENSE_EXIT              ; line 8428

; ---- FDC_RECV_ALL (line 8438) ----
    push es                             ; line 8439
    push cx                             ; line 8440
    push di                             ; line 8441: preserve DI (FD_LAST_OP)
    push dx                             ; line 8442
    mov dx, FDC_STAT                    ; line 8443
    push ds                             ; line 8444
    pop es                              ; line 8445: ES = BDA segment
    inc di                              ; line 8446: DI = FDC_LAST_ST (0x42)
    mov cx, 7                           ; line 8447: up to 7 bytes

.recv_loop:
    call FDC_RECV                       ; line 8449
    jc recv_all_done                    ; line 8450
    stosb                               ; line 8451

    ; Delay (non-turbo path)
    mov al, 10                          ; line 8459
.recv_delay:
    dec ax                              ; line 8462
    jnz .recv_delay                     ; line 8463

    ; Check FDRW
    in al, dx                           ; line 8468
    and al, MSR_FDRW                    ; line 8469
    loopnz .recv_loop                   ; line 8470

    jnz recv_all_fdc_err                ; line 8471: still busy after 7

    ; FDC_ZERO_BDA=0, skip REP STOSB

    ; Check ST0
    mov al, [FDC_LAST_ST]               ; line 8477: ST0
    test al, ST0CS                      ; line 8478

recv_all_done:
    pop dx                              ; line 8480
    pop di                              ; line 8481
    pop cx                              ; line 8482
    pop es                              ; line 8483
FDC_WAIT_SENSE_EXIT:
    ret                                 ; line 8485

recv_all_fdc_err:
    mov ah, FDC_ST_ERR_FDC              ; line 8491
    or byte [FD_LAST_OP], ah            ; line 8492: FD_LAST_OP |= err (DS=BDA)
    stc                                 ; line 8493
    jmp short recv_all_done             ; line 8494

; =====================================================================
; FDC_WAIT_STATUS -- wait + recv + error map (line 8502)
; =====================================================================
FDC_WAIT_STATUS:
    call FDC_WAIT_INT                   ; line 8503
    call FDC_RECV_STATUS                ; line 8504
    jbe .exit_ok                        ; line 8506: ZF or CF → no status error

; ---- FDC_WAIT_STATUS_ERR (line 8517) ----
    test al, 0x40                       ; line 8518: ST0 bit 6 (abnormal term)
    mov al, FDC_ST_ERR_FDC              ; line 8519
    jz .err_done                        ; line 8520: not abnormal → FDC error
    cbw                                 ; line 8521: AH = 0
    or ah, [FDC_LAST_ST + 1]           ; line 8522: AH = ST1
    jz .err_done                        ; line 8523: ST1=0, skip
    push si
    mov si, fdc_err1_map                ; line 8525
.err_map_loop:
    cs lodsb                            ; line 8527: AL = error code (but we're not
                                        ; in a separate segment -- data is in CS=0x0100)
    shl ah, 1                           ; line 8528
    ja .err_map_loop                    ; line 8529: NC and NZ → next
    pop si                              ; line 8530
.err_done:
    mov ah, al                          ; line 8532: AH = error code
    or [di], ah                         ; line 8534: FD_LAST_OP |= error
    stc                                 ; line 8535
.exit_ok:
    ret                                 ; line 8537

; =====================================================================
; FDC_WAIT_INT -- wait for FWIF (line 8615)
; Output: CF=0 success (FWIF cleared), CF=1 timeout
; =====================================================================
FDC_WAIT_INT:
    sti                                 ; line 8617
    push ax                             ; line 8618
    push cx                             ; line 8619
    mov cx, 37                          ; line 8620: 2*(1000/55)+1 = 37

.loop1:
    mov ax, [TIMER_LO]                  ; line 8622
.loop2:
    test byte [FD_CAL_ST], FWIF         ; line 8624
    jnz .ok                             ; line 8625

    hlt                                 ; line 8627 (FDC_HLT_WAIT=1)

    cmp ax, [TIMER_LO]                  ; line 8631
    jz .loop2                           ; line 8632
    loop .loop1                         ; line 8633

    ; Timeout
    or byte [di], FDC_ST_TIMEOUT        ; line 8634
    stc                                 ; line 8635
    jmp short .exit                     ; line 8636

.ok:
    and byte [FD_CAL_ST], ~FWIF         ; line 8638: clear FWIF, CF=0

.exit:
    pop cx                              ; line 8640
    pop ax                              ; line 8641
    ret                                 ; line 8642

; =====================================================================
; INT_1E_PARAM -- read DBT[AL] via INT 1Eh vector (line 8567)
; Input: AL = index
; Output: AL = byte
; =====================================================================
INT_1E_PARAM:
    push ds                             ; line 8568
    push bx                             ; line 8569
    xor bx, bx                          ; line 8570
    mov ds, bx                          ; line 8571: DS = IVT
    lds bx, [0x78]                      ; line 8573: DS:BX = INT 1Eh vector
    xlat                                ; line 8574: AL = [DS:BX+AL]
    pop bx                              ; line 8575
    pop ds                              ; line 8576
    ret                                 ; line 8578

; =====================================================================
; IO_WAIT_MS_125 -- delay AL * 125 ms (line 5833)
; =====================================================================
IO_WAIT_MS_125:
    mov ah, 125                         ; line 5834
    mul ah                              ; line 5835: AX = ms
    ; fall through to IO_DELAY_MS

; =====================================================================
; IO_DELAY_MS -- delay AX milliseconds via PIT (line 5855)
; =====================================================================
IO_DELAY_MS:
    push bx                             ; line 5856
    mov bx, 1193 * 2                    ; line 5857: ticks per ms

; ---- IO_DELAY_TICK (line 5862) ----
    push cx                             ; line 5863
    push dx                             ; line 5864
    mul bx                              ; line 5865: DX:AX = total ticks
    xchg ax, bx                        ; line 5866: DX:BX = countdown
    call .latch                         ; line 5867: AX = start
.wait_loop:
    mov cx, ax                          ; line 5869
    call .latch                         ; line 5870: AX = current
    sub cx, ax                          ; line 5871: CX = elapsed ticks
    ; MUSHROOM_HACK=0, skip
    sub bx, cx                          ; line 5886
    sbb dx, 0                           ; line 5887
    jae .wait_loop                      ; line 5888
    pop dx                              ; line 5889
    pop cx                              ; line 5890
    pop bx                              ; line 5891
    ret                                 ; line 5893

; ---- IO_WAIT_LATCH (line 5901) ----
.latch:
    mov al, 0x00                        ; line 5902: latch counter 0
    pushf                               ; line 5903
    cli                                 ; line 5904
    out PIT_CTRL, al                    ; line 5905
    in al, PIT_CH0                      ; line 5906: low byte
    mov ah, al                          ; line 5907
    in al, PIT_CH0                      ; line 5908: high byte
    popf                                ; line 5909
    xchg al, ah                        ; line 5910: AX = counter
    ret                                 ; line 5911

; =====================================================================
; INT 08h -- PIT timer tick (IRQ0)
; =====================================================================
int_08_handler:
    push ds
    push ax
    xor ax, ax
    mov ds, ax
    inc word [0x046C]                   ; TIMER.LW (absolute)
    mov al, 0x20
    out PIC_P0, al
    pop ax
    pop ds
    iret

; =====================================================================
; Data tables
; =====================================================================

; FDC command table (line 7820) -- indexed by INT 13h function - 2
fdc_cmd_tbl:
    db 0xE6                             ; 2: Read  (MT=1,MF=1,SK=1,RD=06)
    db 0xC5                             ; 3: Write (MT=1,MF=1,SK=0,WR=05)
    db 0xE6                             ; 4: Verify (same as read)
    db 0x4D                             ; 5: Format (MT=0,MF=1,SK=0,FMT=0D)

; FDC ST1 error map (line 8544)
fdc_err1_map:
    db FDC_ST_ERR_SEC                   ; 80 end of cylinder
    db FDC_ST_ERR_FDC                   ; 40 unused
    db FDC_ST_ERR_CRC                   ; 20 CRC error
    db FDC_ST_DMA_OVR                   ; 10 DMA overrun
    db FDC_ST_ERR_FDC                   ; 08 unused
    db FDC_ST_ERR_SEC                   ; 04 sector not found
    db FDC_ST_ERR_WP                    ; 02 write protect
    db FDC_ST_ERR_MARK                  ; 01 address mark not found

; Disk Base Table (line 8722) -- pointed to by INT 1Eh
; <DNB<12,15>, 0010B, 37, 2, 9, 42, 0FFH, 80, 0F6H, 25, 4>
; (SPT changed from 8 to 9 for 360K 9-sector disk)
dbt_table:
    db 0xCF                             ; [0] SRT=12, HUT=15
    db 0x02                             ; [1] HLT, DMA mode
    db 37                               ; [2] motor shutoff ticks
    db 2                                ; [3] bytes/sector (2=512)
    db 9                                ; [4] sectors per track
    db 42                               ; [5] gap length
    db 0xFF                             ; [6] data length
    db 80                               ; [7] format gap length
    db 0xF6                             ; [8] format fill byte
    db 25                               ; [9] head settle time (ms)
    db 4                                ; [10] motor startup (125ms units)
