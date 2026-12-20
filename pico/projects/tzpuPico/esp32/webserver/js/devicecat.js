/* AUTOMATICALLY GENERATED - DO NOT EDIT.
 *
 * Device catalogue for the configuration GUI, derived from deviceFuncMap[] and the pin
 * declarations in src/devices.c so the GUI never carries its own copy of the hardware
 * model. Regenerate with tools/gen_devicecat.py after adding a device or a pin.
 */
var PICOZ80_DEVICE_CATALOGUE = {
  "devices": [
    {
      "name": "Z80DMA",
      "title": "Direct Memory Access (DMA)",
      "blurb": "Moves blocks of data between memory and I/O without the CPU. Can also search for a byte value.",
      "core": 1,
      "bus": [
        "z80"
      ],
      "size": 1,
      "pins": [
        {
          "name": "RDY",
          "label": "Transfer request from the peripheral",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "BAI",
          "label": "Bus acknowledge in",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "CE",
          "label": "Chip enable",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "WAIT",
          "label": "Wait input (when CE/WAIT multiplexed)",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "IEI",
          "label": "Interrupt priority in",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "M1",
          "label": "Opcode fetch (RETI detect)",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "BUSREQ",
          "label": "Bus request out",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        },
        {
          "name": "BAO",
          "label": "Bus acknowledge out",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "IEO",
          "label": "Interrupt priority out",
          "dir": "out",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INT",
          "label": "Interrupt request / pulse output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "IO",
      "addr": 15
    },
    {
      "name": "Z80CTC",
      "title": "Counter / Timer (CTC)",
      "blurb": "Four independent timers or event counters. Used for periodic interrupts and to generate baud rates.",
      "core": 0,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 4,
      "pins": [
        {
          "name": "CLKTRG0",
          "label": "Channel 0 clock / trigger input",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "CLKTRG1",
          "label": "Channel 1 clock / trigger input",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "CLKTRG2",
          "label": "Channel 2 clock / trigger input",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "CLKTRG3",
          "label": "Channel 3 clock / trigger input",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IEI",
          "label": "Interrupt priority in",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "ZCTO0",
          "label": "Channel 0 output (time out)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "ZCTO1",
          "label": "Channel 1 output (time out)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "ZCTO2",
          "label": "Channel 2 output (time out)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IEO",
          "label": "Interrupt priority out",
          "dir": "out",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INT",
          "label": "Interrupt request",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "IO",
      "addr": 16,
      "addr6502": 49168
    },
    {
      "name": "Z80PIO",
      "title": "Parallel Input / Output (PIO)",
      "blurb": "Two 8 bit ports with handshaking. Used for printers, keyboards and general purpose control lines.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 4,
      "pins": [
        {
          "name": "A0",
          "label": "Port A bit 0",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "A1",
          "label": "Port A bit 1",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "A2",
          "label": "Port A bit 2",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "A3",
          "label": "Port A bit 3",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "A4",
          "label": "Port A bit 4",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "A5",
          "label": "Port A bit 5",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "A6",
          "label": "Port A bit 6",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "A7",
          "label": "Port A bit 7",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B0",
          "label": "Port B bit 0",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B1",
          "label": "Port B bit 1",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B2",
          "label": "Port B bit 2",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B3",
          "label": "Port B bit 3",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B4",
          "label": "Port B bit 4",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B5",
          "label": "Port B bit 5",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B6",
          "label": "Port B bit 6",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "B7",
          "label": "Port B bit 7",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "ASTB",
          "label": "Port A strobe input",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "BSTB",
          "label": "Port B strobe input",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "IEI",
          "label": "Interrupt priority in",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "ARDY",
          "label": "Port A ready output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "BRDY",
          "label": "Port B ready output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IEO",
          "label": "Interrupt priority out",
          "dir": "out",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INT",
          "label": "Interrupt request",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "IO",
      "addr": 20,
      "addr6502": 49172
    },
    {
      "name": "PIT8253",
      "title": "Interval Timer (8253 / 8254)",
      "blurb": "Three independent counters with six counting modes. Used for timing, tone generation and interrupts.",
      "core": 0,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 4,
      "pins": [
        {
          "name": "GATE0",
          "label": "Counter 0 gate input",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "GATE1",
          "label": "Counter 1 gate input",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "GATE2",
          "label": "Counter 2 gate input",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "OUT0",
          "label": "Counter 0 output",
          "dir": "out",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "OUT1",
          "label": "Counter 1 output",
          "dir": "out",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "OUT2",
          "label": "Counter 2 output",
          "dir": "out",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        }
      ],
      "space": "IO",
      "addr": 28,
      "addr6502": 49180,
      "fields": [
        {
          "key": "clockhz",
          "label": "Counter clock (Hz)",
          "type": "number",
          "default": 1000000
        }
      ]
    },
    {
      "name": "PPI8255",
      "title": "Parallel Interface (8255)",
      "blurb": "Three 8 bit ports (A, B and C) with programmable direction. Port C can also be set a bit at a time.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 4,
      "pins": [
        {
          "name": "PA0",
          "label": "Port A bit 0",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PA1",
          "label": "Port A bit 1",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PA2",
          "label": "Port A bit 2",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PA3",
          "label": "Port A bit 3",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PA4",
          "label": "Port A bit 4",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PA5",
          "label": "Port A bit 5",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PA6",
          "label": "Port A bit 6",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PA7",
          "label": "Port A bit 7",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB0",
          "label": "Port B bit 0",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB1",
          "label": "Port B bit 1",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB2",
          "label": "Port B bit 2",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB3",
          "label": "Port B bit 3",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB4",
          "label": "Port B bit 4",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB5",
          "label": "Port B bit 5",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB6",
          "label": "Port B bit 6",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PB7",
          "label": "Port B bit 7",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC0",
          "label": "Port C bit 0",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC1",
          "label": "Port C bit 1",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC2",
          "label": "Port C bit 2",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC3",
          "label": "Port C bit 3",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC4",
          "label": "Port C bit 4",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC5",
          "label": "Port C bit 5",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC6",
          "label": "Port C bit 6",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "PC7",
          "label": "Port C bit 7",
          "dir": "bidir",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        }
      ],
      "space": "IO",
      "addr": 32,
      "addr6502": 49184
    },
    {
      "name": "WD1773",
      "title": "Floppy Disk Controller (WD1773)",
      "blurb": "Reads and writes floppy disk images held on the SD card, as the MZ-1E05 and similar cards do.",
      "core": 1,
      "bus": [
        "z80"
      ],
      "size": 8,
      "pins": [
        {
          "name": "DDEN",
          "label": "Double density select input",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "WPRT",
          "label": "Write protect input",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INTRQ",
          "label": "Interrupt request output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DRQ",
          "label": "Data request output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "MOTOR",
          "label": "Motor on output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ],
      "space": "IO",
      "addr": 216
    },
    {
      "name": "MC6850",
      "title": "Serial Port (68B50 ACIA)",
      "blurb": "Simple asynchronous serial port, the most common serial part in homebrew Z80 designs.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 2,
      "pins": [
        {
          "name": "DCD",
          "label": "Data carrier detect input",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "CTS",
          "label": "Clear to send input",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "RTS",
          "label": "Request to send output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "IRQ",
          "label": "Interrupt request output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "IO",
      "addr": 40,
      "addr6502": 49192,
      "fields": [
        {
          "key": "usb",
          "label": "USB serial channel",
          "type": "number",
          "default": 2
        }
      ]
    },
    {
      "name": "I8251",
      "title": "Serial Port (8251 USART)",
      "blurb": "Asynchronous or synchronous serial port, widely used on CP/M and MSX era machines.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 2,
      "pins": [
        {
          "name": "DSR",
          "label": "Data set ready input",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "CTS",
          "label": "Clear to send input",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DTR",
          "label": "Data terminal ready output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "RTS",
          "label": "Request to send output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "TXRDY",
          "label": "Transmitter ready output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "RXRDY",
          "label": "Receiver ready output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "INT",
          "label": "Interrupt request output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "IO",
      "addr": 44,
      "addr6502": 49196,
      "fields": [
        {
          "key": "usb",
          "label": "USB serial channel",
          "type": "number",
          "default": 2
        }
      ]
    },
    {
      "name": "Z80DART",
      "title": "Dual Serial Port (Z80 DART)",
      "blurb": "Two asynchronous serial channels with vectored interrupts. The SIO without the synchronous modes.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 4,
      "pins": [
        {
          "name": "DCDA",
          "label": "Channel A carrier detect",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "CTSA",
          "label": "Channel A clear to send",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "RIA",
          "label": "Channel A ring indicator",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "DCDB",
          "label": "Channel B carrier detect",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "CTSB",
          "label": "Channel B clear to send",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "RIB",
          "label": "Channel B ring indicator",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "RTSA",
          "label": "Channel A request to send",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "DTRA",
          "label": "Channel A data terminal ready",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "RTSB",
          "label": "Channel B request to send",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "DTRB",
          "label": "Channel B data terminal ready",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "IEI",
          "label": "Interrupt priority in",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "IEO",
          "label": "Interrupt priority out",
          "dir": "out",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INT",
          "label": "Interrupt request output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "IO",
      "addr": 36,
      "addr6502": 49188,
      "fields": [
        {
          "key": "usb",
          "label": "USB serial channel (A; B is the next)",
          "type": "number",
          "default": 2
        }
      ]
    },
    {
      "name": "MSM5832",
      "title": "Real Time Clock (MSM5832)",
      "blurb": "Battery backed clock and calendar. Reads the real date and time once the network has set it.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 16,
      "pins": [
        {
          "name": "HOLD",
          "label": "Freeze the readable registers",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ],
      "space": "IO",
      "addr": 48,
      "addr6502": 49200,
      "fields": [
        {
          "key": "hours",
          "label": "Clock mode",
          "type": "enum",
          "default": 24,
          "values": [
            [
              24,
              "24 hour"
            ],
            [
              12,
              "12 hour"
            ]
          ]
        }
      ]
    },
    {
      "name": "Centronics",
      "title": "Printer Port (Centronics)",
      "blurb": "Parallel printer port. Output appears on a dedicated USB serial channel on the host.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 2,
      "pins": [
        {
          "name": "BUSY",
          "label": "Printer busy output",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "ACK",
          "label": "Acknowledge output",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "STROBE",
          "label": "External strobe input",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INT",
          "label": "Interrupt on acknowledge",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "IO",
      "addr": 64,
      "addr6502": 49216,
      "fields": [
        {
          "key": "strobe",
          "label": "Strobe",
          "type": "enum",
          "default": "data",
          "values": [
            [
              "data",
              "a write to the data port prints (default)"
            ],
            [
              "control",
              "pulsed through the control register"
            ]
          ]
        },
        {
          "key": "int",
          "label": "Interrupt on acknowledge",
          "type": "enum",
          "default": 0,
          "values": [
            [
              0,
              "no"
            ],
            [
              1,
              "yes"
            ]
          ]
        }
      ]
    },
    {
      "name": "Latch",
      "title": "Latch / Port (general purpose)",
      "blurb": "A write drives eight wires, a read samples eight wires. The glue a design uses for banking and control.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 1,
      "pins": [
        {
          "name": "IN0",
          "label": "Input bit 0",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN1",
          "label": "Input bit 1",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN2",
          "label": "Input bit 2",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN3",
          "label": "Input bit 3",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN4",
          "label": "Input bit 4",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN5",
          "label": "Input bit 5",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN6",
          "label": "Input bit 6",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN7",
          "label": "Input bit 7",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT0",
          "label": "Output bit 0",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT1",
          "label": "Output bit 1",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT2",
          "label": "Output bit 2",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT3",
          "label": "Output bit 3",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT4",
          "label": "Output bit 4",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT5",
          "label": "Output bit 5",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT6",
          "label": "Output bit 6",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT7",
          "label": "Output bit 7",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ],
      "space": "IO",
      "addr": 68,
      "addr6502": 49220,
      "fields": [
        {
          "key": "readback",
          "label": "A read returns",
          "type": "enum",
          "default": "pins",
          "values": [
            [
              "pins",
              "the input pins (default)"
            ],
            [
              "latch",
              "the value last written"
            ]
          ]
        }
      ]
    },
    {
      "name": "MC6854",
      "title": "Econet (68B54 ADLC over AUN/IP)",
      "blurb": "Acorn Econet station: the ADLC the network ROMs drive, carried as AUN datagrams to a fileserver on the LAN through the ESP32. One per board.",
      "core": 1,
      "bus": [
        "6502"
      ],
      "size": 4,
      "pins": [
        {
          "name": "IRQ",
          "label": "Interrupt request (open drain; the BBC takes it to NMI)",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": true
        }
      ],
      "space": "MEMORY",
      "addr": 49312,
      "addr6502": 49312,
      "fields": [
        {
          "key": "station",
          "label": "Station number (0 = last byte of our IP)",
          "type": "number",
          "default": 0
        },
        {
          "key": "net",
          "label": "Network number",
          "type": "number",
          "default": 0
        },
        {
          "key": "server",
          "label": "Fileserver address (ip[:port])",
          "type": "text",
          "default": ""
        },
        {
          "key": "serverstation",
          "label": "Fileserver station",
          "type": "number",
          "default": 254
        },
        {
          "key": "servernet",
          "label": "Fileserver network",
          "type": "number",
          "default": 0
        },
        {
          "key": "aunport",
          "label": "Our AUN UDP port",
          "type": "number",
          "default": 32768
        },
        {
          "key": "clock",
          "label": "Network clock",
          "type": "enum",
          "default": 1,
          "values": [
            [
              1,
              "present (normal)"
            ],
            [
              0,
              "absent - the ROM reports No clock"
            ]
          ]
        }
      ]
    },
    {
      "name": "WD1770",
      "title": "Floppy Disk Controller (WD1770)",
      "blurb": "Western Digital 1770 reading and writing DFS and ADFS disc images on the SD card (SSD, DSD, ADF, ADL, MMB). Drive, side, density and reset are pins. One per board.",
      "core": 1,
      "bus": [
        "6502"
      ],
      "size": 4,
      "pins": [
        {
          "name": "DRIVE",
          "label": "Drive select (0 = drive 0, 1 = drive 1)",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "SIDE",
          "label": "Side select",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DDEN",
          "label": "Double density enable (low = MFM, high = FM)",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "RESET",
          "label": "Master reset",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INTRQ",
          "label": "Interrupt request (command complete)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DRQ",
          "label": "Data request (a byte to move)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ],
      "space": "MEMORY",
      "addr": 49284,
      "addr6502": 49284,
      "fields": [
        {
          "key": "drives",
          "label": "Disc images",
          "type": "drives"
        },
        {
          "key": "speed",
          "label": "Timing",
          "type": "enum",
          "default": 0,
          "values": [
            [
              0,
              "unthrottled (default)"
            ],
            [
              1,
              "mechanical seek and rotation"
            ]
          ]
        }
      ]
    },
    {
      "name": "I8271",
      "title": "Floppy Disk Controller (8271)",
      "blurb": "Intel 8271 as fitted to the BBC Model B, reading and writing DFS disc images on the SD card (SSD, DSD, MMB). One per board.",
      "core": 1,
      "bus": [
        "6502"
      ],
      "size": 8,
      "pins": [
        {
          "name": "RESET",
          "label": "Reset",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "INT",
          "label": "Interrupt request (command complete / byte)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DRQ",
          "label": "Data request (DMA mode; unused by the BBC)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ],
      "space": "MEMORY",
      "addr": 49280,
      "addr6502": 49280,
      "fields": [
        {
          "key": "drives",
          "label": "Disc images",
          "type": "drives"
        },
        {
          "key": "speed",
          "label": "Timing",
          "type": "enum",
          "default": 0,
          "values": [
            [
              0,
              "unthrottled (default)"
            ],
            [
              1,
              "mechanical seek and rotation"
            ]
          ]
        }
      ]
    },
    {
      "name": "WD2797",
      "title": "Floppy Disk Controller (WD2797 / WD177x)",
      "blurb": "Western Digital floppy controller reading and writing Dragon / CoCo / OS-9 disc images on the SD card (VDK, JVC/DSK). Drive select, side, density, motor, READY and reset are pins; INTRQ and DRQ go where the board wires them. One per board, 768K PSRAM per drive.",
      "core": 1,
      "bus": [
        "6809"
      ],
      "size": 4,
      "pins": [
        {
          "name": "DS0",
          "label": "Drive select bit 0 (drive = DS1:DS0)",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DS1",
          "label": "Drive select bit 1",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "SIDE",
          "label": "Side select (WD177x; a WD2797 takes it from the command)",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DDEN",
          "label": "Double density enable (low = MFM, high = FM)",
          "dir": "in",
          "activeLow": true,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "MOTOR",
          "label": "Drive motor on (WD279x: the index pulse needs it)",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "READY",
          "label": "Drive ready (WD279x)",
          "dir": "in",
          "activeLow": false,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "RESET",
          "label": "Master reset (/MR)",
          "dir": "in",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INTRQ",
          "label": "Interrupt request (command complete)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "DRQ",
          "label": "Data request (a byte to move)",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ],
      "space": "MEMORY",
      "addr": 49344,
      "addr6502": 49344,
      "fields": [
        {
          "key": "chip",
          "label": "Controller",
          "type": "enum",
          "default": "2797",
          "values": [
            [
              "2797",
              "WD2797 (Dragon DOS, side from the command)"
            ],
            [
              "1770",
              "WD1770"
            ],
            [
              "1772",
              "WD1772"
            ],
            [
              "1773",
              "WD1773"
            ]
          ]
        },
        {
          "key": "count",
          "label": "Drives (768K PSRAM each)",
          "type": "enum",
          "default": 2,
          "values": [
            [
              1,
              "1"
            ],
            [
              2,
              "2"
            ],
            [
              3,
              "3"
            ],
            [
              4,
              "4"
            ]
          ]
        },
        {
          "key": "drives",
          "label": "Disc images (.vdk, .dsk)",
          "type": "drives",
          "slots": [
            "Drive 1",
            "Drive 2",
            "Drive 3",
            "Drive 4"
          ],
          "kinds": [
            [
              "auto",
              "read / write"
            ],
            [
              "ro",
              "write-protected"
            ]
          ]
        },
        {
          "key": "speed",
          "label": "Timing",
          "type": "enum",
          "default": 1,
          "values": [
            [
              1,
              "datasheet seek and rotation (default)"
            ],
            [
              0,
              "unthrottled"
            ]
          ]
        }
      ]
    },
    {
      "name": "SignalPort",
      "title": "Signal Port (test / bridge)",
      "blurb": "Maps eight wires onto one address so Z80 code can read and drive them directly.",
      "core": 1,
      "bus": [
        "z80",
        "6502"
      ],
      "size": 1,
      "pins": [
        {
          "name": "IN0",
          "label": "Bit 0 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN1",
          "label": "Bit 1 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN2",
          "label": "Bit 2 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN3",
          "label": "Bit 3 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN4",
          "label": "Bit 4 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN5",
          "label": "Bit 5 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN6",
          "label": "Bit 6 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "IN7",
          "label": "Bit 7 read by the Z80",
          "dir": "in",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT0",
          "label": "Bit 0 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT1",
          "label": "Bit 1 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT2",
          "label": "Bit 2 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT3",
          "label": "Bit 3 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT4",
          "label": "Bit 4 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT5",
          "label": "Bit 5 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT6",
          "label": "Bit 6 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        },
        {
          "name": "OUT7",
          "label": "Bit 7 driven by the Z80",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ],
      "space": "IO",
      "addr": 24,
      "addr6502": 49176
    }
  ],
  "cpu": [
    {
      "name": "BUSACK",
      "label": "Bus acknowledge (CPU has released the bus)",
      "dir": "out",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "BUSRQ",
      "label": "Bus request into the CPU",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "INT",
      "label": "Maskable interrupt request",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": true
    },
    {
      "name": "NMI",
      "label": "Non maskable interrupt",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": true
    },
    {
      "name": "RESET",
      "label": "Reset",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "M1",
      "label": "Opcode fetch",
      "dir": "out",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "CLK",
      "label": "System clock",
      "dir": "out",
      "activeLow": false,
      "idle": 0,
      "openDrain": false
    },
    {
      "name": "HALT",
      "label": "Halt state",
      "dir": "out",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "WAIT",
      "label": "Wait request into the CPU",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    }
  ],
  "cpu6502": [
    {
      "name": "IRQ",
      "label": "Maskable interrupt request (level, open drain)",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": true
    },
    {
      "name": "NMI",
      "label": "Non maskable interrupt (falling edge)",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": true
    },
    {
      "name": "RESET",
      "label": "Reset",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "RDY",
      "label": "Ready (hold the CPU)",
      "dir": "in",
      "activeLow": false,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "SO",
      "label": "Set overflow flag",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "SYNC",
      "label": "Opcode fetch",
      "dir": "out",
      "activeLow": false,
      "idle": 0,
      "openDrain": false
    },
    {
      "name": "CLK",
      "label": "System clock (PHI2)",
      "dir": "out",
      "activeLow": false,
      "idle": 0,
      "openDrain": false
    }
  ],
  "cpu6809": [
    {
      "name": "IRQ",
      "label": "Maskable interrupt request (level, open drain)",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": true
    },
    {
      "name": "FIRQ",
      "label": "Fast interrupt request (level, open drain)",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": true
    },
    {
      "name": "NMI",
      "label": "Non maskable interrupt (falling edge)",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": true
    },
    {
      "name": "HALT",
      "label": "Halt at the next instruction (level)",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "RESET",
      "label": "Reset",
      "dir": "in",
      "activeLow": true,
      "idle": 1,
      "openDrain": false
    },
    {
      "name": "BA",
      "label": "Bus available",
      "dir": "out",
      "activeLow": false,
      "idle": 0,
      "openDrain": false
    },
    {
      "name": "BS",
      "label": "Bus status",
      "dir": "out",
      "activeLow": false,
      "idle": 0,
      "openDrain": false
    },
    {
      "name": "CLK",
      "label": "System clock (E)",
      "dir": "out",
      "activeLow": false,
      "idle": 0,
      "openDrain": false
    }
  ],
  "cards": [
    {
      "id": "x1fdc",
      "title": "X1FDC",
      "pins": [
        {
          "name": "DRQ",
          "label": "Data request - a sector byte is ready (read) or wanted (write)",
          "dir": "out",
          "activeLow": true,
          "idle": 1,
          "openDrain": false
        },
        {
          "name": "INTRQ",
          "label": "Command complete or aborted",
          "dir": "out",
          "activeLow": false,
          "idle": 0,
          "openDrain": false
        }
      ]
    }
  ]
};
