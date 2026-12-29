; NABU boot menu, run by the picoZ80 in place of the IPL ROM (drivers/NABU/NabuMenu.c).
; Build: python mkmenu.py (needs sjasmplus), writes include/drivers/NABU/NabuMenuRom.h
; Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
;
; On an F18A or a PICO9918 the screen is in text mode: 40 columns, or 80 (R0 bit 2, M4) if the settings
; say so, and unlocked each position has its colours too (R50 bit 1). Characters 80h up are the same ones
; inverted, for the selection; 0-1Fh and 80h-9Fh are icons, two characters each (mkmenu.py). The glyphs
; come from the driver (C_FONT). On a TMS9918A, whose text mode has one pair of colours, it is a bitmap
; (Graphics II): the text and its colours are in RAM as in video memory, and rows that changed are drawn
; into it 6 dots a character, each 8-dot cell in the colours of what is on it (render).

        DEVICE NOSLOT64K

; NABU hardware
P_CTRL  EQU 00h
P_PSGD  EQU 40h
P_PSGA  EQU 41h
P_KBDD  EQU 90h
P_KBDC  EQU 91h
P_VDPD  EQU 0A0h
P_VDPC  EQU 0A1h

; picoZ80 menu ports (NabuMenu.h)
P_CMD   EQU 30h         ; write: command, read: status
P_DATA  EQU 31h         ; write: argument bytes, read: result stream
C_OPEN  EQU 1
C_ENTER EQU 2
C_UP    EQU 3
C_ENTRY EQU 4
C_INFO  EQU 5
C_HCCA  EQU 6
C_FILE  EQU 7
C_LAST  EQU 8
C_ERR   EQU 9
C_ROM   EQU 10
C_POS   EQU 11
C_TOP   EQU 12
C_SEEK  EQU 13
C_PROG  EQU 1Bh         ; how far the reading of a folder is
C_STOP  EQU 1Ch         ; no more of it
C_FIND  EQU 14
C_GO    EQU 0Fh
C_CFG   EQU 10h
C_SET   EQU 11h         ; [0, columns], [1, autoboot seconds], [2-4, 1/FFh] FM sound, MSX2 Z80, VDP: next/before;
                        ; [5, n] the text of row n of those three (stream, 0 ended)
C_FONT  EQU 12h         ; [n]: 128 bytes of the glyphs from n x 128
C_HW    EQU 13h         ; the hardware found: two lines
C_PHYS  EQU 14h         ; [n]: boot physical device n (0 the floppy card, 1 the hard disk card, 2 RomWBW)
C_RESUME EQU 16h        ; 1: a program was booted from the browser, or the screensaver started there: back to it
C_PAGE  EQU 17h         ; row 0 of the browser: the title, the folder, "n/m" of the selection
C_NAP   EQU 19h         ; the menu program (menu.nap), or what it asked for: a job, then GO; failed: this menu
                        ; (stream 3: the card is not ready, ask again)
C_NET   EQU 1Ah         ; Network files: its program (a job), then GO
C_UNZIP EQU 18h         ; U: a .zip at the cursor unpacked to a folder (a job); else as FIND of "u"
C_SAVER EQU 15h         ; [0,0]: its seconds (16 bit, 0 = none), minutes, name; [1,m] the minutes; [2,1/FFh] the next
                        ; or previous; [3,0] boot it
C_ITEMS EQU 1Dh         ; the main menu's lines (NabuMenuFav.inl): [cursor, last]; the cursor, how many, its kind
C_ITEM  EQU 1Eh         ; [row]: 0, text; or 1/2 (with the cursor), icon, text
C_FAV   EQU 1Fh         ; the favourite with the cursor (a job)
C_STAR  EQU 20h         ; [entry]: on the main menu (a job)
C_MMKEY EQU 21h         ; [key]: the Main menu page of the Settings (a job): 1 back, 2 to the browser
C_MMROW EQU 22h         ; [row]: its colours, text
ST_OK   EQU 0
ST_BUSY EQU 1
ST_ERR  EQU 2

NAMES40 EQU 1800h       ; where the tests look (mame/test.py)
NAMES80 EQU 1000h       ; on a 4K boundary, as a locked F18A has it
PATS    EQU 0800h
COLT    EQU 2000h       ; colours of each position, on an F18A or a PICO9918
SAT     EQU 3B00h
SELC    EQU 71h         ; the selection: cyan, the text black
NORMC   EQU 0F1h        ; the rest: white on black (0 would be the backdrop for both)
ERRC    EQU 91h         ; a message: light red
TITC    EQU 0B1h        ; the title: light yellow
HWC     EQU 0E1h        ; the hardware: grey
HWROW   EQU 20          ; CPU, RAM, video, slots: rows 20-23
SDROW   EQU 18          ; the SD card's state, the autoboot countdown
MAINMSG EQU 19          ; the main screen's messages
MARK    EQU 3FFEh       ; 'M' and the columns while the menu is on screen, for the tests
ROWS    EQU 22          ; entries per browser page (NMENU_ROWS): rows 1-22
TOPROW  EQU 1
MSGROW  EQU 23          ; the browser's errors
TRAMP   EQU 0F000h      ; trampoline, clear of every ROM
STUB    EQU 1400h       ; the same below the segment: the menu ROM is 5K
TXT     EQU 4000h       ; a TMS9918A's: the text, 40 x 24,
COLR    EQU 4400h       ; its colours (both on 1K boundaries: the offset is the address's low 10 bits),
DIRTY   EQU 47C0h       ; the rows that changed: 1 the text, 2 the colours,
FONTR   EQU 4800h       ; the glyphs, as the patterns of text mode (also on an F18A, before they go there),
ROWBUF  EQU 5000h       ; a row of the bitmap: 32 cells of 8 bytes

K_UP    EQU 1
K_DOWN  EQU 2
K_LEFT  EQU 3
K_RIGHT EQU 4
K_OK    EQU 13
K_BACK  EQU 27

; variables
        ORG 0C000h
vars:
attr    DB 0            ; ORed into characters: 80h = inverse
pcnt    DB 0            ; how many putc wrote (it follows attr)
sel     DB 0            ; main menu selection
sdst    DB 0            ; SD state: ST_BUSY while reading, ST_OK, ST_ERR
opened  DB 0            ; an OPEN is outstanding
frames  DB 0
second  DB 0            ; set once a second, cleared by the reader
cdown   DB 0            ; autoboot countdown, 0 = off
tmout   DB 0
last    DB 0            ; saved choice: 0 none
rkey    DB 0            ; the direction held, 0 none,
rcnt    DB 0            ; frames until it comes again
joyold  DB 0
btn2    DB 0            ; frames in which more of button 2's codes are the same press
cols    DB 0            ; 40 or 80
wide    DB 0            ; 80 columns can be shown
count   DW 0
top     DW 0
bsel    DW 0
idx     DW 0
names   DW 0            ; name table
ltop    DW 0            ; the list on screen: its top (0FFFFh: draw it all),
lsel    DW 0            ; and the selection
rowno   DB 0
icon    DB 0
plen    DB 0            ; paint: how many positions,
pcol    DB 0            ; their colours
ssel    DB 0            ; settings: which one
bmp     DB 0            ; a TMS9918A: the bitmap
colt    DW 0            ; where the colours of the positions are
cur     DW 0            ; the bitmap: where the next character goes in RAM, 0 = to the VDP
ccnt    DB 0            ; how many of its row are left,
crow    DB 0            ; which row
lin     DB 0            ; render: the line of the row,
rrow    DB 0            ; the row,
rofs    DW 0            ; its offset
rflg    DB 0            ; what changed in it: 1 the text, 2 the colours
srcp    DW 0            ; the next character
kin     DB 0            ; the keys' queue: in,
kout    DB 0            ; out,
kq      DS 16           ; the keys
phys    DB 0            ; the physical devices to boot: bit 0 the floppy card, 1 the hard disk card, 2 RomWBW
nitems  DB 0            ; main menu items,
kind    DB 0            ; the kind of the one with the cursor
pickm   DB 0            ; the browser chooses a favourite for the Settings
vtitle  DS 40           ; the main menu's title (C_HW): at most 37 and its 0
idle    DW 0            ; seconds without a key
svsec   DW 0            ; the screensaver starts after so many, 0 = none
svmin   DB 0            ; its minutes, as the Settings show them
inbr    DB 0            ; 1: in the browser
tvk     DB 0            ; TV/NABU was pressed before the menu: 1, 2 = and C_NAP was told
varend:

        ORG 0000h
start:  di
        ld sp,0FF00h
        ld a,2                  ; the ROM in, the video the NABU's, as the IPL does: with 0 its relay clicks off here
        out (P_CTRL),a          ; and on in the next program
        xor a
        ld i,a                  ; as after a reset: an MSX's BIOS does not set them
        im 0
        ld hl,vars
        ld de,vars+1
        ld bc,varend-vars-1
        ld (hl),a
        ldir
        call psginit
        call kbdinit
        call getcfg
        call vdpinit
        jp napgo
        DS 66h-$
nmi:    jp start                ; a program done goes back to the menu by an NMI (mame/picoz80fw.c)

; menu.nap, or what it asked for, the next screensaver of All, or the last choice (autoboot: instant): booted (after a job
; from before the reset). TV/NABU meanwhile: asked for again, the menu this time.
napgo:  ld a,(tvk)
        ld l,a
        ld h,0
        call arg
        ld a,C_NAP
        out (P_CMD),a
        ld b,28                 ; at most about 50 s
nap1:   call tvkey
        in a,(P_CMD)
        cp ST_BUSY
        jr nz,nap2
        dec hl
        ld a,h
        or l
        jr nz,nap1
        djnz nap1
        jr nap3
nap2:   or a
        jr nz,nap3
        ld a,(tvk)
        dec a
        jp nz,go
        ld a,2
        ld (tvk),a
        jr napgo
nap3:   in a,(P_DATA)           ; 3: the card not ready, ask again (the firmware waits, up to 5 s)
        cp 3
        jr z,napgo
        ld a,ST_BUSY
        ld (sdst),a
        call mainscr
        jp mainloop

; TV/NABU pressed (EAh) or let go (FAh: it was held)? The other keys are gone.
tvkey:  in a,(P_KBDC)
        and 2
        ret z
        in a,(P_KBDD)
        or 10h
        cp 0FAh
        ret nz
        ld a,(tvk)
        or a
        ret nz
        inc a
        ld (tvk),a
        ret

; ---------------------------------------------------------------------------
; Main menu
; ---------------------------------------------------------------------------
mainscr:
        xor a
        ld (inbr),a
        ld (pickm),a
        call cls
        ld a,C_HW               ; the title with the version, the CPU, then the hardware found
        out (P_CMD),a
        call rdline
        call title
        call rdline
        ld a,(hl)               ; the bootloader: grey, under the title (real hardware only)
        or a
        ld de,HWC*256+3
        call nz,titled
        call drawsd
        call drawhw
        jp drawitems

; The hardware found, at the foot: the rest of C_HW's stream.
drawhw: ld b,HWROW
dh0:    push bc
        ld c,1
        call dh1
        pop bc
        inc b
        ld a,b
        cp HWROW+4
        jr c,dh0
        ret
dh1:    push bc
        call at
        call vaddr
        ld a,2
        call wid
        call streamz
        pop bc
        ld a,2
        call setlen
        ld a,HWC
        jp paint

mainloop:
        call tick
        call sdpoll
        ld a,(second)
        or a
        call nz,onesec
        call getkey
        or a
        jp z,mainloop
        push af
        call cancel
        pop af
        cp K_UP
        jr z,m_up
        cp K_DOWN
        jr z,m_down
        cp K_OK
        jr z,m_go
        sub '1'
        jr nc,ml1
        inc a                   ; 0: the tenth
        jr nz,mainloop
        ld a,9
ml1:    ld hl,nitems
        cp (hl)
        jp nc,mainloop
        ld (sel),a
        call drawitems
m_go:   ld a,(kind)
        cp 10
        ld b,a
        ld a,C_FAV              ; a favourite: a file,
        jp z,bootjob
        ld a,b
        jr nc,m_dir             ; or a folder
        or a
        jp z,browse
        dec a
        jp z,boothcca
        dec a
        cp 2
        jp c,bootrom
        sub 2
        cp 3
        jp c,bootphys
        jp z,settings
        cp 5
        jp nz,bootlast
        ld a,C_NET
        jp bootjob
m_dir:  ld a,(sdst)
        or a
        jp nz,mainloop
        ld a,C_FAV
        out (P_CMD),a
        call waitlst
        jp z,breset
        jp booterr

m_up:   ld a,(sel)
        or a
        jp z,mainloop
        dec a
        jr m_set
m_down: ld a,(sel)
        inc a
        ld hl,nitems
        cp (hl)
        jp nc,mainloop
m_set:  ld (sel),a
        call drawitems
        jp mainloop

; The items, as the driver has them (C_ITEMS): rows 5-17.
drawitems:
        ld a,(sel)
        ld l,a
        ld a,(last)
        ld h,a
        call arg
        ld a,C_ITEMS
        out (P_CMD),a
        in a,(P_DATA)
        ld (sel),a
        in a,(P_DATA)
        ld (nitems),a
        in a,(P_DATA)
        ld (kind),a
        ld b,5
di_1:   push bc
        call item
        pop bc
        inc b
        ld a,b
        cp SDROW
        jr c,di_1
        ret

; Row B: " icon text", inverse with the cursor, or a text alone.
item:   ld a,b
        sub 5
        ld l,a
        ld h,0
        call arg
        ld a,C_ITEM
        out (P_CMD),a
        ld c,2
        call at
        call vaddr
        in a,(P_DATA)
        push bc
        sub 1
        jr c,item4
        jr z,item1
        ld a,80h
item1:  ld (attr),a
        ld a,' '
        call putc
        in a,(P_DATA)
        ld (icon),a
        call puticon
        ld a,' '
        call putc
        ld a,8
        call wid
        call streamz
        pop bc
        call rowcol
        ld a,(attr)
        or a
        jr nz,item3
        ld a,2                  ; the icon in its colours
        ld (plen),a
        ld a,(icon)
        call icolour
        ld c,3
        call paint
item3:  xor a
        ld (attr),a
        ret
item4:  ld a,4
        call wid
        call streamz
        pop bc
; Row B from column 2 in the colours of attr.
rowcol: ld a,4
        call setlen
        ld a,(attr)
        or a
        ld a,SELC
        jr nz,item2
        ld a,NORMC
item2:  ld c,2
        jp paint

; SD card state line
drawsd: ld hl,t_reading
        ld a,(sdst)
        dec a
        jr z,dsd1
        ld hl,t_nosd
        dec a
        jr z,dsd1
        ld hl,t_blank
dsd1:   ld bc,SDROW*256+1
        call at
dsd2:   call vaddr
        ld a,2
        call wid
        jp putpad

; Start or follow the reading of the start directory and saved choice.
sdpoll: ld a,(sdst)
        or a
        ret z
        ld a,(opened)
        cp 2                    ; failed, waiting for onesec
        ret z
        or a
        jr nz,sdp1
        in a,(P_CMD)            ; a job from before a reset may still run
        cp ST_BUSY
        ret z
        ld a,C_OPEN
        out (P_CMD),a
        ld a,1
        ld (opened),a
        ret
sdp1:   in a,(P_CMD)
        cp ST_BUSY
        ret z
        ld hl,sdst
        ld (hl),a
        or a
        jr z,sdp2
        ld a,2
        ld (opened),a
        jr drawsd
sdp2:   call info
        call svinfo
        call getcfg             ; menu.cfg may want the other width
        call nz,remode
        ld a,C_RESUME           ; the browser was left for a program: back into it
        out (P_CMD),a
        in a,(P_DATA)
        or a
        jr z,sdp4
        pop hl                  ; not back to the main menu's loop
        cp 2                    ; the Settings, where a screensaver was tested
        ld a,2
        jp z,st_at
        jp browse
sdp4:   ld a,(last)
        or a
        jr z,sdp3
        ld a,(tmout)
        cp 1                    ; instant: it was stopped, or a program came back
        jr z,sdp3
        ld (cdown),a
sdp3:   call drawitems
        call drawsd
        jp drawcd

remode: call setmode
        jp mainscr

; Read count, timeout and last choice.
info:   ld a,C_INFO
        out (P_CMD),a
        in a,(P_DATA)
        ld (count),a
        in a,(P_DATA)
        ld (count+1),a
        in a,(P_DATA)
        ld (tmout),a
        in a,(P_DATA)
        ld (last),a
        in a,(P_DATA)           ; MoonSound: the Settings ask the driver
        ret

; Read the width and whether 80 columns can be shown. NZ = the width changed.
getcfg: ld a,C_CFG
        out (P_CMD),a
        in a,(P_DATA)
        ld c,a
        in a,(P_DATA)
        ld (wide),a
        in a,(P_DATA)
        ld (phys),a
        ld a,(wide)
        or a
        ld a,40
        jr z,gc1
        ld a,c
        cp 80
        jr z,gc1
        ld a,40
gc1:    ld hl,cols
        cp (hl)
        ld (hl),a
        ret

onesec: xor a
        ld (second),a
        ld a,(sdst)
        cp ST_ERR
        jr nz,os1
        ld a,(opened)
        cp 2
        ret nz
        xor a                   ; card not ready: ask again
        ld (opened),a
        ret
os1:    ld a,(cdown)
        or a
        ret z
        dec a
        ld (cdown),a
        jp nz,drawcd
        ld a,0FFh               ; the last choice: its item, if it is shown
        ld (sel),a
        call drawitems
        pop hl                  ; not back to the main loop
        jp bootlast

cancel: ld a,(cdown)
        or a
        ret z
        xor a
        ld (cdown),a
drawcd: ld a,(sdst)
        or a
        ret nz
        ld bc,SDROW*256+1
        call at
        ld hl,t_blank
        ld a,(cdown)
        or a
        jp z,dsd2
        ld hl,t_auto
        call puts
        ld a,(cdown)
        call dec8
        ld a,' '
        call putc
        ld a,' '
        jp putc

; ---------------------------------------------------------------------------
; Settings
; ---------------------------------------------------------------------------
; 1: the columns, 2: the autoboot's seconds, 3: the screensaver, 4: its minutes, 5: what the main menu shows, 6: back.
; Up and down choose; left, right, GO and the number change; GO on the screensaver tests it. (The MSX's FM sound and the MSX2's speeds are in the
; MSX's own menu now: TV/NABU while it runs.)
settings:
        xor a
st_at:  ld (ssel),a
st_full:
        call setscr             ; the whole screen: at first and after a change of width
        jr st_loop
st_draw:
        call setitm             ; else only the items, over themselves
st_loop:
        call tick
        call getkey
        or a
        jr z,st_loop
        cp K_BACK
        jr z,st_back
        cp K_UP
        jr z,st_up
        cp K_DOWN
        jr z,st_dn
        cp K_LEFT
        jr z,st_less
        cp K_OK
        jr z,st_ok
        cp K_RIGHT
        jr z,st_more
        sub '1'
        jr c,st_loop
        cp 6
        jr nc,st_loop
        ld (ssel),a
        jr st_more
st_back:
        call mainscr
        jp mainloop
st_up:  ld a,(ssel)
        or a
        jr z,st_loop
        dec a
        jr st_s
st_dn:  ld a,(ssel)
        cp 5
        jr nc,st_loop
        inc a
st_s:   ld (ssel),a
        jr st_draw
st_ok:  ld a,(ssel)             ; GO on the screensaver tests it; on the others it is as right
        cp 2
        jr nz,st_more
        ld hl,(svsec)
        ld a,h
        or l
        jr z,st_loop            ; (off)
        ld a,(sdst)             ; the screensaver now, if the card is read
        or a
        jp nz,st_loop
        ld a,2                  ; and back here after it
        ld (inbr),a
        jp svgo
st_less:
        ld a,(ssel)
        ld l,0FFh
        cp 4
        jp nc,st_loop           ; Main menu, Back: only forward
        or a
        jr z,st_tog
        dec a
        jr nz,st_l1
        call tm_dn
        jp st_draw
st_l1:  dec a
        jr z,sv_step
        call sw_dn
        jp st_draw
st_more:
        ld a,(ssel)
        ld l,1
        cp 4
        jp z,mmenu
        jr nc,st_back
        or a
        jr z,st_tog
        dec a
        jr nz,st_m1
        call tm_up
        jp st_draw
st_m1:  dec a
        jr z,sv_step
        call sw_up
        jp st_draw
sv_step:                        ; L = 1 the next screensaver, FFh the one before
        ld h,2
        call arg
        ld a,C_SAVER
        out (P_CMD),a
        call waitjob
        jp st_draw
st_tog: ld a,(wide)
        or a
        jr nz,st_t1
        ld hl,t_need
        ld bc,23*256+2
        call at
        call puts
        jp st_loop
st_t1:  ld a,(cols)
        xor 40 ^ 80
        ld (cols),a
        ld l,a
        ld h,0
        call setsave
        call setmode
        jp st_full

; The autoboot's seconds: the next of tmtab (after the last, off), or the one before.
tm_up:  ld hl,tmtab
        ld b,tmtabe-tmtab
        ld a,(tmout)
        ld c,a
tu1:    ld a,(hl)
        cp c
        jr z,tu2
        jr nc,tmset
tu2:    inc hl
        djnz tu1
        xor a
tmset:  ld (tmout),a
        ld l,a
        ld h,1
setsave:
        call arg                ; saved in menu.cfg
        ld a,C_SET
        out (P_CMD),a
        ld b,4
        jp waitsd
tm_dn:  ld hl,tmtabe-1
        ld b,tmtabe-tmtab
        ld a,(tmout)
        ld c,a
td1:    ld a,(hl)
        cp c
        jr c,tmset
        dec hl
        djnz td1
        ret
tmtab:  DB 0,1,3,5,10,15,20,30,60
tmtabe:

; The screensaver's minutes: the next of swtab or the one before, not past the ends.
sw_up:  ld hl,swtab
        ld b,swtabe-swtab
        ld a,(svmin)
        ld c,a
sw1:    ld a,(hl)
        cp c
        jr z,sw2
        jr nc,swset
sw2:    inc hl
        djnz sw1
        ret
swset:  ld (svmin),a
        ld l,a
        ld h,1
        call arg                ; saved in menu.cfg
        ld a,C_SAVER
        out (P_CMD),a
        ld b,4
        jp waitsd
sw_dn:  ld hl,swtabe-1
        ld b,swtabe-swtab
        ld a,(svmin)
        ld c,a
sw3:    ld a,(hl)
        cp c
        jr c,swset
        dec hl
        djnz sw3
        ret
swtab:  DB 0,1,2,3,5,10,15,20,30,45,60    ; 0 = 30 seconds
swtabe:

setscr: call cls
        ld hl,t_title
        call title
        ld hl,t_set
        ld bc,3*256+1
        call at
        call puts
        ld a,8
        ld (plen),a
        ld a,TITC
        call paint
setitm: ld hl,t_blank           ; no "needs an F18A" any more
        ld bc,23*256+2
        call at
        call vaddr
        ld a,2
        call wid
        call putpad
        ld hl,t_cols
        ld bc,5*256+0
        call sitem
        ld a,(cols)
        call dec8
        call sdone
        ld hl,t_main
        ld bc,13*256+4
        call sitem1
        call sdone
        ld hl,t_back
        ld bc,15*256+5
        call sitem1
        call sdone
        ld hl,t_sav
        ld bc,9*256+2
        call sitem
        call svinfo
        ld a,(cols)
        cp 80
        jr z,ss3
        call sdpad              ; 40 columns: its name on the next row, for a longer one
        call sdcol
        ld hl,rowno
        inc (hl)
        ld b,(hl)
        ld c,2
        call at
        xor a
        ld (pcnt),a
        ld hl,t_ind
        call puts
ss3:    in a,(P_DATA)
        or a
        jr z,ss4
        call putc
        jr ss3
ss4:    call sdone
        ld hl,t_wait
        ld bc,11*256+3
        call sitem1
        ld a,(svmin)
        or a
        ld hl,t_30s
        jr z,ss2
        call dec8
        ld hl,t_min
ss2:    call puts1
        call sdone
        ld hl,t_tmo
        ld bc,7*256+1
        call sitem
        ld a,(tmout)
        or a
        ld hl,t_off
        jr z,ss1
        dec a
        jr z,ss5
        inc a
        call dec8
        ld hl,t_sec
ss1:    call puts1
        call sdone
        ld a,(cols)
        cp 80
        ret z
        ld b,8                  ; 40 columns: the row that "Instant" needs too, empty
        call srow
        jr sdone
ss5:    ld hl,t_inst
        call puts1
        ld a,(cols)
        cp 80
        jr z,ss6
        call sdpad
        call sdcol
        ld b,8
        call srow
        ld hl,t_ind
        call puts1
ss6:    ld hl,t_skip
        call puts1
sdone:  call sdpad              ; the rest of the row, then its colours
        call sdcol
        xor a
        ld (attr),a
        ret

; To row B of the Settings, a second one of an item.
srow:   ld a,b
        ld (rowno),a
        xor a
        ld (pcnt),a
        ld c,2
        call at
        jp vaddr

; Spaces to the end of the bar, whatever was there (a longer text, inverted).
sdpad:  ld a,(pcnt)
        add a,4
        call wid
        ret z
        ret c
        ld hl,t_blank
        jp putpad

sdcol:  ld a,(rowno)
        ld b,a
        ld c,2
        ld a,4
        call setlen
        ld a,(attr)
        or a
        ld a,SELC
        jr nz,sd1
        ld a,NORMC
sd1:    jp paint

; A setting: HL text at row B, C its number - inverse when chosen. sitem1: under the screensaver's, which has two
; rows in 40 columns.
sitem1: ld a,(cols)
        cp 80
        jr z,sitem
        inc b
sitem:  xor a
        ld (pcnt),a
        ld a,b
        ld (rowno),a
        ld a,(ssel)
        cp c
        ld a,0
        jr nz,si1
        ld a,80h
si1:    ld (attr),a
        ld c,2
        call at
        jp puts

; ---------------------------------------------------------------------------
; Settings, Main menu: the driver has the page (NabuMenuFav.inl), this shows it and passes the keys on.
; ---------------------------------------------------------------------------
mmenu:  ld a,(sdst)
        or a
        jp nz,st_loop
        ld l,a                  ; 0: from the start
mm_at:  push hl
        xor a
        ld (inbr),a
        ld (pickm),a
        call cls
        pop hl
mm_key: ld h,0
        call arg
        ld a,C_MMKEY
        out (P_CMD),a
        call waitjob
        in a,(P_DATA)
        dec a
        ld a,4
        jp z,st_at              ; back
        jp p,mm_add
        ld b,1
mm_1:   push bc                 ; rows 1-22
        ld l,b
        ld h,0
        call arg
        ld a,C_MMROW
        out (P_CMD),a
        ld c,2
        call at
        call vaddr
        in a,(P_DATA)
        ld hl,mmcols
        add a,l
        ld l,a
        adc a,h
        sub l
        ld h,a
        ld a,(hl)
        push af
        cp SELC
        ld a,80h
        jr z,mm_2
        xor a
mm_2:   ld (attr),a
        ld a,4
        call wid
        call streamz
        xor a
        ld (attr),a
        ld a,4
        call setlen
        pop af
        pop bc
        ld c,2
        call paint
        inc b
        ld a,b
        cp 23
        jr c,mm_1
mm_3:   call tick
        call getkey
        or a
        jr z,mm_3
        ld l,a
        jr mm_key
mm_add: ld (pickm),a             ; (not 0) the browser, to choose one
        jp browse
mmcols: DB NORMC,SELC,TITC,HWC

; ---------------------------------------------------------------------------
; Boot choices
; ---------------------------------------------------------------------------
boothcca:
        ld a,C_HCCA             ; accepted whatever the SD card is doing
        out (P_CMD),a
        ld b,8                  ; about 6 seconds: a dead card must not block the real adapter
        call waitsd
        jr go                   ; a failure to save the choice does not stop the boot
bootrom:                        ; the motherboard's ROM (A = 0)
        ld l,a
        ld h,0
        call arg
        ld a,C_ROM
        out (P_CMD),a
        ld b,8                  ; as boothcca
        call waitsd
        jr go
bootphys:                       ; A = the device: 0 the floppy card, 1 the hard disk card, 2 RomWBW
        ld l,a
        ld h,0
        call arg
        ld a,C_PHYS
        out (P_CMD),a
        ld b,8
        call waitsd
        jr go
bootlast:
        ld a,C_LAST
bootjob:
        out (P_CMD),a
        call waitjob
        jr z,go
booterr:
        call mainscr
        ld b,MAINMSG
        call showat
        jp mainloop
go:     in a,(P_DATA)           ; 1 = fast boot, the segment is loaded; 2 = no such ROM
        cp 2
        jr z,booterr
        di
        push af
        ld de,MARK              ; the menu is gone
        call vaddr
        xor a
        out (P_VDPD),a
        out (P_VDPD),a
        ld a,(wide)
        or a
        jr z,go1
        xor a                   ; R50: no colours of positions, R57: locked
        out (P_VDPC),a
        ld a,80h+50
        out (P_VDPC),a
        xor a
        out (P_VDPC),a
        ld a,80h+57
        out (P_VDPC),a
go1:    xor a
        out (P_VDPC),a          ; R0: no 80 columns
        ld a,80h
        out (P_VDPC),a
        pop af
        or a
        jr nz,fast
        ld hl,tramp
        ld de,TRAMP
        ld bc,trampe-tramp
        ldir
        jp TRAMP
tramp:  ld a,C_GO
        out (P_CMD),a
        jp 0000h
trampe:

; Start a segment at 140Dh from the state the IPL leaves: text mode, PSG set up, SP, ROM out, entry at 140Fh.
fast:   ld de,0                 ; clear the video memory
        call vaddr
        ld bc,4000h
fast1:  xor a
        out (P_VDPD),a
        dec bc
        ld a,b
        or c
        jr nz,fast1
        ld hl,vdpipl
        ld b,8
        call vdpregs
        ld a,7
        out (P_PSGA),a
        ld a,7Fh
        out (P_PSGD),a
        ld sp,0FFEEh
        ld hl,stub
        ld de,STUB
        ld bc,stube-stub
        ldir
        jp STUB
stub:   ld a,3                  ; ROM out before the menu goes
        out (P_CTRL),a
        ld a,C_GO
        out (P_CMD),a
        jp 140Fh
stube:  ASSERT stube-stub <= 13 ; up to the segment
vdpipl: DB 00h,0D0h,02h,00h,00h,00h,00h,0F5h

; Wait for the running job, at most B x 0.8 s. A = status.
waitsd: ld hl,0
ws1:    in a,(P_CMD)
        cp ST_BUSY
        ret nz
        dec hl
        ld a,h
        or l
        jr nz,ws1
        djnz waitsd
        ld a,ST_BUSY
        ret

; Wait for a job: Z = success.
waitjob:
        ld b,64
        call waitsd
        or a
        ret

; The same for a folder, for as long as it takes: it says how far it is, and Esc is enough of it.
waitlst:
        ld b,30                 ; frames till it says
wl1:    push bc
        call render
        call getkey
        pop bc
        cp K_BACK
        jr nz,wl2
        ld a,C_STOP
        out (P_CMD),a
wl2:    in a,(P_CMD)
        cp ST_BUSY
        jr nz,wl3
        in a,(P_VDPC)           ; frame flag
        rla
        jr nc,wl1
        djnz wl1
        ld bc,MSGROW*256+1
        call at
        call vaddr
        ld a,C_PROG
        out (P_CMD),a
        ld a,2
        call wid
        call streamz
        jr waitlst
wl3:    or a
        ret

showerr:
        ld b,MSGROW
showat: ld c,1                  ; at row B
        push bc
        call at
        call vaddr
        ld a,C_ERR
        out (P_CMD),a
        ld a,2
        call wid
        call streamz
        pop bc
        ld a,2
        call setlen
        ld a,ERRC
        jp paint

; ---------------------------------------------------------------------------
; SD browser
; ---------------------------------------------------------------------------
browse: ld a,(sdst)
        or a
        jp nz,mainloop          ; the state line says why
        jp breset
brnew:  call info
        ld a,1
        ld (inbr),a
        ld hl,0FFFFh
        ld (ltop),hl
        call cls
        ld a,7                  ; row 0 (drawlist): the title ("NABU-RP") in its colour, the folder, the page
        ld (plen),a
        ld bc,0*256+1
        ld a,TITC
        call paint
        ld hl,(count)           ; nothing but ".."
        dec hl
        ld a,h
        or l
        jr nz,brdraw
        ld hl,t_empty
        ld bc,3*256+2
        call at
        call puts
brdraw: call drawlist
brloop: call tick
        call getkey
        or a
        jp z,brloop
        cp K_UP
        jr z,b_up
        cp K_DOWN
        jr z,b_down
        cp K_LEFT
        jr z,b_left
        cp K_RIGHT
        jr z,b_right
        cp K_OK
        jp z,b_ok
        cp K_BACK
        jp z,b_back
        cp 'u'
        jp z,b_unz
        ld l,a                  ; part of a name
        ld h,0
        call arg
        ld a,C_FIND
        call seek
        jp brdraw

b_up:   ld hl,(bsel)
        ld a,h
        or l
        jp z,brloop
        dec hl
        jr b_set
b_left: ld hl,(bsel)
        ld de,ROWS
        or a
        sbc hl,de
        jr nc,b_set
        ld hl,0
        jr b_set
b_right:
        ld hl,(bsel)
        ld de,ROWS
        add hl,de
        jr b_lim
b_down: ld hl,(bsel)
        inc hl
b_lim:  ld de,(count)           ; clamp to the last entry
        ld a,d
        or e
        jp z,brloop
        push hl
        or a
        sbc hl,de
        pop hl
        jr c,b_set
        ex de,hl
        dec hl
b_set:  ld (bsel),hl
        ld de,(top)             ; scroll so that top <= sel < top+ROWS
        push hl
        or a
        sbc hl,de
        pop hl
        jr nc,b_set1
        call held
        jr nc,bs1
        ld de,ROWS/2-1          ; held: half a page at a time, drawn once
        or a
        sbc hl,de
        jr nc,bs1
        ld hl,0
bs1:    ld (top),hl
        jp brdraw
b_set1: or a
        sbc hl,de
        ld de,ROWS
        or a
        sbc hl,de
        jp c,brdraw
        ld de,ROWS-1
        call held
        jr nc,bs2
        ld e,ROWS/2
bs2:    ld hl,(bsel)
        or a
        sbc hl,de
        ex de,hl
        ld hl,(count)           ; not past the last page
        ld bc,ROWS
        or a
        sbc hl,bc
        push hl
        sbc hl,de
        pop hl
        jr c,bs1
        ex de,hl
        jr bs1
held:   ld a,(rcnt)             ; C: the key is one that is held (gkheld)
        cp 4
        ret

b_back: ld a,C_UP
        out (P_CMD),a
        call waitlst
        jp z,breset
        call mainscr            ; already at the top, or the card has gone
        jp mainloop

b_ok:   ld hl,(count)
        ld a,h
        or l
        jp z,brloop
        ld hl,(bsel)
        call entry
        in a,(P_DATA)           ; 0 file, 1 folder, 2 parent, 3 file too big
        dec a
        jr z,b_fold
        dec a
        jr z,b_back             ; "..": in the card's root, to the main menu
        ld a,(pickm)
        or a
        jr nz,b_star
        ld hl,(bsel)
        call arg
        ld a,C_FILE             ; the driver refuses a file too big with the reason
        out (P_CMD),a
        call waitjob
        jp z,go
b_err:  call showerr
        jp brloop
; Chosen for the Settings: on the main menu, and back there.
b_star: ld hl,(bsel)
        call arg
        ld a,C_STAR
        out (P_CMD),a
        call waitjob
        jr nz,b_err
        ld l,0FFh
        jp mm_at
; A folder, when one is chosen for the Settings: it, or into it?
b_fold: ld a,(pickm)
        or a
        jr z,b_dir
        ld hl,t_fold
        call hint
bf1:    call tick
        call getkey
        or a
        jr z,bf1
        cp K_RIGHT
        jr z,b_star
        cp K_OK
        jr z,b_dir
        jp brdraw
b_unz:  ld a,C_UNZIP
        jr b_job
b_dir:  ld hl,(bsel)
        call arg
        ld a,C_ENTER
b_job:  out (P_CMD),a
        call waitlst
        jr nz,b_err
breset: ld a,C_SEEK             ; the driver knows where it was
        call seek
        jp brnew

seek:   out (P_CMD),a
        in a,(P_DATA)
        ld l,a
        in a,(P_DATA)
        ld h,a
        ld (bsel),hl
        in a,(P_DATA)
        ld l,a
        in a,(P_DATA)
        ld h,a
        ld (top),hl
        ret

; entry HL: start the result stream of entry HL
entry:  call arg
        ld a,C_ENTRY
        out (P_CMD),a
        ret
arg:    ld a,l
        out (P_DATA),a
        ld a,h
        out (P_DATA),a
        ret

drawlist:
        ld hl,(bsel)            ; to be here again after a reset
        call arg
        ld a,C_POS
        out (P_CMD),a
        ld hl,(top)
        call arg
        ld a,C_TOP
        out (P_CMD),a
        ld hl,(top)             ; the same top: the rows that were and are selected, else all
        ld de,(ltop)
        ld (ltop),hl
        ld (idx),hl
        or a
        sbc hl,de
        jr z,dlp
        xor a
        ld (rowno),a
dlf:    call dl1
        ld a,(rowno)
        cp ROWS
        jr c,dlf
        jr dlh
dlp:    ld hl,(lsel)
        call dla
        ld hl,(bsel)
        call dla
dlh:    ld hl,(bsel)
        ld (lsel),hl
        ld bc,0                 ; row 0: the title, the folder, "n/m" (the driver says it)
        call at
        call vaddr
        ld a,C_PAGE
        out (P_CMD),a
        xor a
        call wid
        call streamz
        ld a,(pickm)             ; over an old message
        or a
        ld hl,t_blank
        jr z,hint
        ld hl,t_pick
hint:   ld bc,MSGROW*256+1
        call at
        call dsd2
        ld a,2
        call setlen
        ld a,HWC
        ld bc,MSGROW*256+1
        jp paint
dla:    ld (idx),hl             ; entry HL's row
        ld de,(top)
        or a
        sbc hl,de
        ld a,l
        ld (rowno),a
dl1:    ld a,(rowno)
        add a,TOPROW
        ld b,a
        ld c,1
        call at
        call vaddr
        ld hl,(idx)
        ld de,(count)
        or a
        sbc hl,de
        jr nc,dl4               ; past the end
        ld hl,(idx)
        call entry
        in a,(P_DATA)           ; its type
        in a,(P_DATA)
        ld (icon),a
        ld hl,(idx)
        ld de,(bsel)
        or a
        sbc hl,de
        ld a,0
        jr nz,dl2
        ld a,80h
dl2:    ld (attr),a
        ld a,(icon)
        call puticon
        ld a,' '
        call putc
        ld a,5
        call wid
        call streamz
        ld a,(attr)
        or a
        ld a,SELC
        jr nz,dl3
        ld a,NORMC
dl3:    call dlpaint
        ld a,(attr)
        or a
        jr nz,dl3b
        ld a,2                  ; the icon in its colours
        ld (plen),a
        ld a,(icon)
        call icolour
        call paint
dl3b:   xor a
        ld (attr),a
        jr dl5
dl4:    ld a,2
        call wid
        ld hl,(count)           ; keep the "empty" text
        dec hl
        ld a,h
        or l
        jr z,dl5
        ld hl,t_blank
        call putpad
        ld a,NORMC
        call dlpaint
dl5:    ld hl,(idx)
        inc hl
        ld (idx),hl
        ld a,(rowno)
        inc a
        ld (rowno),a
        ret

; The colours A on this row of the list. B, C = its row, column 1.
dlpaint:
        push af
        ld a,(rowno)
        add a,TOPROW
        ld b,a
        ld c,1
        ld a,2
        call setlen
        pop af
        jp paint

; ---------------------------------------------------------------------------
; Text
; ---------------------------------------------------------------------------
; DE = address to write: in video memory, or on a TMS9918A from 4000h up the text and colours in RAM.
vaddr:  ld a,(bmp)
        or a
        jr z,va1
        ld a,d
        cp 40h
        jr nc,va2
va1:    xor a
        ld (cur+1),a            ; to the VDP
        ld a,e
        out (P_VDPC),a
        ld a,d
        or 40h
        out (P_VDPC),a
        ret
va2:    ld (cur),de             ; which row, and how much of it is left
        push hl
        push bc
        ld a,d
        and 3                   ; and no carry
        ld h,a
        ld l,e
        ld bc,40
        ld a,0FFh
va3:    inc a
        sbc hl,bc
        jr nc,va3
        ld (crow),a
        xor a
        sub l
        ld (ccnt),a
        pop bc
        pop hl
        ret

; A to the address set: to the VDP, or into RAM, its row marked if it changed. All registers kept.
vout:   push hl
        ld hl,(cur)
        inc h
        dec h
        jr z,vo3
        cp (hl)
        jr z,vo1
        ld (hl),a
        push af
        push bc
        ld a,h                  ; the text or its colours
        cp COLR >> 8
        ld b,1
        jr c,vd1
        ld b,2
vd1:    ld a,(crow)
        cp 24
        jr nc,vd2
        add a,DIRTY & 0FFh
        ld l,a
        ld h,DIRTY >> 8
        ld a,(hl)
        or b
        ld (hl),a
vd2:    pop bc
        pop af
        ld hl,(cur)
vo1:    inc hl
        ld (cur),hl
        ld hl,ccnt
        dec (hl)
        jr nz,vo2
        ld (hl),40
        ld hl,crow
        inc (hl)
vo2:    pop hl
        ret
vo3:    pop hl
        out (P_VDPD),a
        ret


; at: DE = name table address of row B, column C. HL and BC are kept.
at:     push hl
        push bc
        ld hl,(names)
        ld a,(cols)
        ld e,a
        ld d,0
        inc b
        jr at2
at1:    add hl,de
at2:    djnz at1
        ld e,c
        add hl,de
        ex de,hl
        pop bc
        pop hl
        ret

; wid: B = the columns less A
wid:    ld b,a
        ld a,(cols)
        sub b
        ld b,a
        ret

; puts: HL text at DE, no padding
puts:   call vaddr
puts1:  ld a,(hl)
        or a
        ret z
        inc hl
        call putc
        jr puts1

; putpad: HL text, B columns, space filled
putpad: ld a,(hl)
        or a
        jr z,pp1
        inc hl
        jr pp2
pp1:    ld a,' '
pp2:    call putc
        djnz putpad
        ret

; streamz: result stream, B columns, space filled
streamz:
        in a,(P_DATA)
        or a
        jr z,sz1
        call putc
        djnz streamz
        ret
sz1:    ld hl,t_blank
        jr putpad

putc:   cp 20h
        jr c,pc1
        cp 7Fh
        jr c,pc2
pc1:    ld a,'?'
pc2:    push hl
        ld hl,attr
        or (hl)
        inc hl
        inc (hl)                ; pcnt
        pop hl
        jp vout

; A in decimal, 0-99
dec8:   ld c,'0'-1
d81:    inc c
        sub 10
        jr nc,d81
        add a,10+'0'
        ld b,a
        ld a,c
        cp '0'
        call nz,putc
        ld a,b
        jr putc

; HL in the middle of row 2, in its colours.
; A line of C_HW's stream into vtitle: HL = vtitle.
rdline: ld hl,vtitle
        push hl
rl1:    in a,(P_DATA)
        ld (hl),a
        inc hl
        or a
        jr nz,rl1
        pop hl
        ret

; HL text, centred: the title (row 2), or at row E in colour D (titled).
title:  ld de,TITC*256+2
titled: push de
        push hl
        ld b,0
tl2:    ld a,(hl)
        or a
        jr z,tl3
        inc b
        inc hl
        jr tl2
tl3:    ld a,b
        ld (plen),a
        ld a,(cols)
        sub b
        srl a
        ld c,a
        pop hl
        pop de
        ld b,e
        push de
        call at
        call puts
        pop de
        ld a,d
        jp paint

; Icon A at the address set: two characters, not inverted when selected.
puticon:
        add a,a
        cp 32
        jr c,pi1
        add a,80h-32
pi1:    call vout
        inc a
        jp vout

; A = the colours of icon A.
icolour:
        push hl
        ld hl,icols
        add a,l
        ld l,a
        adc a,h
        sub l
        ld h,a
        ld a,(hl)
        pop hl
        ret

; plen = the columns less A.
setlen: push bc
        ld b,a
        ld a,(cols)
        sub b
        ld (plen),a
        pop bc
        ret

; Colours A for plen positions from row B, column C. HL and BC are kept.
paint:  ld (pcol),a
        push hl
        push bc
        call at
        ld hl,(names)
        ex de,hl
        or a
        sbc hl,de
        ld de,(colt)
        add hl,de
        ex de,hl
        call vaddr
        ld a,(plen)
        ld b,a
        ld a,(pcol)
pt1:    call vout
        djnz pt1
        pop bc
        pop hl
        ret

; Spaces, and no colours.
cls:    ld de,(names)
        ld l,' '
        call fill
        ld de,(colt)
        ld l,NORMC
fill:   call vaddr
        ld c,24
fill1:  ld a,(cols)
        ld b,a
fill2:  ld a,l
        call vout
        djnz fill2
        dec c
        jr nz,fill1
        ret

; ---------------------------------------------------------------------------
; A TMS9918A's bitmap: the rows that changed, from the text and colours in RAM
; ---------------------------------------------------------------------------
; Four characters of 6 dots are three cells of 8, after one of margin. A cell has the colours of a
; character on it that has colours of its own, else those of the text (an icon's spill onto spaces).
render: ld a,(bmp)
        or a
        ret z
        ld hl,DIRTY
        ld b,0
rn1:    ld a,(hl)
        or a
        jr z,rn2
        ld (hl),0
        ld (rflg),a
        push hl
        push bc
        call drow
        pop bc
        pop hl
rn2:    inc hl
        inc b
        ld a,b
        cp 24
        jr c,rn1
        ret

drow:   ld a,b                  ; row B
        ld (rrow),a
        ld l,b
        ld h,0
        add hl,hl
        add hl,hl
        add hl,hl
        ld d,h
        ld e,l
        add hl,hl
        add hl,hl
        add hl,de
        ld (rofs),hl            ; x 40
        ld a,(rflg)
        rra
        jp nc,drcol
        ld de,TXT
        add hl,de
        ld (srcp),hl
        ld hl,ROWBUF            ; the margins
        ld de,ROWBUF+248
        ld b,8
        xor a
dr0:    ld (hl),a
        ld (de),a
        inc l
        inc e
        djnz dr0
        ld ix,ROWBUF+8
        ld b,10
dr1:    push bc                 ; 4 characters: their glyphs, p0-p3
        call kpoll
        ld hl,(srcp)
        ld e,(hl)
        inc hl
        ld d,(hl)
        inc hl
        ld c,(hl)
        inc hl
        ld b,(hl)
        inc hl
        ld (srcp),hl
        ld a,c
        call gptr
        push hl                 ; p2
        ld a,b
        call gptr
        push hl                 ; p3
        ld a,d
        call gptr
        push hl                 ; p1
        ld a,e
        call gptr               ; HL p0
        pop de                  ; DE p1
        exx
        pop de                  ; DE' p3
        pop hl                  ; HL' p2
        exx
        ld c,8
dr2:    ld a,(de)               ; g0 | g1 >> 6
        rlca
        rlca
        ld b,a
        and 3
        or (hl)
        ld (ix+0),a
        ld a,b                  ; g1 << 2 | g2 >> 4
        and 0FCh
        ex af,af'
        exx
        ld a,(hl)
        rlca
        rlca
        rlca
        rlca
        ld c,a
        and 0Fh
        ld b,a
        ex af,af'
        or b
        ld (ix+8),a
        ld a,c                  ; g2 << 4 | g3 >> 2
        and 0F0h
        ld b,a
        ld a,(de)
        rrca
        rrca
        or b
        ld (ix+16),a
        inc l
        inc e
        exx
        inc l
        inc e
        inc ix
        dec c
        jr nz,dr2
        ld de,16
        add ix,de
        pop bc
        djnz dr1
        call kpoll
        ld a,(rrow)             ; the patterns: row x 256, the names are 0-255 in each third
        ld d,a
        ld e,0
        call vaddr
        ld hl,ROWBUF
        ld b,0
dr3:    ld a,(hl)               ; 37 clocks: no faster than a TMS9918A takes them
        out (P_VDPD),a
        inc hl
        djnz dr3
        call kpoll
drcol:  ld a,(rflg)
        and 2
        ret z
        ld a,(rrow)             ; the colours
        add a,COLT >> 8
        ld d,a
        ld e,0
        call vaddr
        ld hl,(rofs)
        ld de,COLR
        add hl,de
        ld a,NORMC
        call col8
        ld b,10
dr4:    push bc
        ld a,(hl)
        inc hl
        ld c,(hl)
        call pick
        ld a,(hl)
        inc hl
        ld c,(hl)
        call pick
        ld a,(hl)
        inc hl
        ld c,(hl)
        inc hl
        call pick
        pop bc
        djnz dr4
        call kpoll
        ld a,NORMC
col8:   push bc                 ; a cell's 8 lines
        ld b,8
c81:    out (P_VDPD),a
        nop
        nop
        djnz c81
        pop bc
        ret

; A cell of two characters' colours, A and C.
pick:   cp NORMC
        jr nz,col8
        ld a,c
        jr col8

; HL = the glyph of character A. A changed.
gptr:   ld l,a
        ld h,0
        add hl,hl
        add hl,hl
        add hl,hl
        ld a,h
        add a,FONTR >> 8
        ld h,a
        ret

; ---------------------------------------------------------------------------
; Hardware
; ---------------------------------------------------------------------------
; A key from the keyboard into the queue, if there is one. All registers kept.
kpoll:  push af
        in a,(P_KBDC)
        and 2
        jr z,kp1
        push hl
        ld a,(kin)
        add a,kq & 0FFh
        ld l,a
        ld h,kq >> 8
        in a,(P_KBDD)
        ld (hl),a
        and 0FEh
        cp 94h
        jr z,kp2
        ld hl,0
        ld (idle),hl
kp2:    ld a,(kin)
        inc a
        and 15
        ld (kin),a
        pop hl
kp1:    pop af
        ret

tick:   call render
        in a,(P_VDPC)           ; frame flag
        rla
        ret nc
        ld hl,btn2
        ld a,(hl)
        or a
        jr z,tk1
        dec (hl)
tk1:    ld hl,rcnt
        ld a,(hl)
        or a
        jr z,tk2
        dec (hl)
tk2:    ld hl,frames
        inc (hl)
        ld a,(hl)
        cp 60
        ret c
        ld (hl),0
        ld a,1
        ld (second),a
        ld hl,(idle)
        inc hl
        ld (idle),hl
        ld de,(svsec)
        ld a,d
        or e                    ; and no carry
        ret z
        sbc hl,de
        ret c
; The screensaver: from any of the loops that call tick, once the card is read and nothing else runs.
saver:  ld hl,0
        ld (idle),hl
        ld a,(sdst)
        or a
        ret nz
        ld a,(cdown)
        or a
        ret nz
        in a,(P_CMD)
        cp ST_BUSY
        ret z
svgo:   ld sp,0FF00h            ; not back to the loop
        ld a,(inbr)             ; started in the browser: back to it
        ld l,a
        ld h,3
        call arg
        ld a,C_SAVER
        out (P_CMD),a
        call waitjob
        jp z,go
        jp booterr

; The screensaver's seconds and minutes; its name is next in the stream.
svinfo: ld hl,0
        call arg
        ld a,C_SAVER
        out (P_CMD),a
        in a,(P_DATA)
        ld (svsec),a
        in a,(P_DATA)
        ld (svsec+1),a
        in a,(P_DATA)
        bit 7,a                 ; 80h: the screensaver before ended by time (All): the next one now
        jr z,svi1
        and 7Fh
        ld hl,(svsec)
        ld (idle),hl            ; (so many seconds without a key already: tick starts it)
svi1:   ld (svmin),a
        ret

psginit:
        ld hl,psgtab
        ld b,(psgtabe-psgtab)/2
psg1:   ld a,(hl)
        inc hl
        out (P_PSGA),a
        ld a,(hl)
        inc hl
        out (P_PSGD),a
        djnz psg1
        ret
psgtab: DB 7,7Fh                ; sound off, port A out, port B in
        DB 14,0                 ; all interrupts masked
        DB 8,0, 9,0, 10,0
psgtabe:

kbdinit:
        ld hl,kbdtab
        ld b,kbdtabe-kbdtab
kbd1:   ld a,(hl)
        inc hl
        out (P_KBDC),a
        ex (sp),hl              ; 8251 write recovery
        ex (sp),hl
        djnz kbd1
        in a,(P_KBDD)
        ret
kbdtab: DB 0,0,0,0,0,40h,4Eh,04h
kbdtabe:

; getkey: A = key or 0
getkey: call kpoll
        ld hl,kout
        ld a,(kin)
        sub (hl)
        jr z,gkheld
        ld a,(hl)
        inc a
        and 15
        ld (hl),a
        dec a
        and 15
        add a,kq & 0FFh
        ld l,a
        ld h,kq >> 8
        ld c,(hl)
        ld a,c
        cp 80h
        jr c,gkasc
        cp 84h
        jr z,gkb2
        jr c,gknone             ; 80h-83h: which joystick, all the same here
        cp 0A0h
        jr c,gknone
        cp 0C0h
        jr c,gkjoy
        cp 0E0h
        jr c,gknone
        cp 0F0h
        jr nc,gkup              ; let go
        cp 0E8h
        jr nc,gknone
        sub 0E0h
        ld e,a
        ld d,0
        ld hl,keytab
        add hl,de
        ld a,(hl)
        cp K_OK
        ret nc                  ; NO, YES
gkhold: ld (rkey),a             ; a direction: after 0.4 s it comes again
        push af
        ld a,24
        ld (rcnt),a
        pop af
        ret
; No key: the direction held, if its time has come. Left and right only in the browser: in the Settings they change
; things.
gkheld: ld a,(rcnt)
        or a
        jr nz,gknone
        ld a,(rkey)
        cp K_LEFT
        jr c,gkh1
        ld hl,inbr
        bit 0,(hl)
        jr z,gknone
gkh1:   ld hl,rcnt
        ld (hl),3
        or a
        ret
keytab: DB K_RIGHT,K_LEFT,K_UP,K_DOWN,K_RIGHT,K_LEFT,K_BACK,K_OK   ; NO = back, YES = select
gkup:   xor a
        ld (rkey),a
gknone: xor a
        ret
; Button 2 of a Sega Master System pad is on a paddle's pin: nothing when pressed, bursts of 84h and four status
; bytes when let go. One burst, or several close together: back.
gkb2:   ld hl,btn2
        ld a,(hl)
        ld (hl),10
        or a
        ld a,K_BACK
        ret z
        xor a
        ret
gkasc:  cp 20h
        jr nc,gka1
        cp K_OK                 ; GO
        ret z
        cp K_BACK
        ret z
        cp 8
        ld a,K_BACK
        ret z
        xor a
        ret
gka1:   cp 7Fh                  ; DEL
        ret nz
        ld a,K_BACK
        ret
gkjoy:  ld a,(joyold)           ; newly pressed directions only
        cp c                    ; (the same again: it was let go meanwhile, while a screen was drawn)
        jr nz,gkj1
        xor a
gkj1:   cpl
        and c
        ld b,a
        ld a,c
        ld (joyold),a
        and 0Fh                 ; what is still held goes on,
        call gkdir
        call gkhold
        ld a,b
        and 1Fh
        call gkdir              ; unless there is a new one
        or a
        ret z
        cp K_OK
        ret z
        jr gkhold
gkdir:  ld hl,jdirs
        or a
        ret z
gkd1:   rrca
        jr c,gkd2
        inc hl
        jr gkd1
gkd2:   ld a,(hl)
        ret
jdirs:  DB K_LEFT,K_DOWN,K_RIGHT,K_UP,K_OK

vdpinit:
        in a,(P_VDPC)           ; reset the address latch
        ld hl,COLT
        ld (colt),hl
        ld a,(wide)
        or a
        jr nz,vi0
        inc a                   ; a TMS9918A
        ld (bmp),a
        ld hl,COLR
        ld (colt),hl
vi0:    ld hl,vdptab
        ld b,8
        call vdpregs
        ld de,FONTR             ; the glyphs from the driver
        xor a
vi1:    push af
        ld l,a
        ld h,0
        call arg
        ld a,C_FONT
        out (P_CMD),a
        ld b,128
vi2:    in a,(P_DATA)
        ld (de),a
        inc de
        djnz vi2
        pop af
        inc a
        cp 16
        jr c,vi1
        ld a,(bmp)
        or a
        jr nz,vi7
        ld de,PATS              ; text mode: they are its patterns
        call vaddr
        ld hl,FONTR
        ld bc,2048
vi3:    ld a,(hl)
        out (P_VDPD),a
        inc hl
        dec bc
        ld a,b
        or c
        jr nz,vi3
        ld hl,unlock            ; R57 twice: unlocked, R50: colours of positions
        ld b,3
        call vpairs
        jr vi5
vi7:    ld hl,bmpreg            ; Graphics II: patterns 0000h, colours 2000h
        ld b,3
        call vpairs
        ld de,NAMES40           ; the names: 0-255 in each third
        call vaddr
        ld c,3
vi8:    ld b,0
        xor a
vi9:    out (P_VDPD),a
        inc a
        djnz vi9
        dec c
        jr nz,vi8
vi5:    ld de,SAT               ; no sprites
        call vaddr
        ld a,0D0h
        out (P_VDPD),a
        call setmode
        ld a,(bmp)              ; display on: text, or the bitmap
        or a
        ld a,0D0h
        jr z,vi10
        ld a,0C0h
vi10:   out (P_VDPC),a
        ld a,81h
        out (P_VDPC),a
        ret

vpairs: ld a,(hl)
        inc hl
        out (P_VDPC),a
        ld a,(hl)
        inc hl
        out (P_VDPC),a
        djnz vpairs
        ret

; The width in cols: R0, the name table, the mark, a clear screen. The bitmap: the text in RAM, mark 'B'.
setmode:
        ld a,(bmp)
        or a
        jr z,sm0
        ld hl,TXT
        ld (names),hl
        ld a,'B'
        jr sm2
sm0:    ld a,(cols)
        cp 80
        ld hl,NAMES40
        ld a,0
        jr nz,sm1
        ld hl,NAMES80
        ld a,4                  ; M4
sm1:    ld (names),hl
        out (P_VDPC),a
        ld a,80h
        out (P_VDPC),a
        ld a,h                  ; R2 = address / 400h
        rrca
        rrca
        out (P_VDPC),a
        ld a,82h
        out (P_VDPC),a
        ld a,'M'
sm2:    push af
        ld de,MARK
        call vaddr
        pop af
        out (P_VDPD),a
        ld a,(cols)
        out (P_VDPD),a
        call cls
        ld a,(bmp)              ; and the whole bitmap
        or a
        ret z
        ld hl,DIRTY
        ld b,24
sm3:    ld (hl),3
        inc hl
        djnz sm3
        ret

vdpregs:
        ld c,80h
vr1:    ld a,(hl)
        inc hl
        out (P_VDPC),a
        ld a,c
        out (P_VDPC),a
        inc c
        djnz vr1
        ret
vdptab: DB 00h,90h,06h,COLT/40h,PATS/800h,SAT/80h,00h,0F1h
unlock: DB 1Ch,80h+57, 1Ch,80h+57, 02h,80h+50
bmpreg: DB 02h,80h, 0FFh,83h, 03h,84h
; the icons' colours, on black: blank, folder, up, NABU, CV, SG, SMS, GG, MSX, MSX2, NES, PCE, Vectrex,
; zip, AGI, SCI, ROM, disk, BASIC, SD card, network, gear, play
icols:  DB 00h,0B1h,0E1h,71h,51h,91h,91h,91h,31h,31h,81h,0D1h,71h
        DB 0E1h,0B1h,0B1h,0E1h,51h,31h,0F1h,71h,0E1h,31h
        DB 0F1h,00h,21h,0D1h,0E1h,0A1h,71h,31h,51h ; 23: text, 24: none, 25: GB, 26: .nap, 27: SNES, video, web, a game, C64

t_title:  DB "NABU-RP",0
t_set:    DB "Settings",0
t_main:   DB " Main menu: choose what it shows",0
t_pick:   DB "Choose a file or a folder",0
t_fold:   DB "Right: add this folder   GO: open it",0
t_cols:   DB " Columns: ",0
t_tmo:    DB " Autoboot: ",0
t_sav:    DB " Screensaver: ",0
t_ind:    DB "  ",0
t_wait:   DB " Wait: ",0
t_min:    DB " min",0
t_30s:    DB "30 s",0
t_back:   DB " Back",0
t_off:    DB "off",0
t_sec:    DB " s",0
t_inst:   DB "Instant ",0
t_skip:   DB "(TV/NABU during boot to skip)",0
t_need:   DB "80 columns needs an F18A or PICO9918",0
t_reading: DB "Reading SD card...",0
t_nosd:   DB "SD card not ready",0
t_auto:   DB "Any key stops autoboot: ",0
t_empty:  DB "No .nabu, .pak or ROMs here",0
t_blank:  DB 0

romend:
        ASSERT romend <= 1400h
        SAVEBIN "nabumenu.bin",0,1400h
