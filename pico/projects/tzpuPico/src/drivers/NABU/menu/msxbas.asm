; NABU persona for the picoZ80: the cartridge a BASIC program is started from, with the MSX's own BIOS and BASIC.
; BASIC's line input in direct mode (H.PINL) asks the firmware (NabuMSX.c) at port 2E for a line, which it puts
; in BUF: those of the program, then RUN. Then BASIC is left as it is.
; GNU General Public License v3.0. Built by mkmsxbas.py.
PORT    EQU 2Eh                 ; read: 0 = a line is in BUF, else none
HIMEM   EQU 0FC4Ah
HPINL   EQU 0FDDBh
BUF     EQU 0F55Eh
        DEVICE NOSLOT64K
        ORG 4000h
        DB "AB"
        DW init, 0, 0, 0, 0, 0, 0
init:   LD HL,(HIMEM)           ; the hook's code, below HIMEM
        LD DE,stub-send
        ADD HL,DE
        LD (HIMEM),HL
        EX DE,HL
        PUSH DE
        LD HL,stub
        LD BC,send-stub
        LDIR
        POP DE
        LD HL,HPINL
        LD (HL),0C3h
        INC HL
        LD (HL),E
        INC HL
        LD (HL),D
        RET

stub:   IN A,(PORT)
        OR A
        RET NZ                  ; as typed
        POP HL                  ; else PINLIN returns: HL = BUF - 1, no carry
        LD HL,BUF-1
        RET
send:
        SAVEBIN "msxbas.bin",4000h,send-4000h
