; The picoZ80's own boot ROM for a NABU: starts it from the network adapter, a floppy disk or a hard disk, in place
; of NABU's IPL ROM. Mapped at 0 by the boot menu (drivers/NABU/NabuMenu.c: menuBootRom), which puts the device in DEVICE.
; Build: python mkmenu.py (needs sjasmplus), writes include/drivers/NABU/NabuBootRom.h
; Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
;
; Written from the adapter's protocol, the disk cards' registers and what the disks' boot sectors expect; nothing in
; it is from NABU's ROMs. What it starts finds the machine as they leave it: text mode, the video memory clear, the PSG's
; ports set up, the ROM out, interrupts off; a program from the adapter at 140Dh, entered at 140Fh; a disk's first
; sector at C000h, entered there.
;
; ESC or the joystick's button goes back to the menu at any time. Everything is tried again until it works.

        DEVICE NOSLOT64K

P_CTRL  EQU 00h         ; bit 0: the ROM out, bit 1: the NABU's picture, not the TV's
P_BACK  EQU 2Dh         ; A5h: back to the picoZ80's menu
P_PSGD  EQU 40h
P_PSGA  EQU 41h
P_HCCA  EQU 80h
P_KBDD  EQU 90h
P_KBDC  EQU 91h
P_VDPD  EQU 0A0h
P_VDPC  EQU 0A1h

NAMES   EQU 1800h
PATS    EQU 0800h

; RAM: all between the ROM and the program it loads.
CRCH    EQU 1000h       ; the CRC's table: high bytes,
CRCL    EQU 1100h       ; low bytes
dest    EQU 1200h       ; where the next packet's data goes
packet  EQU 1202h       ; its number
tries   EQU 1203h
port    EQU 1204h       ; of the disk card
last    EQU 1205h       ; the packet was the last
wait    EQU 1206h       ; for an answer: seconds
saved   EQU 1210h       ; 16 bytes: what a packet's header overwrites
UNREAD  EQU 1220h       ; a line of text
STACK   EQU 13F0h
STUB    EQU 1400h       ; below the program

LOAD    EQU 140Dh       ; the program from the adapter,
ENTRY   EQU 140Fh
SECTOR  EQU 0C000h      ; a disk's first sector

HEAD    EQU 16          ; a packet's header: 11 the flags (10h: the last one), 12 its number

M_PSGA  EQU 14          ; PSG registers: the interrupt mask,
M_PSGB  EQU 15          ; the interrupt status (bit 0: one that the mask lets through)
I_RX    EQU 80h         ; a byte from the adapter,
I_TX    EQU 40h         ; room for one to it

        ORG 0
        di
        jr start
device: DB 0            ; 0 the network adapter, 1 a floppy, 2 a hard disk

start:  ld sp,STACK
        call psginit
        call screen
        ld a,2                  ; what programs may look for at the top of RAM: the control register less the ROM bit
        ld (0FFEEh),a           ; (now: a big program goes over it)
        ld a,5
        ld (0FFF8h),a
        ld a,(device)
        or a
        jp z,cable
        dec a
        jp z,floppy
        jp hard

; ---------------------------------------------------------------------------
; The network adapter
; ---------------------------------------------------------------------------
cable:  ld hl,t_cable
        ld b,8
        call say
        call crctable
connect:
        ld a,2
        ld (wait),a
        call quiet
        ld a,83h                ; reset: 10 06 E4
        call ask
        jp c,noadapter
        ld e,0E4h
        call expect
        jp c,noadapter
        ld a,82h                ; its state: is there a signal?
        call ask
        jp c,noadapter
        ld a,1
        call putb
        call getslow
        jp c,noadapter
        push af
        ld e,10h
        call expect
        ld e,0E1h
        call expect
        pop af                  ; bit 7: it wants a channel code (9F; 80 from DJ's). Without it: 1F, or 00 from DJ's
        rla
        jr nc,ready
        ld a,85h                ; 0000, which the adapters inside a PC take
        call ask
        ld hl,t_channel
        jp c,again
        xor a
        call putb
        xor a
        call putb
        ld e,0E4h
        call expect
        ld hl,t_channel
        jp c,again
ready:
        ld a,81h                ; as NABU's ROM: some adapter may wait for it
        call ask
        jr c,noadapter
        ld a,8Fh
        call putb
        ld a,5
        call putb
        ld e,0E4h
        call expect
        jr c,noadapter

        ld a,20                 ; there is one: it may have to get the program first
        ld (wait),a
        ld hl,LOAD
        ld (dest),hl
        xor a
        ld (packet),a
next:   ld a,5
        ld (tries),a
        call showpacket
retry:  call getpacket
        jr nc,good
        or a                    ; 0: it has no such thing
        ld hl,t_noprog
        jr z,again
        cp 1
        ld hl,t_toobig
        jr z,again
        call quiet
        ld hl,tries
        dec (hl)
        jr nz,retry
        ld hl,t_bad
        jr again
good:   ld hl,packet
        inc (hl)
        ld a,(last)
        or a
        jr z,next
        ld hl,ENTRY
        jp run

noadapter:
        ld hl,t_noadapter
again:  ld b,11                 ; the reason, then all of it again
        call say
        ld b,10
        call delay
        jp connect

; Ask for the packet and take it to (dest). NC: it is good, (dest) after its data. C: A = 0 the adapter has no such
; packet, 1 no room, 2 an error.
getpacket:
        ld a,84h
        call ask
        jr c,gperr
        ld a,(packet)
        call putb
        ld a,1                  ; image 000001
        call putb
        xor a
        call putb
        xor a
        call putb
        ld e,0E4h
        call expect
        jr c,gperr
        call getslow            ; 91: it comes, 90: it does not
        jr c,gperr
        push af
        ld a,10h
        call putb
        ld a,6
        call putb
        pop af
        cp 90h
        ld a,0
        scf
        ret z

        ld hl,(dest)            ; all of it, the header too, where the data goes less the header
        ld bc,-HEAD
        add hl,bc
        push hl
        ld de,saved
        ld bc,HEAD
        ldir
        pop hl
        push hl
gp1:    call getb
        jr c,gpend
        cp 10h
        jr nz,gp2
        call getb
        jr c,gpend
        cp 10h
        jr z,gp2
        cp 0E1h
        jr z,gpall
        ld a,2
        jr gpend
gp2:    ld c,a
        ld a,h
        or a
        ld a,1
        jr z,gpend              ; past FFFFh
        ld (hl),c
        inc hl
        jr gp1

gpend:  pop hl                  ; A = why; what was there before back, and C
        call unsave
        or a
        jr nz,gp5
        ld a,2
gp5:    scf
        ret
gperr:  ld a,2
        scf
        ret

gpall:  pop de                  ; DE its start, HL its end
        push hl
        or a
        sbc hl,de
        ld b,h
        ld c,l                  ; its length
        ld hl,-(HEAD+2)
        add hl,bc
        jr nc,gp6               ; too short to be one
        push de
        pop hl
        call crc                ; over the data and its CRC: always the same
        jr nz,gp6
        push de
        pop ix
        ld a,(packet)
        cp (ix+12)
        jr nz,gp6
        ld a,(ix+11)
        and 10h
        ld (last),a
        ex de,hl
        call unsave
        pop hl
        dec hl                  ; less the CRC
        dec hl
        ld (dest),hl
        or a
        ret
gp6:    ex de,hl
        pop af
        push hl
        ld a,2
        jr gpend

unsave: push af
        ex de,hl
        ld hl,saved
        ld bc,HEAD
        ldir
        pop af
        ret

; A command: 10 06 is its answer. C: not.
ask:    call putb
        ld e,10h
        call expect
        ret c
        ld e,6
; E: the byte that has to come. C: another, or none.
expect: push de
        call getslow
        pop de
        ret c
        cp e
        ret z
        scf
        ret

; A byte from the adapter, in A; C and A = 2: none. About a second (90 us are between two of a packet).
getb:   ld de,0
gb1:    in a,(P_PSGD)
        rra
        jr c,gb2
        dec de
        ld a,e
        or a
        call z,key
        ld a,d
        or e
        jr nz,gb1
        ld a,2
        scf
        ret
gb2:    in a,(P_HCCA)
        or a
        ret
; The same, up to (wait) seconds.
getslow:
        push bc
        ld a,(wait)
        ld b,a
gs1:    call getb
        jr nc,gs2
        djnz gs1
        ld a,2
        scf
gs2:    pop bc
        ret

; A to the adapter.
putb:   push bc
        push de
        ld c,a
        ld b,I_TX
        call mask
        ld de,0
pb1:    in a,(P_PSGD)
        rra
        jr c,pb2
        dec de
        ld a,d
        or e
        jr nz,pb1
pb2:    ld a,c
        out (P_HCCA),a
        ld b,I_RX
        call mask
        pop de
        pop bc
        ret
; The interrupts that the status is to show: B. Its register stays selected.
mask:   ld a,M_PSGA
        out (P_PSGA),a
        ld a,b
        out (P_PSGD),a
        ld a,M_PSGB
        out (P_PSGA),a
        ret

; Until nothing has come for a while.
quiet:  ld b,I_RX
        call mask
qu1:    ld de,2000h
        call gb1
        jr nc,qu1
        jp key

; The CRC-16/GENIBUS of BC bytes from HL. Z: they end in their own. DE is kept.
crc:    push de
        ld de,0FFFFh
cr1:    ld a,(hl)
        xor d
        inc hl
        push hl
        ld l,a
        ld h,high CRCH
        ld a,(hl)
        xor e
        ld d,a
        inc h
        ld e,(hl)
        pop hl
        dec bc
        ld a,b
        or c
        jr nz,cr1
        ld hl,1D0Fh             ; what is left when the inverted CRC has gone through it
        or a
        sbc hl,de
        pop de
        ret
crctable:
        ld c,0
ct1:    ld h,c
        ld l,0
        ld b,8
ct2:    add hl,hl
        jr nc,ct3
        ld a,h
        xor 10h
        ld h,a
        ld a,l
        xor 21h
        ld l,a
ct3:    djnz ct2
        ex de,hl
        ld h,high CRCH
        ld l,c
        ld (hl),d
        inc h
        ld (hl),e
        inc c
        jr nz,ct1
        ret

; ---------------------------------------------------------------------------
; A floppy disk: a WD2797, the drives' select at xFh
; ---------------------------------------------------------------------------
floppy: ld hl,t_floppy
        ld b,8
        call say
        ld d,10h
        call findcard
fl1:    call fdstop
        ld a,2                  ; drive A
        call fdsel
        call index              ; the disk is in, and turns: the start of its track goes by, twice
        call nc,index
        ld hl,t_nodisk
        jr c,flmsg
        ld b,3                  ; in three tracks, so that it finds track 0 from anywhere
fl2:    ld a,49h
        call fdcmd
        jr c,flslow
        djnz fl2
        ld a,09h                ; to track 0
        call fdcmd
        jr c,flslow
        ld a,(port)
        inc a
        ld c,a
        xor a
        out (c),a
        ld b,8                  ; tries: the motor may still be coming up to speed, a Gotek still fetching the track
fl3:    push bc
        call fdread
        pop bc
        jr z,flgood
        push af
        ld a,0D0h
        call fdcmd
        pop af
        djnz fl3
        jr flbad
flslow: ld a,0FFh               ; a step that never ended
flbad:  ld hl,t_unread          ; and the last try's status, for whoever is told of it
        ld de,UNREAD
        push de
        ld bc,t_unreade-t_unread
        ldir
        dec de
        dec de
        call hexlow
        dec de
        rrca
        rrca
        rrca
        rrca
        call hexlow
        pop hl
flmsg:  push hl
        call fdstop             ; the drive off, so that the next time starts afresh
        pop hl
        call diskerr
        jr fl1
flgood: call fdstop
        ld a,(SECTOR)           ; as a new disk has it
        cp 0E5h
        ld hl,t_nosystem
        jr z,flmsg
        jp bootsector

; A's low digit to (DE). A is kept.
hexlow: push af
        and 15
        add a,90h
        daa
        adc a,40h
        daa
        ld (de),a
        pop af
        ret

; Whatever it does stopped, no drive selected.
fdstop: ld a,0D0h
        call fdcmd
        xor a
; The drives' select: A.
fdsel:  push af
        ld a,(port)
        add a,15
        ld c,a
        pop af
        out (c),a
        ret

; Until the index hole comes and has gone: C = it did not in 2 seconds. The status must be a head command's, or D0h's.
index:  ld a,(port)
        ld c,a
        ld b,2
        ld de,0
ix1:    in a,(c)
        and 2
        jr nz,ix2
        dec de
        ld a,e
        or a
        call z,key
        ld a,d
        or e
        jr nz,ix1
        djnz ix1
        scf
        ret
ix2:    ld de,0
ix3:    in a,(c)
        and 2
        ret z                   ; (and NC)
        dec de
        ld a,d
        or e
        jr nz,ix3
        scf                     ; it does not turn, or there is no drive
        ret

; Sector 1 to SECTOR. Z: good. A = the status, FEh: it never ended.
fdread: ld a,(port)
        ld d,a
        add a,2
        ld c,a
        inc a
        ld e,a
        ld a,1
        out (c),a
        ld a,140                ; 3 seconds
        ld (wait),a
        ld a,88h
        call fdout
        ld hl,SECTOR
        ld b,0
        ld c,d
        ; Its first byte, or the end: neither may come. Once there, the byte must be taken within 32 us, 114 clocks: so
        ; 34 a look, 47 with the count. (Until 0.322 it was 85, and now and then too late: "lost data".)
fr1:    DUP 8
        in a,(c)
        rra
        jr nc,fr6
        rra
        jr c,fr3
        EDUP
        djnz fr1
        push hl                 ; every 20 ms, for longer: if the byte comes just then, the next try gets it
        ld hl,wait
        dec (hl)
        pop hl
        jr z,fr2
        call key
        jr fr1
fr2:    ld a,0FEh
        or a
        ret
fr3:    ld b,1                  ; from here B stays as it is
        ; A byte each 32 us: 82 clocks a byte here, 39 a look in vain.
fr4:    ld c,e
        ini
        inc b
        ld c,d
fr5:    in a,(c)
        rra
        jr nc,fr6
        rra
        jr nc,fr5
        jr fr4
fr6:    in a,(c)
        and 0FCh
        ret

; A to its command register; then until it is done: C = it was not in 4 seconds.
fdcmd:  call fdout
        push bc
        push de
        ld a,(port)
        ld c,a
        ld b,4
        ld de,0
fc1:    in a,(c)
        rra
        jr nc,fc2
        dec de
        ld a,e
        or a
        call z,key
        ld a,d
        or e
        jr nz,fc1
        djnz fc1
        scf
fc2:    pop de
        pop bc
        ret
fdout:  push bc
        ld b,a
        ld a,(port)
        ld c,a
        out (c),b
        ld b,20                 ; its status is good after 28 us
fo1:    djnz fo1
        pop bc
        ret

bootsector:
        ld hl,SECTOR
        jp run

; ---------------------------------------------------------------------------
; A hard disk: a WD1000
; ---------------------------------------------------------------------------
hard:   ld hl,t_hard
        ld b,8
        call say
        ld d,0E8h
        call findcard
hd1:    ld b,40                 ; not busy, and ready: 30 seconds and more, it may have to spin up
        ld de,0C040h
        call hdwait
        jr c,hdbad
        ld a,(port)
        add a,6
        ld c,a
        ld a,20h                ; drive 0, head 0, 512 bytes a sector
        out (c),a
        inc c
        ld a,15h                ; to cylinder 0
        out (c),a
        ld b,5
        ld de,0C040h
        call hdwait
        jr c,hdbad
        ld a,(port)
        add a,2
        ld c,a
        ld a,1                  ; one sector,
        out (c),a
        inc c
        xor a                   ; number 0
        out (c),a
        inc c
        out (c),a               ; of cylinder 0
        inc c
        out (c),a
        inc c
        ld a,20h
        out (c),a
        inc c
        out (c),a               ; read it
        ld b,5
        ld de,8808h             ; not busy, data
        call hdwait
        jr c,hdbad
        ld a,(port)
        ld c,a
        ld b,0
        ld hl,SECTOR
        inir
        inir
        ld b,5
        ld de,8000h
        call hdwait
        jr c,hdbad
        ld a,(port)
        add a,7
        ld c,a
        in a,(c)
        rra
        jr c,hdbad
        jr bootsector
hdbad:  ld hl,t_nohard
        call diskerr
        jr hd1

; Until its status, of the bits D, is E. C: it was not in B seconds.
hdwait: push hl
        ld a,(port)
        add a,7
        ld c,a
        ld hl,0
hw1:    in a,(c)
        and d
        cp e
        jr z,hw2
        dec hl
        ld a,l
        or a
        call z,key
        ld a,h
        or l
        jr nz,hw1
        djnz hw1
        scf
hw2:    pop hl
        ret

; (port) = that of the first option card whose port xFh reads D.
findcard:
        ld e,16                 ; looks: one may go wrong
fi0:    ld c,0CFh
        ld b,4
fi1:    in a,(c)
        cp d
        jr z,fi2
        ld a,c
        add a,10h
        ld c,a
        djnz fi1
        dec e
        jr nz,fi0
        ld hl,t_nocard
        ld b,11
        call say
fi3:    call key
        jr fi3
fi2:    ld a,c
        sub 15
        ld (port),a
        ret

diskerr:
        ld b,11
        call say
        ld b,5
        jp delay

; ---------------------------------------------------------------------------
; Start it, at HL
; ---------------------------------------------------------------------------
run:    push hl
        xor a
        ld h,a
        ld l,a
        call vaddr
        ld bc,4000h
ru1:    xor a
        out (P_VDPD),a
        dec bc
        ld a,b
        or c
        jr nz,ru1
        ld hl,vdprun
        call vdpregs
        ld b,0
        call mask
        call psginit
        ld hl,5AA5h             ; what programs may look for: that the machine has started
        ld (0FFFEh),hl
        ld hl,stub
        ld de,STUB
        ld bc,stube-stub
        ldir
        pop hl
        ld sp,0FFEEh
        jp STUB
stub:   ld a,3
        out (P_CTRL),a
        jp (hl)
stube:  ASSERT stube-stub <= LOAD-STUB

psginit:
        ld a,7                  ; its port A is an output, B an input, no sound
        out (P_PSGA),a
        ld a,7Fh
        out (P_PSGD),a
        ret

; ---------------------------------------------------------------------------
; The screen and the keys
; ---------------------------------------------------------------------------
; ESC or a joystick's button: back to the menu. Only AF is changed. Every wait has to look often: the keyboard says that
; it is alive every few seconds, over a key that was not taken.
key:    in a,(P_KBDC)
        and 2
        ret z
        in a,(P_KBDD)
        cp 27
        jr z,back
        and 0F0h                ; A0h-BFh: a joystick, 10h its button
        cp 0B0h
        ret nz
back:   ld a,0A5h
        out (P_BACK),a
        jr $

; B x 0.2 seconds, the keys looked at.
delay:  ld de,4000h
de1:    dec de
        ex (sp),hl
        ex (sp),hl
        ld a,e
        or a
        call z,key
        ld a,d
        or e
        jr nz,de1
        djnz delay
        ret

screen: ld hl,vdpoff
        call vdpregs
        ld hl,NAMES
        call vaddr
        ld bc,960
sc1:    ld a,' '
        out (P_VDPD),a
        dec bc
        ld a,b
        or c
        jr nz,sc1
        ld hl,PATS+20h*8
        call vaddr
        ld hl,font
        ld bc,96*8
sc2:    ld a,(hl)
        out (P_VDPD),a
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,sc2
        ld hl,3FFEh             ; the mark that the tests look for (mame/test.py)
        call vaddr
        ld a,'M'
        out (P_VDPD),a
        ld a,40
        out (P_VDPD),a
        ld hl,vdptext
        call vdpregs
        ld hl,t_title
        ld b,1
        call say
        ld hl,t_back
        ld b,22
        jr say

showpacket:
        ld hl,t_packet
        ld b,11
        call say
        ld hl,NAMES+11*40+8
        call vaddr
        ld a,(packet)
        inc a
        ld b,0
sp1:    cp 10
        jr c,sp2
        sub 10
        inc b
        jr sp1
sp2:    ld c,a
        ld a,b
        or a
        jr z,sp3
        add a,'0'
        out (P_VDPD),a
sp3:    ld a,c
        add a,'0'
        nop
        nop
        out (P_VDPD),a
        ret

; The text at HL (0 ends it) on row B, the rest of the row blank.
say:    push hl
        ld hl,NAMES
        ld de,40
sy1:    add hl,de
        djnz sy1
        call vaddr
        pop hl
        ld a,' '
        out (P_VDPD),a
        ld b,39
sy2:    ld a,(hl)
        or a
        jr z,sy3
        inc hl
        jr sy4
sy3:    ld a,' '
sy4:    out (P_VDPD),a
        djnz sy2
        ret

vaddr:  ld a,l
        out (P_VDPC),a
        ld a,h
        or 40h
        out (P_VDPC),a
        ret
vdpregs:
        ld bc,8*256+80h
vr1:    ld a,(hl)
        out (P_VDPC),a
        ld a,c
        out (P_VDPC),a
        inc hl
        inc c
        djnz vr1
        ret
vdpoff: DB 00h,90h,NAMES/400h,00h,PATS/800h,00h,00h,0F1h
vdptext: DB 00h,0D0h,NAMES/400h,00h,PATS/800h,00h,00h,0F1h
vdprun: DB 00h,0D0h,02h,00h,00h,00h,00h,0F5h

t_title:  DB "NABU-RP",0
t_back:   DB "ESC or the button: back to the menu",0
t_cable:  DB "Starting from the network adapter",0
t_floppy: DB "Starting from the floppy disk",0
t_hard:   DB "Starting from the hard disk",0
t_packet: DB "Packet ",0
t_noadapter: DB "No answer from the adapter",0
t_channel: DB "It wants a channel code, and not 0000",0
t_noprog: DB "The adapter has no program to load",0
t_toobig: DB "The program is too big",0
t_bad:    DB "The packets have errors",0
t_nocard: DB "No such disk card",0
t_nodisk: DB "No disk in the drive",0
t_unread: DB "The disk can't be read: 00",0
t_unreade:
t_nosystem: DB "This disk has no system to start",0
t_nohard: DB "The hard disk does not answer",0

font:   INCBIN "nabufont.bin"
        ASSERT $ <= 1000h
        DS 1000h-$,0

        SAVEBIN "nabuboot.bin",0,1000h
