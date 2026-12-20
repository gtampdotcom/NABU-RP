# The SD card for Z80 programs (picoZ80 firmware v0.2)

A program booted from the picoZ80's menu (a `.nabu` from the SD card, or anything else started there) can read and
write files on the SD card through two I/O ports.

## Ports

| Port | Write | Read |
|------|-------|------|
| 30h | a command; it is done when the `OUT` is (the Z80 waits) | how the last command went: 0 OK, 2 failed |
| 31h | an argument byte (added to the arguments) | the next result byte (0 after the last) |

The arguments are discarded after each command. The results stay until the next command.

The ports are off until the program says hello: send `"NSD"` to 31h, then `A0h` to 30h. Until then, accesses to
30h and 31h reach the NABU's bus as before, so nothing changes for programs that do not use them. A reset turns
them off again. So does `AFh`.

## Paths

- Paths are relative to the menu's folder (the start directory, usually `nabu`).
- `/` or `\` separates folders. Each path ends in a 0 byte.
- `..`, `.` and `:` are refused, so a program cannot reach outside that folder.
- Numbers are little-endian.

## Commands

| Cmd | Arguments | Results |
|-----|-----------|---------|
| A0h HELLO | `"NSD"` (sent before it, to 31h) | `'N' 'S' 'D'`, version (1), largest READ (16 bits: 1024) |
| A1h SIZE | path | size (32 bits), 1 if a folder |
| A2h READ | offset (32), length (16, at most 1024), path | bytes read (16), the bytes |
| A3h WRITE | path, then the bytes (up to 1024) | none: a new file, or the old one replaced. Folders on the way are made. |
| A4h WRITEAT | offset (32), path, then the bytes | none: written at offset, which may be the file's size (to append) |
| A5h LIST | first entry (16), at most (8, up to 16), path | count (8), then per entry: 1 if a folder, size (32), name length (8), name |
| A6h WHERE | none | the menu's folder from the card's root, 0, the file that was booted (as a path here), 0 |
| AFh BYE | none | none: the ports reach the bus again |

LIST is not sorted. To get all of a folder, ask from entry 0, then from the count read so far, until a request
returns fewer than you asked for. A card whose ESP32 cannot page returns the first entries again when asked from
further on.

## Example

```asm
        ld   hl,nsd        ; hello
        ld   bc,0331h      ; 3 bytes to port 31h
        otir
        ld   a,0A0h
        out  (30h),a
        in   a,(30h)       ; 0: it is there
        or   a
        jr   nz,nocard

        ld   hl,args       ; write SCORES.DAT
        ld   bc,(argn<<8)|31h
        otir
        ld   a,0A3h
        out  (30h),a
        in   a,(30h)       ; 0: written
        ...
nsd:    db   "NSD"
args:   db   "SCORES.DAT",0
        db   1,2,3,4       ; the file's bytes
argn    equ  $-args
```
