; NABU persona for the picoZ80: the cartridge an MSX2 starts a disk's program from (SymbOS, or what AUTOEXEC.BAT
; runs). It makes 64K of RAM with as much of MSX-DOS 1 as such programs want; files are read by the firmware
; (NabuMsx2Disk.c), which is told at port 2F.
; GNU General Public License v3.0. Built by mkmsx2dos.py.
PORT    EQU 2Fh                 ; write: a function. Read: FF = not done, else its result
KERNEL  EQU 0E000h
CHGET   EQU 009Fh
CHSNS   EQU 009Ch
CHPUT   EQU 00A2h
INITXT  EQU 006Ch
        DEVICE NOSLOT64K
        ORG 4000h
        DB "AB"
        DW init, 0, 0, 0, 0, 0, 0
init:   LD A,80
        LD (0F3AEh),A           ; LINL40
        CALL INITXT
        LD HL,image
        LD DE,KERNEL
        LD BC,kend-KERNEL
        LDIR
        JP KERNEL
image:
        PHASE KERNEL
        JP start
        NOP
; What the firmware gets, at KERNEL + 4.
pde:    DW 0
phl:    DW 0
pbc:    DW 0

start:  DI
        LD SP,KERNEL
        LD A,0FFh               ; RAM everywhere
        OUT (0A8h),A
        LD HL,0
        LD DE,1
        LD BC,0FFh
        LD (HL),0
        LDIR
        LD HL,jumps             ; JPs at 0, 5, 0C, 14, 1C, 24, 30, 38
.jump:  LD E,(HL)
        INC HL
        LD D,0
        LD A,E
        INC A
        JR Z,.jumped
        LD A,0C3h
        LD (DE),A
        INC DE
        LDI
        LDI
        JR .jump
.jumped:
        LD HL,0F368h            ; MSX-DOS's in page 3: F368-F37A hooks, not used (RET), F37D the BDOS.
        LD DE,0F369h            ; A BIOS of a real MSX leaves what was in the RAM there.
        LD BC,0F37Dh-0F368h-1
        LD (HL),0C9h
        LDIR
        LD A,0C3h
        LD (0F37Dh),A
        LD HL,bdos
        LD (0F37Eh),HL
        LD HL,0101h             ; one drive, in slot 1
        LD (0FB21h),HL
        LD HL,0
        LD (0FB23h),HL
        LD (0FB25h),HL
        LD (0FB27h),HL
        EI
        LD DE,100h
        LD C,0F0h               ; load it
        CALL bdos
        LD DE,noload
        OR A
        JR NZ,fail
        LD HL,exit
        PUSH HL
        JP 100h

jumps:  DB 0
        DW exit
        DB 5
        DW bdos
        DB 0Ch
        DW rdslt
        DB 14h
        DW wrslt
        DB 1Ch
        DW calslt
        DB 24h
        DW enaslt
        DB 30h
        DW callf
        DB 38h
        DW kint
        DB 0FFh

exit:   LD SP,KERNEL
        LD DE,ended
fail:   CALL print
stop:   EI
        HALT
        JR stop

; The BIOS's, in page 0 only: a program may be in page 1, and its hooks there.
kint:   PUSH AF
        IN A,(0A8h)
        PUSH AF
        AND 0FCh
        OUT (0A8h),A
        CALL 38h
        DI
        POP AF
        OUT (0A8h),A
        POP AF
        EI
        RET

; The slots are not expanded. A = slot, H = address: E = A8 with its page in that slot, B = A8 now.
slotv:  AND 3
        LD E,A
        LD D,3
        LD A,H
        RLCA
        RLCA
        AND 3
        JR Z,.at
        LD B,A
.move:  SLA E
        SLA E
        SLA D
        SLA D
        DJNZ .move
.at:    IN A,(0A8h)
        LD B,A
        LD A,D
        CPL
        AND B
        OR E
        LD E,A
        RET

; A = slot, HL = address
rdslt:  DI
        PUSH BC
        PUSH DE
        CALL slotv
        LD A,E
        OUT (0A8h),A
        LD E,(HL)
        LD A,B
        OUT (0A8h),A
        LD A,E
        POP DE
        POP BC
        RET

; A = slot, HL = address, E = the byte
wrslt:  DI
        PUSH BC
        PUSH DE
        LD C,E
        CALL slotv
        LD A,E
        OUT (0A8h),A
        LD (HL),C
        LD A,B
        OUT (0A8h),A
        POP DE
        POP BC
        RET

; A = slot, H = address
enaslt: DI
        PUSH BC
        PUSH DE
        CALL slotv
        LD A,E
        OUT (0A8h),A
        POP DE
        POP BC
        RET

; IYH = slot, IX = address
calslt: EX AF,AF'
        EXX
        PUSH IY
        POP AF
        PUSH IX
        POP HL
        CALL slotv
        LD A,B
        PUSH AF
        LD A,E
        OUT (0A8h),A
        EXX
        EX AF,AF'
        CALL jpix
        EX AF,AF'
        POP AF
        OUT (0A8h),A
        EX AF,AF'
        RET

; RST 30h, then the slot and the address
callf:  EX (SP),HL
        PUSH AF
        PUSH DE
        LD A,(HL)
        PUSH AF
        POP IY
        INC HL
        LD E,(HL)
        INC HL
        LD D,(HL)
        INC HL
        PUSH DE
        POP IX
        POP DE
        POP AF
        EX (SP),HL
        JR calslt

bdos:   LD A,C
        OR A
        JP Z,exit
        CP 62h                  ; MSX-DOS 2's exit, with a code
        JP Z,exit
        CP 6
        JR Z,dcio
        CP 1
        JR Z,conin
        CP 7
        JR Z,conin
        CP 8
        JR Z,conin
        CP 2
        JR Z,conout
        CP 9
        JR Z,print
        CP 0Bh
        JR Z,const
        CP 6Fh
        JR Z,version
        LD (pde),DE
        LD (phl),HL
        LD (pbc),BC
        LD A,C
        OUT (PORT),A
.wait:  IN A,(PORT)
        INC A
        JR Z,.wait
        DEC A
        CP 0FEh                 ; that is FF
        JR NZ,.done
        INC A
.done:  LD HL,(phl)
        RET

dcio:   LD A,E                  ; FF: a key or 0, else E out
        INC A
        JR NZ,conout
        LD IX,CHSNS
        CALL bios
        LD A,0
        LD L,A
        RET Z
        JR conin

version:
        XOR A
        LD BC,100h
        LD D,B
        LD E,C
        RET

conin:  LD IX,CHGET
        JR bios1
const:  LD IX,CHSNS
        CALL bios1
        LD A,0
        LD L,A
        RET Z
        DEC A
        LD L,A
        RET
conout: LD A,E
putc:   LD IX,CHPUT
bios1:  CALL bios
        LD L,A
        LD H,0
        RET

print:  LD A,(DE)
        CP '$'
        RET Z
        PUSH DE
        CALL putc
        POP DE
        INC DE
        JR print

; Call the BIOS at IX
bios:   PUSH BC
        PUSH DE
        PUSH IY
        EX AF,AF'
        IN A,(0A8h)
        PUSH AF
        AND 0F0h
        OUT (0A8h),A
        EX AF,AF'
        CALL jpix
        EX AF,AF'
        POP AF
        OUT (0A8h),A
        EX AF,AF'
        POP IY
        POP DE
        POP BC
        EI
        RET
jpix:   JP (IX)

noload: DB "The disk cannot be read.$"
ended:  DB 13,10,"Reset the NABU to go back to its menu.$"
kend:
        DEPHASE
        DISPLAY "kernel ", /H, kend-KERNEL
        SAVEBIN "msx2dos.bin",4000h,image+(kend-KERNEL)-4000h
