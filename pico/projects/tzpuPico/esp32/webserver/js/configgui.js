/*
 * configgui.js - picoZ80 Configuration GUI
 *
 * Fetches config.json, renders a structured form GUI, and saves changes back.
 *
 * API endpoints required:
 *   GET  /data/config  - Returns raw config.json text from SD card
 *   POST /data/config  - Accepts JSON body, writes to config.json with backup, notifies RP2350
 */

var ConfigGUI = (function($) {
    "use strict";

    // Parsed config object
    var config = null;

    // -----------------------------------------------------------------------
    //  JSON Parsing Helpers (handle C-style comments and hex literals)
    // -----------------------------------------------------------------------

    // Strip C-style block comments (/* ... */) from text.
    function stripComments(text) {
        // Match /* ... */ including across newlines, but not inside strings.
        // Simple approach: remove all block comments. This works because the
        // config.json values don't contain "/*" sequences.
        return text.replace(/\/\*[\s\S]*?\*\//g, '');
    }

    // Convert hex literals (0x...) to decimal in JSON text.
    // Matches hex values that appear as JSON values (after : or , or [ )
    function convertHexLiterals(text) {
        return text.replace(/([:,\[]\s*)(0x[0-9A-Fa-f]+)/g, function(match, prefix, hex) {
            return prefix + parseInt(hex, 16);
        });
    }

    // Parse the raw config text (with comments and hex) into a JS object.
    function parseConfigText(text) {
        var clean = stripComments(text);
        clean = convertHexLiterals(clean);
        // Remove trailing commas before } or ] (common in hand-edited JSON)
        clean = clean.replace(/,\s*([}\]])/g, '$1');
        return JSON.parse(clean);
    }

    // -----------------------------------------------------------------------
    //  Hex Formatting Helpers
    // -----------------------------------------------------------------------

    // Format a number as a hex string with 0x prefix, padded to minDigits.
    function toHex(val, minDigits) {
        if (val === undefined || val === null || val === '') return '';
        var n = parseInt(val, 10);
        if (isNaN(n)) return val;
        minDigits = minDigits || 4;
        var hex = n.toString(16).toUpperCase();
        while (hex.length < minDigits) hex = '0' + hex;
        return '0x' + hex;
    }

    // Parse a hex or decimal string to integer.
    function parseAddr(str) {
        if (typeof str === 'number') return str;
        str = (str || '').trim();
        if (str === '') return 0;
        if (str.toLowerCase().indexOf('0x') === 0) return parseInt(str, 16);
        return parseInt(str, 10);
    }

    // Format frequency in MHz for display.
    function freqToMHz(hz) {
        return (hz / 1000000).toFixed(0);
    }

    function mhzToFreq(mhz) {
        return parseInt(mhz, 10) * 1000000;
    }

    // -----------------------------------------------------------------------
    //  Validation Helpers
    // -----------------------------------------------------------------------

    // Validate a 16-bit address aligned to a given step (in bytes).
    // Returns an error string or '' if valid.
    function validateAddr16(val, step, fieldLabel) {
        var n = parseAddr(val);
        if (isNaN(n)) return fieldLabel + ': not a valid number';
        if (n < 0 || n > 0xFFFF) return fieldLabel + ': must be 0x0000-0xFFFF';
        if (step > 1 && (n % step) !== 0)
            return fieldLabel + ': must be aligned to ' + step + '-byte boundary (0x' + step.toString(16).toUpperCase() + ')';
        return '';
    }

    // Validate a size value: must be a multiple of step and within maxVal.
    function validateSize(val, step, maxVal, fieldLabel) {
        var n = parseAddr(val);
        if (isNaN(n)) return fieldLabel + ': not a valid number';
        if (n < 0 || n > maxVal) return fieldLabel + ': must be 0x0000-' + toHex(maxVal, 4);
        if (step > 1 && (n % step) !== 0)
            return fieldLabel + ': must be a multiple of ' + step + ' bytes (0x' + step.toString(16).toUpperCase() + ')';
        return '';
    }

    // Validate addr+size does not exceed 16-bit range.
    // Special case: addr=0x0000 + size=0x10000 is valid (full range).
    function validateAddrPlusSize(addrVal, sizeVal, label) {
        var addr = parseAddr(addrVal);
        var size = parseAddr(sizeVal);
        if (isNaN(addr) || isNaN(size)) return '';  // individual field errors caught elsewhere
        var sum = addr + size;
        // Special case: 0x0000 + 0x10000 = full 64K range is allowed
        if (addr === 0 && size === 0x10000) return '';
        if (sum > 0x10000)
            return label + ': Address (' + toHex(addr, 4) + ') + Size (' + toHex(size, 4) + ') = ' + toHex(sum, 5) + ' exceeds 16-bit range (0x10000)';
        return '';
    }

    // Bind live validation to address/size fields on blur.
    // Marks the field red if invalid, clears on valid.
    // Also validates addr+size within the same row.
    function bindMemAddrValidation($container) {
        // Namespaced + cleared first so repeated renders of the same container don't stack this handler.
        $container.off('blur.cfgmem').on('blur.cfgmem', '[data-field="addr"], [data-field="size"]', function() {
            var $inp = $(this);
            var $tr = $inp.closest('tr');
            var field = $inp.attr('data-field');
            var raw = $inp.val().trim();
            if (raw === '') return;
            var n = parseAddr(raw);
            var err = '';

            if (field === 'addr') {
                if (isNaN(n) || n < 0 || n > 0xFFFF) {
                    err = 'Address must be 0x0000-0xFFFF';
                } else if ((n % 512) !== 0) {
                    err = 'Address must be 512-byte aligned (0x200)';
                }
            } else {
                // size: 512-byte increments, max 0x10000
                if (isNaN(n) || n < 0 || n > 0x10000) {
                    err = 'Size must be 0x0000-0x10000';
                } else if ((n % 512) !== 0) {
                    err = 'Size must be a multiple of 512 bytes (0x200)';
                }
            }

            if (err) {
                $inp.css('border-color', '#d9534f').attr('title', err);
            } else {
                $inp.css('border-color', '').attr('title', '');
                $inp.val(toHex(n, 4));
            }

            // Cross-check addr+size within the row.
            var $addrInp = $tr.find('[data-field="addr"]');
            var $sizeInp = $tr.find('[data-field="size"]');
            if ($addrInp.length && $sizeInp.length) {
                var rangeErr = validateAddrPlusSize($addrInp.val(), $sizeInp.val(), 'Memory');
                // Show range error on the size field
                if (rangeErr) {
                    $sizeInp.css('border-color', '#d9534f').attr('title', rangeErr);
                } else if (!$sizeInp.attr('title') || $sizeInp.attr('title').indexOf('Memory') === 0) {
                    // Only clear if the current tooltip was our range error
                    $sizeInp.css('border-color', '').attr('title', '');
                }
            }
        });
    }

    function bindIOAddrValidation($container) {
        // Namespaced + cleared first so repeated renders of the same container don't stack this handler.
        $container.off('blur.cfgio').on('blur.cfgio', '[data-field="addr"], [data-field="size"]', function() {
            var $inp = $(this);
            var $tr = $inp.closest('tr');
            var field = $inp.attr('data-field');
            var raw = $inp.val().trim();
            if (raw === '') return;
            var n = parseAddr(raw);
            var err = '';

            if (field === 'addr') {
                if (isNaN(n) || n < 0 || n > 0xFFFF) {
                    err = 'I/O Address must be 0x0000-0xFFFF';
                }
            } else {
                // size: 1-byte increments, max 0x10000
                if (isNaN(n) || n < 0 || n > 0x10000) {
                    err = 'I/O Size must be 0x0000-0x10000';
                }
            }

            if (err) {
                $inp.css('border-color', '#d9534f').attr('title', err);
            } else {
                $inp.css('border-color', '').attr('title', '');
                $inp.val(toHex(n, 4));
            }

            // Cross-check addr+size within the row.
            var $addrInp = $tr.find('[data-field="addr"]');
            var $sizeInp = $tr.find('[data-field="size"]');
            if ($addrInp.length && $sizeInp.length) {
                var rangeErr = validateAddrPlusSize($addrInp.val(), $sizeInp.val(), 'I/O');
                if (rangeErr) {
                    $sizeInp.css('border-color', '#d9534f').attr('title', rangeErr);
                } else if (!$sizeInp.attr('title') || $sizeInp.attr('title').indexOf('I/O') === 0) {
                    $sizeInp.css('border-color', '').attr('title', '');
                }
            }
        });
    }

    // Attach warnings to core voltage/frequency fields.
    function bindCoreWarnings($container) {
        // Voltage: 0.85 - 1.50, step 0.05
        $container.on('blur', '[data-field="voltage"]', function() {
            var $inp = $(this);
            var v = parseFloat($inp.val());
            var $grp = $inp.closest('.form-group');
            $grp.find('.cfg-warning').remove();
            if (isNaN(v) || v < 0.85 || v > 1.50) {
                $inp.css('border-color', '#d9534f');
                $grp.append('<span class="cfg-warning text-danger" style="font-size:11px;margin-left:6px;">Must be 0.85V - 1.50V</span>');
            } else {
                $inp.css('border-color', '');
                // Snap to nearest 0.05
                var snapped = (Math.round(v / 0.05) * 0.05).toFixed(2);
                $inp.val(snapped);
            }
        });

        // CPU Frequency: 100 - 400 MHz, warning > 330
        $container.on('blur', '[data-field="cpufreq"]', function() {
            var $inp = $(this);
            var v = parseInt($inp.val(), 10);
            var $grp = $inp.closest('.form-group');
            $grp.find('.cfg-warning').remove();
            if (isNaN(v) || v < 100 || v > 400) {
                $inp.css('border-color', '#d9534f');
                $grp.append('<span class="cfg-warning text-danger" style="font-size:11px;margin-left:6px;">Must be 100 - 400 MHz</span>');
            } else {
                $inp.css('border-color', '');
                if (v > 330) {
                    $grp.append('<span class="cfg-warning text-warning" style="font-size:11px;margin-left:6px;color:#f0ad4e;"><i class="fa fa-exclamation-triangle"></i> Above 330 MHz the device may not boot</span>');
                }
            }
        });

        // PSRAM Frequency: 50 - 166 MHz, warning > 133
        $container.on('blur', '[data-field="psramfreq"]', function() {
            var $inp = $(this);
            var v = parseInt($inp.val(), 10);
            var $grp = $inp.closest('.form-group');
            $grp.find('.cfg-warning').remove();
            if (isNaN(v) || v < 50 || v > 166) {
                $inp.css('border-color', '#d9534f');
                $grp.append('<span class="cfg-warning text-danger" style="font-size:11px;margin-left:6px;">Must be 50 - 166 MHz</span>');
            } else {
                $inp.css('border-color', '');
                if (v > 133) {
                    $grp.append('<span class="cfg-warning text-warning" style="font-size:11px;margin-left:6px;color:#f0ad4e;"><i class="fa fa-exclamation-triangle"></i> Above 133 MHz the device may not boot</span>');
                }
            }
        });
    }

    // Full validation pass before save. Returns array of error strings (empty = OK).
    function validateConfig() {
        var errors = [];

        // Validate all core sections
        $('[data-field="voltage"]').each(function() {
            var v = parseFloat($(this).val());
            if (isNaN(v) || v < 0.85 || v > 1.50)
                errors.push('Core Voltage must be 0.85V - 1.50V (found ' + $(this).val() + 'V)');
        });
        $('[data-field="cpufreq"]').each(function() {
            var v = parseInt($(this).val(), 10);
            if (isNaN(v) || v < 100 || v > 400)
                errors.push('CPU Frequency must be 100 - 400 MHz (found ' + $(this).val() + ')');
        });
        $('[data-field="psramfreq"]').each(function() {
            var v = parseInt($(this).val(), 10);
            if (isNaN(v) || v < 50 || v > 166)
                errors.push('PSRAM Frequency must be 50 - 166 MHz (found ' + $(this).val() + ')');
        });

        // Validate memory regions: addr 16-bit 512-aligned, size 512-aligned, addr+size <= 0x10000
        $('table[data-section="memory"] tbody tr').each(function(idx) {
            var $tr = $(this);
            var addr = $tr.find('[data-field="addr"]').val();
            var size = $tr.find('[data-field="size"]').val();
            var err = validateAddr16(addr, 512, 'Memory region ' + idx + ' Address');
            if (err) errors.push(err);
            err = validateSize(size, 512, 0x10000, 'Memory region ' + idx + ' Size');
            if (err) errors.push(err);
            err = validateAddrPlusSize(addr, size, 'Memory region ' + idx);
            if (err) errors.push(err);
        });

        // Validate IO regions: addr 16-bit, size <= 0x10000, addr+size <= 0x10000 (except 0+0x10000)
        $('table[data-section="io"] tbody tr').each(function(idx) {
            var $tr = $(this);
            var addr = $tr.find('[data-field="addr"]').val();
            var size = $tr.find('[data-field="size"]').val();
            var err = validateAddr16(addr, 1, 'I/O region ' + idx + ' Address');
            if (err) errors.push(err);
            err = validateSize(size, 1, 0x10000, 'I/O region ' + idx + ' Size');
            if (err) errors.push(err);
            err = validateAddrPlusSize(addr, size, 'I/O region ' + idx);
            if (err) errors.push(err);
        });

        return errors;
    }

    // -----------------------------------------------------------------------
    //  Driver and Interface Definitions
    // -----------------------------------------------------------------------

    // Known drivers per host series — must match virtualFuncMap[] in Z80CPU.c.
    // The build system compiles either INCLUDE_SHARP_DRIVERS or INCLUDE_AMSTRAD_DRIVERS,
    // so only the matching set should be shown in the GUI.
    var driversBySeries = {
        'Sharp':   ['MZ700', 'MZ800', 'MZ1500', 'MZ80K', 'MZ80A', 'MZ80B', 'MZ2000', 'MZ2200', 'MZ2500', 'X1'],
        'Amstrad': ['PCW9512', 'PCW8256'],
        'Tatung':  ['EinsteinTC01'],
        'NABU':    ['NabuPC'],
        'Open':    ['Open']
    };

    // 6502 personas are a separate world: every driver above is written against t_Z80CPU, so none
    // of them can appear on a pico6502. Today there is only the generic/experimenter persona - an
    // Apple I replica, a BBC Model B and a BBC Master all use it, none having a driver of its own.
    // Each 6502 build carries the generic persona plus its own family's machine drivers; the firmware
    // names the family in its description ("MOS6502 CPU Emulator (Apple drivers, dbgsh)"). Base6502 and
    // firmware from before the family was named carry no family, so they are offered the full list.
    var drivers6502BySeries = {
        'Acorn': ['Open6502', 'BBC-B', 'BBC-Master'],
        'Apple': ['Open6502', 'AppleI'],
        'Open':  ['Open6502']
    };
    var drivers6502 = ['Open6502', 'BBC-B', 'BBC-Master', 'AppleI'];

    function detect6502Series() {
        var el = document.getElementById('fw-persona');
        var persona = el ? (el.getAttribute('data-persona') || '') : '';
        for (var series in drivers6502BySeries) {
            if (persona.indexOf(series + ' drivers') !== -1) return series;
        }
        return null;
    }

    var allDrivers = [].concat(driversBySeries['Sharp'], driversBySeries['Amstrad'], driversBySeries['Tatung'], driversBySeries['NABU'], driversBySeries['Open']);

    // Active host series — set by detectHostSeries() during renderConfig().
    var activeHostSeries = null;
    var knownDrivers = allDrivers;

    // Detect the host series from the firmware persona string embedded in the page.
    // The RP2350 firmware reports its build target via %SK_PERSONA% (e.g.
    // "Z80 CPU (Tatung drivers, dbgsh)").  Extract the manufacturer name and
    // match against driversBySeries keys.
    // -----------------------------------------------------------------------
    //  Which CPU is the firmware driving?
    // -----------------------------------------------------------------------
    // Taken from the running firmware (%SK_PROCESSOR% -> "Z80" / "6502" / "6512"), NOT from the
    // config being edited: the form must match the hardware in front of the user even when they
    // load a config file written for a different target.
    //
    // The two families differ in more than naming. A 6502 has no separate I/O address space - its
    // peripherals are memory mapped - so there are no I/O regions to configure and no IN/OUT ports.
    // It has no /RFSH cycle, so no DRAM refresh divisor. And its bus pins are a different set
    // entirely: no /MREQ, /IORQ, /M1, /RFSH, /BUSRQ, /BUSACK or /HALT, but SYNC, R/W, RDY, S.O.,
    // two clock phases and DBE.
    function detectProcessor() {
        var el = document.getElementById('fw-processor');
        var proc = el ? (el.getAttribute('data-processor') || '') : '';
        proc = proc.replace(/^\s+|\s+$/g, '');
        // An unexpanded template variable means an old firmware; assume Z80, which is what every
        // build before the 6502 existed was.
        if (!proc || proc.charAt(0) === '%') return 'Z80';
        return proc;
    }

    function cpuIs6502() {
        var p = detectProcessor();
        return (p === '6502' || p === '6512' || p === '65C12');
    }

    // pico6809 (MC6809 / HD6309): the "6809" persona array, edited by renderPartition6809 /
    // collect6809Partition (see the 6809 partition section below).
    function cpuIs6809() {
        var p = detectProcessor();
        return (p === '6809' || p === '6309');
    }

    // The bus pins the user can override drive/slew on, per CPU. RP2350 GPIO order, matching the
    // firmware's pin maps in z80.pio and M6502.pio.
    var busPinsZ80  = 'A0,A1,A2,A3,A4,A5,A6,A7,A8,A9,A10,A11,A12,A13,A14,A15,D0,D1,D2,D3,D4,D5,D6,D7,' +
                      'RD,WR,BUSACK,HALT,M1,RFSH,MREQ,IORQ,BUSRQ,INT,WAIT,CLK,NMI,RESET';
    var busPins6502 = 'A0,A1,A2,A3,A4,A5,A6,A7,A8,A9,A10,A11,A12,A13,A14,A15,D0,D1,D2,D3,D4,D5,D6,D7,' +
                      'RNW,SYNC,SO,CLK1,CLK2,IRQ,RDY,CLK0,NMI,RES,CLK1_IN,OE_CLK,DBE,CLK2_IN';

    function busPinNames() {
        return (cpuIs6502() ? busPins6502 : busPinsZ80).split(',');
    }

    function detectHostSeries() {
        var el = document.getElementById('fw-persona');
        var persona = el ? (el.getAttribute('data-persona') || '') : '';
        for (var series in driversBySeries) {
            if (persona.indexOf(series) !== -1) return series;
        }
        return null;  // unknown — show all drivers
    }

    // ROM constraints per interface: minRom = initial entries, maxRom = hard limit.
    var interfaceRomLimits = {
        'RFS':      { minRom: 2, maxRom: 4 },
        'TZFS':     { minRom: 2, maxRom: 8 },
        'CMT':      { minRom: 0, maxRom: 0 },
        'BBC-MMC':  { minRom: 0, maxRom: 0 },
        'BBC-FDC':  { minRom: 0, maxRom: 0 },
        'BBC-NET':  { minRom: 0, maxRom: 0 },
        'BBC-SCSI': { minRom: 0, maxRom: 0 },
        'BBC-JIMRAM': { minRom: 0, maxRom: 0 },
        'BBC-PRN':  { minRom: 0, maxRom: 0 },
        'BBC-RS423': { minRom: 0, maxRom: 0 },
        'BBC-TTX':   { minRom: 0, maxRom: 0 },
        'CMT-ACI':  { minRom: 1, maxRom: 1, noLoadAddr: true },   // The card's PROM, fixed at $C100.
        'MZ-1E05':  { minRom: 1, maxRom: 1 },
        'MZ-1E14':  { minRom: 1, maxRom: 1 },
        'MZ-1E19':  { minRom: 0, maxRom: 1 },
        'MZ-1R12':  { minRom: 1, maxRom: 1 },
        'MZ-1R18':  { minRom: 0, maxRom: 0 },
        'MZ80AFI':  { minRom: 1, maxRom: 1 },
        'MZ80FIO':  { minRom: 1, maxRom: 1 },
        'MZ-8BFI':  { minRom: 0, maxRom: 0 },
        'X1FDC':    { minRom: 0, maxRom: 0 },
        'MZ-1R23':  { minRom: 0, maxRom: 0 },
        'MZ-1R37':  { minRom: 0, maxRom: 0 },
        'PIO-3034': { minRom: 0, maxRom: 0 },
        'Celestite': { minRom: 0, maxRom: 0 },
        'MZ-1E30':  { minRom: 0, maxRom: 1, noLoadAddr: true },
        'MZ-8BIO3': { minRom: 0, maxRom: 0 },
        'MZ-1E24':  { minRom: 0, maxRom: 0 },
        'FDC':      { minRom: 0, maxRom: 0 },
        'PRINTER':  { minRom: 0, maxRom: 0, noParams: true },
        'MEMORY':   { minRom: 0, maxRom: 0, noParams: true },
        'PAGEPROBE': { minRom: 0, maxRom: 0, noParams: true },
        'EinsteinFDC': { minRom: 0, maxRom: 0 },
        'NabuHCCA':    { minRom: 0, maxRom: 0 },
        'NabuRomWBW':  { minRom: 1, maxRom: 1, noLoadAddr: true },
        'NabuMenu':    { minRom: 0, maxRom: 0 }
    };

    // Interfaces whose base I/O port can be relocated (e.g. onto a custom Z80 board where the authentic
    // port is already in use). Each entry gives the card's default base port and how many consecutive
    // ports it occupies. The GUI shows a single "Base I/O Port" field defaulting to `base`; a value is
    // stored as one ioMap entry (srcAddr=default, dstAddr=chosen base), which the firmware driver reads
    // to relocate the card. Keep `base` in sync with each driver's *_DEFAULT_BASE constant.
    var interfaceRelocation = {
        'MZ-1R12':   { base: 0xF8, size: 3 },
        'MZ-1R18':   { base: 0xEA, size: 2 },
        'MZ-1R23':   { base: 0xB8, size: 2 },
        'MZ-1R37':   { base: 0xAC, size: 2 },
        'PIO-3034':  { base: 0x00, size: 4 },
        'MZ-8BIO3':  { base: 0xB0, size: 4 },
        'MZ-1E24':   { base: 0xB0, size: 4 },
        'MZ-1E05':   { base: 0xD8, size: 7 },
        'Celestite': { base: 0x60, size: 16 }
    };
    function getRelocation(ifName) { return interfaceRelocation[ifName] || null; }

    // Current base port stored in an interface's ioMap (lowercase dstaddr, as written below; falls back
    // to the card default when unset). Also tolerates a legacy camelCase dstAddr key.
    function ifaceBasePort(iface, reloc) {
        if (iface && iface.iomap && iface.iomap.length) {
            var d = iface.iomap[0];
            var v = (d.dstaddr != null) ? d.dstaddr : d.dstAddr;
            if (typeof v === 'number') return v;
        }
        return reloc.base;
    }

    // Interfaces whose base MEMORY address can be relocated (memory-mapped cards, e.g. the CMT cassette 8255).
    // Same idea as interfaceRelocation but the base is a Z80 MEMORY address, stored as one addrMap entry
    // (srcaddr=default, dstaddr=chosen base), which the firmware reads to overlay the 512-byte block containing it.
    var interfaceMemRelocation = {
        'CMT': { base: 0xE000, size: 0x200 }   // simple-family cassette 8255 window (default MZ-700/80K/80A E000-E1FF)
    };
    // Machines whose cassette deck is NOT memory-mapped, so the base-address field does not apply. The X1's
    // deck reads on 8255 Port B bit1 and is commanded through the sub-CPU - both fixed I/O ports.
    var noMemRelocMachines = { 'X1': { 'CMT': 1 } };
    function getMemRelocation(ifName, drvName) {
        if (drvName && noMemRelocMachines[drvName] && noMemRelocMachines[drvName][ifName]) return null;
        return interfaceMemRelocation[ifName] || null;
    }

    // Current base memory address stored in an interface's addrMap dstaddr (falls back to the card default).
    function ifaceBaseAddr(iface, reloc) {
        if (iface && iface.addrmap && iface.addrmap.length) {
            var d = iface.addrmap[0];
            var v = (d.dstaddr != null) ? d.dstaddr : d.dstAddr;
            if (typeof v === 'number') return v;
        }
        return reloc.base;
    }

    // Valid interfaces per driver — derived from interfaceFuncMap[] in each
    // driver source file (src/drivers/Sharp/MZ*.c).
    var driverInterfaces = {
        'MZ700':  ['RFS', 'TZFS', 'CMT', 'MZ-1E05', 'MZ-1E14', 'MZ-1E19', 'MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'PIO-3034', 'Celestite', 'MZ-8BIO3', 'MZ-1E24'],
        'MZ800':  ['RFS', 'TZFS', 'CMT', 'MZ80FIO', 'MZ80AFI', 'MZ-1E05', 'MZ-1E14', 'MZ-1E19', 'MZ-1E30', 'MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'MZ-8BFI', 'PIO-3034', 'Celestite', 'MZ-8BIO3', 'MZ-1E24'],
        'MZ1500': ['RFS', 'CMT', 'MZ-1E05', 'MZ-1E14', 'MZ-1E19', 'MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'PIO-3034', 'Celestite', 'MZ-8BIO3', 'MZ-1E24'],
        'MZ80K':  ['RFS', 'CMT', 'MZ80FIO', 'MZ80AFI', 'MZ-1E14', 'MZ-1E19', 'MZ-1R12', 'MZ-1R18', 'MZ-1R37', 'PIO-3034'],
        'MZ80A':  ['RFS', 'CMT', 'MZ80AFI', 'MZ-1E14', 'MZ-1E19', 'MZ-1R12', 'MZ-1R18', 'MZ-1R37', 'PIO-3034'],
        'MZ80B':  ['CMT', 'MZ-8BFI', 'MZ-1E14', 'MZ-1E19', 'MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'PIO-3034', 'Celestite', 'MZ-8BIO3', 'MZ-1E24'],
        'MZ2000': ['CMT', 'MZ-8BFI', 'MZ-1E14', 'MZ-1E19', 'MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'PIO-3034', 'Celestite'],
        'MZ2200': ['CMT', 'MZ-8BFI', 'MZ-1E14', 'MZ-1E19', 'MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'PIO-3034', 'Celestite'],
        'MZ2500': ['CMT', 'MZ-8BFI', 'MZ-1E14', 'MZ-1E19', 'MZ-1E30', 'MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'PIO-3034', 'Celestite'],
        'X1':     ['X1FDC', 'CMT'],
        'PCW9512': ['FDC', 'PRINTER', 'MEMORY', 'PAGEPROBE'],
        'PCW8256': ['FDC', 'PRINTER', 'MEMORY', 'PAGEPROBE'],
        'EinsteinTC01': ['EinsteinFDC'],
        'NabuPC':       ['NabuHCCA', 'NabuRomWBW', 'NabuMenu'],
        // Open (generic/experimenter) persona — only the machine-agnostic cards that need no
        // persona-specific driver support (pure I/O-port or memory-mapped devices).
        'Open': ['MZ-1R12', 'MZ-1R18', 'MZ-1R23', 'MZ-1R37', 'PIO-3034', 'MZ-8BIO3', 'MZ-1E24', 'MZ-1E05', 'Celestite'],
        // Open6502 (generic/experimenter) — the same idea, but every interface card in the tree is
        // written for the Z80 bus, so there is nothing yet a 6502 board could be offered. An EMPTY
        // list is required: without an entry here getDriverInterfaces() falls through to "every
        // interface there is", which is how the Z80 cards were appearing on a 6502.
        'Open6502': [],
        // BBC-B: same situation - no 6502 interface cards exist yet. Keep the explicit empty
        // entry so the all-interfaces fallback can never offer Z80 cards here.
        'BBC-B': ['CMT-UEF', 'BBC-MMC', 'BBC-FDC', 'BBC-NET', 'BBC-SCSI', 'BBC-JIMRAM', 'BBC-PRN', 'BBC-RS423', 'BBC-TTX'],
        'BBC-Master': ['CMT-UEF', 'BBC-MMC', 'BBC-FDC', 'BBC-NET', 'BBC-SCSI', 'BBC-JIMRAM', 'BBC-PRN', 'BBC-RS423', 'BBC-TTX'],
        // AppleI: the virtual ACI cassette card. The explicit list keeps the all-interfaces fallback
        // from offering Z80 cards.
        'AppleI': ['CMT-ACI']
    };

    // -----------------------------------------------------------------------
    //  Menu catalogue - titles and descriptions for the Add Driver / Add Interface menus.
    //  Taken from each driver's own header comment in src/drivers/, so the GUI says what the
    //  firmware says. A part number like MZ-1R18 is unguessable on its own, which is the whole
    //  reason the menus carry a description line. Anything missing here falls back to showing
    //  the bare name, so a new driver still appears in the menu before its entry is written.
    // -----------------------------------------------------------------------
    var driverCatalogue = {
        'MZ700':   { title: 'Sharp MZ-700',        blurb: 'Z80 home computer with 64K of RAM and a built-in cassette deck.' },
        'MZ800':   { title: 'Sharp MZ-800',        blurb: 'Successor to the MZ-700 and MZ-1500. Switches between MZ-700 and MZ-800 display modes at runtime.' },
        'MZ1500':  { title: 'Sharp MZ-1500',       blurb: 'MZ-700 successor with programmable character graphics, PSG sound and a built-in Quick Disk.' },
        'MZ80K':   { title: 'Sharp MZ-80K',        blurb: 'The original 1978 MZ, monochrome and cassette based. Covers the MZ-80C and MZ-1200 as well.' },
        'MZ80A':   { title: 'Sharp MZ-80A',        blurb: 'MZ-80K successor with a revised monitor ROM.' },
        'MZ80B':   { title: 'Sharp MZ-80B',        blurb: 'Business oriented Z80 machine with a built-in display and cassette deck.' },
        'MZ2000':  { title: 'Sharp MZ-2000',       blurb: 'MZ-80B successor, with a built-in display and cassette deck.' },
        'MZ2200':  { title: 'Sharp MZ-2200',       blurb: 'The MZ-2000 without monitor.' },
        'MZ2500':  { title: 'Sharp MZ-2500',       blurb: 'The Super MZ with advanced sound, graphics and MZ-80B/MZ-2000 compatibility.' },
        'X1':      { title: 'Sharp X1 / turbo',    blurb: 'The X1 family.' },
        'PCW9512': { title: 'Amstrad PCW-9512',    blurb: 'The CP/M word processor with the daisy wheel printer and 3.5\" 720K drives. PHYSICAL drives the bus exactly as a real Z80 (the gate array\'s marginal timing can cause occasional stray pixels); VIRTUAL runs the CPU from an internal shadow of memory - stable, noticeably faster, and immune to the machine\'s DRAM quirks - while the screen and hardware behave identically.' },
        'PCW8256': { title: 'Amstrad PCW-8256/8512', blurb: 'The original CP/M word processor: dot matrix printer and 3\" CF2 drives. Same machine as the 9512 bar the printer, so use this one for an 8256 or 8512. PHYSICAL drives the bus exactly as a real Z80 (occasional stray pixels possible from the gate array\'s marginal timing); VIRTUAL runs the CPU from an internal memory shadow - stable, noticeably faster (LocoScript visibly so), immune to DRAM quirks.' },
        'EinsteinTC01': { title: 'Tatung Einstein TC-01', blurb: 'Z80A machine running at 4MHz.' },
        'NabuPC':  { title: 'NABU PC', blurb: 'The 1984 NABU Network computer: Z80A at 3.58MHz, TMS9918A, AY-3-8910. VIRTUAL holds the 64K RAM and the IPL ROM (4K or 8K, from a driver ROM file or mirrored from the board) inside the picoZ80.' },
        'Open':    { title: 'Open / experimenter (Z80)',
                     blurb: 'A vanilla Z80 with no machine-specific hardware, for your own board. Lets an experimenter board use other machines\' interface cards - those that attach purely through the memory map or I/O ports and hold no machine-specific state.' },
        'Open6502': { title: 'Open / experimenter (6502)',
                      blurb: 'A vanilla 6502 with no machine-specific hardware, for your own board or any machine without a driver. No machine knowledge is assumed, so the bus engine runs fully conservative until the tuning below declares the map. On the Open6502 firmware, add catalogue devices below to build the board\'s peripherals.' },
        'AppleI':   { title: 'Apple I (Apple-1)',
                      blurb: 'The Apple I and its replicas (Replica 1, PE6502 ...): the machine\'s map arrives as bus-engine defaults (I/O window $C000-$DFFF for the ACI and PIA, CPU-owned RAM $0000-$7FFF - set the shadow window to 0x1000 on a 4K original), System ROMs load as virtual ROM (no load address = placed to end at $FFFF, so a Woz monitor lands at $FF00 and an 8K BASIC+monitor image at $E000), and the terminal can be the machine\'s own, a virtual one on a USB serial port, or both. The CMT-ACI interface adds a virtual cassette card (WAV/AIFF/BIN tapes, recordings saved back). Needs the Apple6502 firmware variant.' },
        'BBC-Master': { title: 'Acorn BBC Master 128',
                      blurb: 'The pico in a Master 128\'s 65SC12 socket (set the CPU type to 65C12). The BBC-B driver in Master-HOST mode: the Master memory model (ROMSEL with ANDY, the on-board 1770 at $FE24/$FE28, MOS 3.x) applies, but the shadow RAM, ACCCON, CMOS and both VIAs are the machine\'s own and are not emulated. Every sideways bank and the MOS are sockets you may override from the SD card; the virtual interfaces (MMFS card, floppy controller, cassette, Econet, Winchester SCSI/IDE, JIM paged RAM, printer, RS423, Teletext adapter) replace their on-board counterparts when enabled, and CMOS/RTC = Virtual replaces the HD146818 and its battery (edited on the Master CMOS page).' },
        'BBC-B':    { title: 'Acorn BBC Model B',
                      blurb: 'Carries the Model B\'s machine knowledge: I/O window, shadow-write window, ROMSEL paging and burst depth arrive as driver defaults (the hardware-proven values), each overridable below. Type PHYSICAL runs every RAM cycle on the bus like a real 6502; its timing setting holds the CPU to the machine\'s clock (Locked to bus, the default) or lets it run unpaced (Free). Type VIRTUAL keeps the CPU\'s RAM inside the pico - only screen memory is written to the machine, tracked through mode changes - and captures the physical ROMs at boot, so the CPU runs far faster; the VIRTUAL speed setting paces it (Real or Max). Needs the BBC6502 firmware variant. On a BBC Model A host, the Model A option overlays 16K virtual RAM to make it a 32K machine (VIRTUAL already does). Master mode gives the machine the Master 128 memory model (MOS 3.x in the OS socket) with a virtual CMOS/RTC in place of the chip it does not have, persisted and clocked from the ESP32, edited on the Master CMOS page. The same virtual interfaces as the Master\'s are available below: MMFS card, floppy controller, cassette, Econet, Winchester SCSI/IDE, JIM paged RAM, printer, RS423 and the Teletext adapter, each on its usual addresses.' }
    };

    var interfaceCatalogue = {
        'RFS':       { title: 'RFS - ROM Filing System',      blurb: 'Monitor plus ROM based filing system, supports SD cards and CP/M.' },
        'TZFS':      { title: 'TZFS - Tranzputer Filing System', blurb: 'Monitor and filing system from the tranzputer cards, adding SD disk and CP/M support.' },
        'CMT':       { title: 'Virtual Cassette Deck',        blurb: 'Plays and records tape images held on the SD card in place of the real deck.' },
        'BBC-FDC':   { title: 'Floppy Controller (8271 / 1770)', blurb: 'A virtual floppy controller with two two-sided drives served from disc images on the SD card; writes go back to the image after a short settle. Chip 8271 = the Model B\'s own controller at $FE80 (Acorn DFS 0.90/1.20, Watford, Solidisk 8271 ROMs; SSD/DSD/MMB discs). Chip 1770 = a WD1770 behind a drive-control latch: the Acorn Model B upgrade board ($FE80 latch, $FE84 chip - Acorn DFS 2.2x, Solidisk/Watford DDFS, ADFS 1.3x) or the Master 128\'s on-board controller ($FE24/$FE28 - the Master MOS DFS/ADFS banks are then preset). The 1770 also serves double-density DDFS images and ADFS (.adf/.adl). A real 8271 in the machine is left idle.' },
        'BBC-NET':   { title: 'Econet (AUN over IP)',              blurb: 'A virtual Econet module: the 68B54 ADLC at $FEA0 and the station-number links at $FE18, exactly as the NFS 3.60 / ANFS 4.x ROMs expect, carried over the pico\'s WiFi or USB network link as AUN (Acorn Universal Networking - Econet packets in UDP, port 32768). Any AUN fileserver serves the BBC: the bundled aund or PiEconetBridge daemons (tools/econet in the source tree), BeebEm-compatible servers, RISC OS machines. Station 0 = take the low byte of the pico\'s IP address (the AUN convention); the fileserver is station 254 at the address given, or <subnet>.254 when none is given. Put an NFS/ANFS ROM in a sideways socket. The real Econet module in the machine stays idle.' },
        'BBC-MMC':   { title: 'MMFS Card (User Port)',           blurb: 'A virtual SD card behind the User VIA for the MMFS and MMFS2 ROMs (user-port and TurboMMC builds). Give it a DIRECTORY on the pico\'s SD card (e.g. mmfs) and it is presented as a FAT32 card of that directory tree: MMFS2 sees the .ssd/.dsd images and sub-directories (*DCAT, *DDIR, *DIN name), and a BEEB.MMB placed in that directory serves the original MMFS at the same time. Give it an .mmb file instead and only that MMB is presented (as BEEB.MMB on a FAT16 card). Port B writes never reach the real user port, so a physical MMFS card can stay fitted. The directory is catalogued at boot - re-apply the config (or \'bbc mmc rescan\') after adding images.' },
        'BBC-RS423': { title: 'RS423 serial port (USB or TCP)', blurb: 'The BBC\'s RS423 serial port: the 6850 ACIA at $FE08 and the Serial ULA at $FE10 in their RS423 role (ULA bit 6 - *FX 2 / *FX 3 select it, *FX 7 / *FX 8 set the baud rates), carried to the pico\'s third USB serial port (a terminal program on the PC sees a plain serial port) or over TCP through the ESP32: listen on a port for one terminal (tcp://:2323 - connect with telnet or PuTTY raw), or connect out to a host (tcp://192.168.1.10:6400 - the null modem to a telnet BBS or a file-transfer server). Bytes are delivered and accepted at the selected baud (75 to 19200, 10 bit-times each) so period transfer software that times on the line works; unpaced is as fast as the ACIA is read. RTS from the control register holds incoming bytes back (the MOS negates it when its buffer fills), CTS is held asserted, DCD clear. Layered over the cassette driver\'s ACIA model: while the ULA selects the cassette, the tape keeps working as before. Serial printing (*FX 5,2) flows out the same way.' },
        'BBC-TTX':   { title: 'Teletext adapter (Acorn, 1 MHz bus)', blurb: 'The Acorn Teletext adapter at $FC10-$FC13 for the Acorn Teletext ROM (ATS / TFS) in a sideways socket: the status and control latch, the row counter and the 16-row packet buffer the ROM reads after each field interrupt (50 Hz), so *TELETEXT page viewing and *TELESOFT downloads work as on the real box. The broadcast comes from the four channels of the control latch, each a source of your choosing: a file on the SD card - a .t42 raw packet stream (42-byte packets, 16 to a field, as vhs-teletext and the Teletext Archive produce) or a BeebEm-style capture of 860-byte fields - played in a loop; or tcp://a.b.c.d:port, a teletext packet server of the kind BeebEm uses (frames of two fields of 16 x 42 bytes, 19761 + channel by convention) through the ESP32\'s WiFi. Only the channel the ROM has selected is served and the source follows its channel selection. The pages, subtitles and Telesoftware are whatever the recording or the server carries. 32 KB of PSRAM for the field buffer.' },
        'BBC-PRN':   { title: 'Printer (parallel port, spooled to the SD card)', blurb: 'A virtual parallel printer on the User VIA: the MOS printer driver (*FX 5,1, VDU 2) writes each byte to port A with a CA2 strobe and sends the next from the CA1 acknowledge interrupt, which the card raises 50 us after each byte. Everything printed is captured raw - control codes included - into a job file on the SD card (<folder>/<date-time>.prn, or printNNNN.prn until the clock is set); a job ends after a few seconds without a byte, or at a form feed if asked. Get it to paper from the File Manager (download, then print raw: lp -o raw file.prn, or the tools/prnspool.py helper on a PC which polls for new jobs and hands them to the system spooler), or give a network printer\'s raw port (raw://a.b.c.d:9100) and each job is streamed there as it ends - plain text prints on almost any printer that way, Epson ESC/P graphics only on one that speaks it. Shares the User VIA with the virtual MMFS card (port B stays with the card); a real printer on the user port works again when the printer is switched to Real in the Printer menu, or when this card is off.' },
        'BBC-JIMRAM': { title: 'JIM paged RAM (1 MHz bus, Pi1MHz convention)', blurb: 'Expansion RAM in the pico\'s PSRAM, paged into JIM ($FD00-$FDFF) a 256-byte page at a time by the page registers at $FCFD (address bits 16-23) and $FCFE (bits 8-15), the convention Pi1MHz established and which software written for its RAM (its JIM_Init payloads, MMFS2\'s optional buffer) uses. Size 64 KB to 2 MB; addresses wrap at the size. Optionally decodes the byte-mode window too ($FC00-$FC02 a 24-bit address, $FC03 the byte, stepping on after each access) - off by default because $FC00-$FC03 is the test-hardware block other boards use. An image file (JIM_Init.bin) can be loaded into it at boot. For a RAM-backed DISC use "ram:<size>" in a floppy or Winchester slot instead: no ROM needs to know it is RAM.' },
        'BBC-SCSI':  { title: 'Winchester (Acorn SCSI / 8-bit IDE, 1 MHz bus)', blurb: 'A virtual hard disc interface on the 1 MHz bus serving up to four images from the SD card as ADFS drives :0 to :3. Controller SCSI = the Acorn SCSI host adapter at $FC40-$FC43 for ADFS 1.30 (Model B with a 1770) and ADFS 1.50 (Master), with the Acorn Winchester utilities (SuperForm, HDINIT) working as on a real drive. Controller IDE = the 8-bit IDE / CompactFlash interface at $FC40-$FC47 of J.G. Harston\'s BBC IDE board and the RetroClinic kits, for ADFS 1.33/1.53 IDE and JGH\'s HDInit; drives :0 and :1 are IDE device 0, :2 and :3 device 1. The same images serve either controller: raw 256-byte sectors - BeebEm\'s scsi0.dat / ide0.dat, RetroClinic\'s CompactFlash .dat and the archives\' blank NNMbHDD.adl discs load as they are; a 22-byte .dsc beside an image holds the geometry the Acorn Winchester utilities (HDINIT) write, and is synthesised from the file size when absent. Reads and writes go through a PSRAM block cache (write-back, 300 ms settle) exactly as the floppy controller\'s; the cache takes what the PSRAM arena has left, so a large tape buffer set (CMT-UEF) competes with it. A drive marked readonly in the config refuses writes with disc error 17.' },
        'CMT-ACI':   { title: 'Cassette (ACI - Apple Cassette Interface)', blurb: 'A virtual ACI card at $C000-$C0FF with tapes on the SD card: WAV or AIFF recordings (any rate, 8/16-bit, mono/stereo - demodulated as the card does) or raw binaries (one record each), played at the card\'s own timing at any CPU speed. W recordings are saved as cmt/apple1/ACI_nnn.wav (playable into a real Apple I) + .bin and go straight into the deck. The ROM entry is the card\'s PROM, the 256-byte ACI firmware (e.g. roms/apple1/wozaci.rom), placed at $C100; leave it empty to use a real ACI card\'s PROM or a driver ROM already at $C100. C100R, then e.g. 0300.0FFFR, as on the real machine. Leader = the minimum tone played before each record (the firmware\'s own settle delay is always waited out).' },
        'CMT-UEF':   { title: 'Cassette (UEF Tape Deck)',     blurb: 'Plays UEF tape images (plain or gzipped) from the SD card into the BBC\'s cassette port: a virtual 6850 ACIA + Serial ULA served at authentic 1200/300 baud, motor-controlled by the MOS. *TAPE then CH."" as on the real machine.' },
        'MZ-1E05':   { title: 'MZ-1E05 Floppy Controller',    blurb: 'The Sharp floppy disk controller for the MZ-700.' },
        'MZ-1E14':   { title: 'MZ-1E14 Quick Disk Interface', blurb: 'Quick Disk interface for the MZ-700, driving an external MZ-1F11 deck.' },
        'MZ-1E19':   { title: 'MZ-1E19 Quick Disk Controller', blurb: 'Quick Disk controller for machines whose ROM already carries QD firmware, such as the MZ-800.' },
        'MZ-1E24':   { title: 'MZ-1E24 Dual RS-232C',         blurb: 'Two serial channels, register compatible with the MZ-8BIO3. Both appear as USB serial ports.' },
        'MZ-1E30':   { title: 'MZ-1E30 SASI Interface',       blurb: 'SASI hard disk interface for the MZ-2500 and MZ-2800.' },
        'MZ-1R12':   { title: 'MZ-1R12 32K RAMFILE',          blurb: 'Battery backed 32K RAM file. Its contents persist to a file on the SD card.' },
        'MZ-1R18':   { title: 'MZ-1R18 64K RAM Board',        blurb: 'Adds 64K of expansion RAM.' },
        'MZ-1R23':   { title: 'MZ-1R23 Kanji ROM',            blurb: 'Kanji ROM board. Also covers the MZ-1R24 dictionary ROM.' },
        'MZ-1R37':   { title: 'MZ-1R37 640K EMM',             blurb: 'Expanded memory board of 640K. Unlike the PIO-3034 it has no address auto-increment.' },
        'MZ80FIO':   { title: 'MZ-80FIO Floppy Interface',    blurb: 'Floppy interface for the MZ-80K, C and 1200, built on the T3444M controller rather than a WD1773.' },
        'MZ80AFI':   { title: 'MZ-80A Floppy Controller',     blurb: 'The MZ-80A floppy controller. Much like the MZ-1E05, but with hardware DRQ acceleration.' },
        'MZ-8BFI':   { title: 'MZ-8BFI Floppy Interface',     blurb: 'Floppy interface for the MZ-80B and MZ-2000 line, also sold as the E0054PA.' },
        'MZ-8BIO3':  { title: 'MZ-8BIO3 Dual RS-232C',        blurb: 'Z80 SIO based dual serial card. Both channels are bridged to USB serial ports.' },
        'PIO-3034':  { title: 'PIO-3034 320K EMM',            blurb: 'I-O DATA expanded memory board of 320K, with address auto-increment.' },
        'Celestite': { title: 'Celestite LAN Board',          blurb: 'W5100 based network card. Its networking runs over the WiFi of the ESP32.' },
        'X1FDC':     { title: 'X1 Floppy Controller',         blurb: 'The built-in MB8877A 5.25 inch controller of the X1, serving disk images from SD.' },
        'FDC':       { title: 'PCW Floppy Controller',        blurb: 'The uPD765 floppy controller of the PCW, serving DSK images from SD.' },
        'PRINTER':   { title: 'PCW Printer',                  blurb: 'The built-in printer port of the PCW - daisy wheel on the 9512, dot matrix on the 8256/8512. Set VIRTUAL to answer as a ready printer when none is attached, PHYSICAL to pass through to a real one.' },
        'PAGEPROBE': { title: 'PCW Bank-Decode Probe (diagnostic)', blurb: 'One-shot diagnostic: empirically maps how this machine\'s gate array decodes every bank-register value, printing the result to the debug log. The machine is sacrificed to the measurement (no boot) - disable again afterwards. Set VIRTUAL to run.' },
        'MEMORY':    { title: 'PCW Memory Expansion',       blurb: 'Appends extra banked memory above the machine\'s own RAM, served from the picoZ80\'s PSRAM - a 256K PCW-8256 gains up to 1.25MB more, which CP/M sizes into a much larger M: RAM drive. Set VIRTUAL to enable. Works in both driver modes.' },
        'EinsteinFDC': { title: 'Einstein Floppy Controller', blurb: 'The WD1770 floppy controller of the Einstein TC-01.' },
        'NabuHCCA':    { title: 'NABU Network Adapter (HCCA)', blurb: 'VIRTUAL serves .nabu / .pak images from the SD card, so the NABU boots with no adapter attached. Param file: an image directory (default nabu) or a .nabu file to boot as image 000001. PHYSICAL uses the real adapter (or a serial bridge) on the HCCA socket.' },
        'NabuRomWBW':  { title: 'RomWBW Card', blurb: 'VIRTUAL replaces the memory map with the RomWBW card: 512K ROM and 512K RAM behind its MMU, a 16C550 serial port (ports 48-4F, on USB serial port 2) and an IDE interface (ports 60-63). ROM: the 512K NABU_std.rom. Param files: the IDE master and slave raw disk images. Needs the NABU PC driver VIRTUAL.' },
        'NabuMenu':    { title: 'Boot Menu', blurb: 'VIRTUAL shows a menu at power on and reset: browse the SD card and boot a .nabu or .pak, or boot from the real adapter on the HCCA socket. Param file: the start directory (default nabu), whose menu.cfg keeps the last choice and the autoboot delay. Needs the NABU PC driver VIRTUAL. Not together with the RomWBW card.' }
    };

    // Look up a menu entry, falling back to the bare name so an unlisted driver or card still
    // appears rather than vanishing from the menu.
    function catEntry(cat, name) {
        return cat[name] || { title: name, blurb: '' };
    }

    // Render one catalogue entry as a dropdown menu item, in the same shape the Devices menu uses.
    function catMenuItem(cat, name, action, dataAttr) {
        var e = catEntry(cat, name);
        var html = '<li><a href="#" data-action="' + action + '" ' + dataAttr + '="' + name + '">';
        html += '<strong>' + e.title + '</strong>';
        if (e.blurb) html += '<br><small class="text-muted">' + e.blurb + '</small>';
        return html + '</a></li>';
    }

    // Per-driver ROM-limit overrides. Some interfaces need a ROM on one host but not another.
    // e.g. the MZ-1E05 floppy needs its FDC IPL ROM on the MZ-700, but the MZ-800 (like the other
    // Sharp machines with a built-in FDC) has floppy support in its own IPL, so no ROM is required.
    var driverIfRomOverride = {
        'MZ800': { 'MZ-1E05': { minRom: 0, maxRom: 0 } }
    };

    // Get the ROM limit for a given interface name, optionally for a specific host driver.
    function getIfRomLimits(ifName, drvName) {
        if (drvName && driverIfRomOverride[drvName] && driverIfRomOverride[drvName][ifName])
            return driverIfRomOverride[drvName][ifName];
        return interfaceRomLimits[ifName] || { minRom: 0, maxRom: 4 };
    }

    // Get valid interfaces for a driver name.
    function getDriverInterfaces(drvName) {
        // Fallback hardening: every interface card in the tree is Z80-bus code, so an unlisted
        // driver on a 6502 host gets NONE - the all-interfaces default is a Z80-only convenience
        // and must never leak Z80 cards onto a 6502 driver panel.
        if (cpuIs6502()) return driverInterfaces[drvName] || [];
        return driverInterfaces[drvName] || Object.keys(interfaceRomLimits);
    }

    // -----------------------------------------------------------------------
    //  File Browser Modal
    // -----------------------------------------------------------------------

    // The target input element that will receive the selected file path.
    var _fileBrowseTarget = null;
    // Base path on the SD card (matches the server's fsPath mount point).
    var _fileBrowseBasePath = '/sdcard';
    var _fileBrowseCurPath = _fileBrowseBasePath;

    // Inject the modal HTML once into the page.
    function ensureFileBrowserModal() {
        if ($('#cfgFileBrowserModal').length) return;
        var html = '<div id="cfgFileBrowserModal" class="modal fade" tabindex="-1" role="dialog">';
        html += '<div class="modal-dialog" role="document">';
        html += '<div class="modal-content">';
        html += '<div class="modal-header" style="background:#428bca;color:#fff;padding:10px 15px;">';
        html += '<button type="button" class="close" data-dismiss="modal" style="color:#fff;opacity:0.8;">&times;</button>';
        html += '<h4 class="modal-title"><i class="fa fa-folder-open"></i> Select File</h4>';
        html += '</div>';
        html += '<div id="cfgFBPath" style="padding:8px 15px;background:#e8f4ff;border-bottom:1px solid #d0e0f0;font-size:12px;word-break:break-all;"></div>';
        html += '<div class="modal-body" style="padding:0;max-height:50vh;overflow-y:auto;">';
        html += '<table class="table table-hover" style="margin-bottom:0;"><thead><tr><th style="font-size:12px;">Name</th></tr></thead>';
        html += '<tbody id="cfgFBListing"><tr><td>Loading...</td></tr></tbody></table>';
        html += '</div>';
        html += '<div class="modal-footer" style="padding:10px 15px;">';
        html += '<button type="button" class="btn btn-default btn-sm" data-dismiss="modal">Cancel</button>';
        html += '</div>';
        html += '</div></div></div>';
        $('body').append(html);
    }

    // Load a directory listing into the modal.
    function fileBrowserLoad(path) {
        _fileBrowseCurPath = path;
        $('#cfgFBPath').html('<strong>Path:</strong> ' + $('<span>').text(path).html());
        var $tbody = $('#cfgFBListing');
        $tbody.html('<tr><td><i class="fa fa-spinner fa-spin"></i> Loading...</td></tr>');

        $.getJSON('/list?path=' + encodeURIComponent(path))
            .done(function(arr) {
                $tbody.empty();
                if (arr.length === 0) {
                    $tbody.html('<tr><td style="color:#777;">Empty directory</td></tr>');
                    return;
                }
                // Sort: ".." first, then directories alphabetically, then files alphabetically.
                arr.sort(function(a, b) {
                    if (a.name === '..') return -1;
                    if (b.name === '..') return 1;
                    if (a.is_dir !== b.is_dir) return a.is_dir ? -1 : 1;
                    return a.name.toLowerCase().localeCompare(b.name.toLowerCase());
                });
                $.each(arr, function(i, entry) {
                    var $tr = $('<tr>');
                    var $td = $('<td style="font-size:12px;cursor:pointer;">');
                    if (entry.is_dir) {
                        var dirPath;
                        if (entry.name === '..') {
                            var parts = path.split('/');
                            parts.pop();
                            dirPath = parts.join('/') || _fileBrowseBasePath;
                        } else {
                            dirPath = path + (path.endsWith('/') ? '' : '/') + entry.name;
                        }
                        $td.html('<i class="fa fa-folder" style="color:#f0ad4e;margin-right:6px;"></i><b>' + $('<span>').text(entry.name).html() + '</b>');
                        $td.on('click', function() { fileBrowserLoad(dirPath); });
                    } else {
                        var filePath = path + (path.endsWith('/') ? '' : '/') + entry.name;
                        $td.html('<i class="fa fa-file-o" style="color:#888;margin-right:6px;"></i>' + $('<span>').text(entry.name).html());
                        $td.on('click', function() { fileBrowserSelect(filePath); });
                    }
                    $tr.append($td);
                    $tbody.append($tr);
                });
            })
            .fail(function() {
                $tbody.html('<tr><td style="color:#d9534f;">Failed to load directory</td></tr>');
            });
    }

    // Called when a file is selected in the browser.
    function fileBrowserSelect(fullPath) {
        // Strip the base SD card mount prefix to get the relative path.
        var relPath = fullPath;
        if (relPath.indexOf(_fileBrowseBasePath + '/') === 0) {
            relPath = relPath.substr(_fileBrowseBasePath.length + 1);
        }
        if (_fileBrowseTarget) {
            _fileBrowseTarget.val(relPath);
        }
        $('#cfgFileBrowserModal').modal('hide');
    }

    // Open the file browser for a given input element and optional start directory.
    function openFileBrowser($input, startDir) {
        ensureFileBrowserModal();
        _fileBrowseTarget = $input;
        // If the input already has a value, try to start in its parent directory.
        var currentVal = ($input.val() || '').trim();
        var startPath = startDir || _fileBrowseBasePath;
        if (currentVal) {
            var lastSlash = currentVal.lastIndexOf('/');
            if (lastSlash > 0) {
                startPath = _fileBrowseBasePath + '/' + currentVal.substring(0, lastSlash);
            }
        }
        fileBrowserLoad(startPath);
        $('#cfgFileBrowserModal').modal('show');
    }

    // -----------------------------------------------------------------------
    //  Unique ID Generator
    // -----------------------------------------------------------------------
    var _idCounter = 0;
    function uid(prefix) {
        return (prefix || 'cfg') + '-' + (++_idCounter);
    }

    // -----------------------------------------------------------------------
    //  Core Settings Renderer
    // -----------------------------------------------------------------------

    // Render one pin override table row.
    function renderPinOverrideRow(pinNames, ovr) {
        var pinOpts = '<option value="">-- Select --</option>';
        for (var pi = 0; pi < pinNames.length; pi++)
            pinOpts += '<option value="' + pinNames[pi] + '">' + pinNames[pi] + '</option>';
        var driveOpts = '<option value="">Default</option><option value="0">2 mA</option><option value="1">4 mA</option><option value="2">8 mA</option><option value="3">12 mA</option>';
        var slewOpts = '<option value="">Default</option><option value="0">Slow</option><option value="1">Fast</option>';
        var schmittOpts = '<option value="">Default</option><option value="0">Off</option><option value="1">On</option>';
        var pullOpts = '<option value="">Default</option><option value="0">Float</option><option value="1">Pull-up</option><option value="2">Pull-down</option>';
        var r = '<tr>';
        r += '<td><select class="form-control input-sm pin-name">' + pinOpts + '</select></td>';
        r += '<td><select class="form-control input-sm pin-drive">' + driveOpts + '</select></td>';
        r += '<td><select class="form-control input-sm pin-slew">' + slewOpts + '</select></td>';
        r += '<td><select class="form-control input-sm pin-schmitt">' + schmittOpts + '</select></td>';
        r += '<td><select class="form-control input-sm pin-pull">' + pullOpts + '</select></td>';
        r += '<td><button type="button" class="btn btn-danger btn-xs btn-remove-pin">&times;</button></td>';
        r += '</tr>';
        return r;
    }

    // Core clock / voltage a partition gets when its config does not say: the minimum each CPU family
    // has been seen to need in testing. A 6502 does not run at 150MHz (it needs 280-300MHz), so 300MHz
    // at 1.30V; a BBC Model B / Master (or a 65C12) needs 330MHz at 1.40V. The 6809 bus engine is the
    // 6502's design, measured at 250-340MHz, so it takes the 6502 figure. The Z80 keeps 240MHz / 1.10V.
    // parts: the partition object(s) the core serves - the global core passes both partitions and
    // follows the more demanding one.
    function partNeedsBbcCore(part) {
        if (!part || typeof part !== 'object') return false;
        if (part.cputype === '65C12') return true;
        var drv = Array.isArray(part.drivers) ? part.drivers : [];
        for (var i = 0; i < drv.length; i++) {
            var d = drv[i] || {};
            if ((d.name === 'BBC-B' || d.name === 'BBC-Master') && d.enable !== 0 && d.enable !== false) return true;
        }
        return false;
    }
    function coreDefaultsFor(parts) {
        if (cpuIs6502()) {
            var list = Array.isArray(parts) ? parts : [parts];
            for (var i = 0; i < list.length; i++)
                if (partNeedsBbcCore(list[i])) return { voltage: 1.40, cpufreq: 330000000 };
            return { voltage: 1.30, cpufreq: 300000000 };
        }
        if (cpuIs6809()) return { voltage: 1.30, cpufreq: 300000000 };
        return { voltage: 1.10, cpufreq: 240000000 };
    }

    function renderCoreSection(containerId, coreObj, title, isPartition, defs) {
        var id = uid('core');
        defs = defs || coreDefaultsFor(null);
        $('#' + containerId).data('coreDefaults', defs);
        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-cog"></i> ' + title + ' <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body cfg-core-form">';
        html += '<form class="form-horizontal">';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Core Voltage (V)</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="number" class="form-control" data-field="voltage" step="0.05" min="0.85" max="1.50" value="' + (coreObj.voltage || defs.voltage) + '">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">0.85V - 1.50V in 0.05V steps</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">CPU Frequency (MHz)</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="number" class="form-control" data-field="cpufreq" step="10" min="100" max="400" value="' + freqToMHz(coreObj.cpufreq || defs.cpufreq) + '">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">100 - 400 MHz (warning above 330 MHz)' +
            (cpuIs6502() || cpuIs6809() ? '. Minimum seen to work: ' + freqToMHz(defs.cpufreq) + ' MHz at ' + defs.voltage.toFixed(2) + ' V - a 6502 will not run at 150 MHz' : '') + '</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">PSRAM Frequency (MHz)</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="number" class="form-control" data-field="psramfreq" step="1" min="50" max="166" value="' + freqToMHz(coreObj.psramfreq || 133000000) + '">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">50 - 166 MHz (warning above 133 MHz)</span>';
        html += '</div>';

        // Partition cores carry the bus-level settings; the global RP2350 core does not.
        if (isPartition) {
            // /RFSH refresh divisor - Z80 only. A 6502 has no refresh cycle at all; machines built
            // around it refresh DRAM from the video circuitry, so there is nothing here to set.
            if (!cpuIs6502()) {
            var refreshVal = (typeof coreObj.z80refresh === 'number') ? coreObj.z80refresh : (coreObj.z80refresh ? 1 : 0);
            html += '<div class="form-group">';
            html += '<label class="col-sm-3 control-label">Z80 Refresh</label>';
            html += '<div class="col-sm-3">';
            html += '<input type="number" min="0" max="4096" step="1" class="form-control" data-field="z80refresh" value="' + refreshVal + '" title="0 = off, 1 = every fetch, N &gt; 1 = one refresh cycle every N fetches">';
            html += '</div>';
            html += '<span class="help-block col-sm-6" style="font-size:11px;">DRAM refresh / peripheral clocking when executing from virtual ROM/RAM. 0 = off, 1 = every opcode fetch (full), N &gt; 1 = one refresh/M1 cycle every N fetches (targeted: lower overhead, keeps peripherals such as a Z80-PIO interrupt clocked)</span>';
            html += '</div>';
            }

            // GPIO Drive Strength (per pin group): 0=2mA, 1=4mA, 2=8mA, 3=12mA
            var driveOpts = '<option value="0">2 mA</option><option value="1">4 mA</option><option value="2">8 mA</option><option value="3">12 mA</option>';
            html += '<div class="form-group">';
            html += '<label class="col-sm-3 control-label">Drive Strength</label>';
            html += '<div class="col-sm-9"><div class="row">';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Address</label><select class="form-control input-sm" data-field="addrDrive">' + driveOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Data</label><select class="form-control input-sm" data-field="dataDrive">' + driveOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Control</label><select class="form-control input-sm" data-field="ctrlDrive">' + driveOpts + '</select></div>';
            html += '</div><span class="help-block" style="font-size:11px;">GPIO drive strength per bus group. A real Z80 or 6502 drives 2mA. Reduce for EMI-sensitive hosts.</span></div>';
            html += '</div>';

            // GPIO Slew Rate (per pin group): 0=slow, 1=fast
            var slewOpts = '<option value="0">Slow</option><option value="1">Fast</option>';
            html += '<div class="form-group">';
            html += '<label class="col-sm-3 control-label">Slew Rate</label>';
            html += '<div class="col-sm-9"><div class="row">';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Address</label><select class="form-control input-sm" data-field="addrSlew">' + slewOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Data</label><select class="form-control input-sm" data-field="dataSlew">' + slewOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Control</label><select class="form-control input-sm" data-field="ctrlSlew">' + slewOpts + '</select></div>';
            html += '</div><span class="help-block" style="font-size:11px;">GPIO edge rate per bus group. Slow reduces EMI/crosstalk.</span></div>';
            html += '</div>';

            // GPIO Schmitt Trigger (per pin group): 0=off, 1=on
            var schmittOpts = '<option value="0">Off</option><option value="1">On</option>';
            html += '<div class="form-group">';
            html += '<label class="col-sm-3 control-label">Schmitt Trigger</label>';
            html += '<div class="col-sm-9"><div class="row">';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Address</label><select class="form-control input-sm" data-field="addrSchmitt">' + schmittOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Data</label><select class="form-control input-sm" data-field="dataSchmitt">' + schmittOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Control</label><select class="form-control input-sm" data-field="ctrlSchmitt">' + schmittOpts + '</select></div>';
            html += '</div><span class="help-block" style="font-size:11px;">Input hysteresis. On helps reject noise on inputs (/WAIT, /INT, CLK).</span></div>';
            html += '</div>';

            // GPIO Pull Resistor (per pin group): 0=float, 1=pull-up, 2=pull-down
            var pullOpts = '<option value="0">Float</option><option value="1">Pull-up</option><option value="2">Pull-down</option>';
            html += '<div class="form-group">';
            html += '<label class="col-sm-3 control-label">Pull Resistor</label>';
            html += '<div class="col-sm-9"><div class="row">';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Address</label><select class="form-control input-sm" data-field="addrPull">' + pullOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Data</label><select class="form-control input-sm" data-field="dataPull">' + pullOpts + '</select></div>';
            html += '<div class="col-sm-3"><label style="font-size:11px;">Control</label><select class="form-control input-sm" data-field="ctrlPull">' + pullOpts + '</select></div>';
            html += '</div><span class="help-block" style="font-size:11px;">Internal pull resistors. Pull-up prevents floating on inactive outputs.</span></div>';
            html += '</div>';

            // Per-pin overrides
            var pinNames = busPinNames();
            html += '<div class="form-group">';
            html += '<label class="col-sm-3 control-label">Pin Overrides</label>';
            html += '<div class="col-sm-9">';
            html += '<table class="table table-condensed table-bordered" id="pinOverrides-' + containerId + '" style="font-size:11px; margin-bottom:5px;">';
            html += '<thead><tr><th>Pin</th><th>Drive</th><th>Slew</th><th>Schmitt</th><th>Pull</th><th></th></tr></thead><tbody>';
            // Render existing overrides.
            var ovr = coreObj.pinOverrides || [];
            for (var oi = 0; oi < ovr.length; oi++) {
                html += renderPinOverrideRow(pinNames, ovr[oi]);
            }
            html += '</tbody></table>';
            html += '<button type="button" class="btn btn-success btn-xs" id="addPinOverride-' + containerId + '">+ Add Pin Override</button>';
            html += '<span class="help-block" style="font-size:11px;">Override drive/slew for individual pins. Uses group default if left blank.</span>';
            html += '</div></div>';
        }

        html += '</form>';
        html += '</div></div></div></div>';

        $('#' + containerId).html(html);

        // Bind live validation warnings to this core section.
        bindCoreWarnings($('#' + containerId));

        // Set GPIO select values and bind pin override buttons (partition only, deferred).
        if (isPartition) {
            var pinNames = busPinNames();
            var _cid = containerId, _cobj = coreObj, _pinNames = pinNames;
            setTimeout(function() {
                var $c = $('#' + _cid);
                $c.find('[data-field="addrDrive"]').val(_cobj.addrDrive || 0);
                $c.find('[data-field="dataDrive"]').val(_cobj.dataDrive || 0);
                $c.find('[data-field="ctrlDrive"]').val(_cobj.ctrlDrive || 0);
                $c.find('[data-field="addrSlew"]').val(_cobj.addrSlew || 0);
                $c.find('[data-field="dataSlew"]').val(_cobj.dataSlew || 0);
                $c.find('[data-field="ctrlSlew"]').val(_cobj.ctrlSlew || 0);
                $c.find('[data-field="addrSchmitt"]').val(_cobj.addrSchmitt || 0);
                $c.find('[data-field="dataSchmitt"]').val(_cobj.dataSchmitt || 0);
                $c.find('[data-field="ctrlSchmitt"]').val(_cobj.ctrlSchmitt || 0);
                $c.find('[data-field="addrPull"]').val(_cobj.addrPull || 0);
                $c.find('[data-field="dataPull"]').val(_cobj.dataPull || 0);
                $c.find('[data-field="ctrlPull"]').val(_cobj.ctrlPull || 0);

                // Set existing override select values.
                var ovr = _cobj.pinOverrides || [];
                var $rows = $('#pinOverrides-' + _cid + ' tbody tr');
                $rows.each(function(i) {
                    if (i < ovr.length) {
                        $(this).find('.pin-name').val(ovr[i].pin || '');
                        if (ovr[i].drive !== undefined) $(this).find('.pin-drive').val(ovr[i].drive);
                        if (ovr[i].slew !== undefined) $(this).find('.pin-slew').val(ovr[i].slew);
                        if (ovr[i].schmitt !== undefined) $(this).find('.pin-schmitt').val(ovr[i].schmitt);
                        if (ovr[i].pull !== undefined) $(this).find('.pin-pull').val(ovr[i].pull);
                    }
                });

                // Add pin override button.
                $('#addPinOverride-' + _cid).on('click', function() {
                    var $tbody = $('#pinOverrides-' + _cid + ' tbody');
                    $tbody.append(renderPinOverrideRow(_pinNames, {}));
                });

                // Remove pin override (delegated).
                $('#pinOverrides-' + _cid).on('click', '.btn-remove-pin', function() {
                    $(this).closest('tr').remove();
                });
            }, 0);
        }
    }

    // Collect core settings from the form back into an object.
    function collectCore(containerId, isPartition) {
        var $el = $('#' + containerId);
        var defs = $el.data('coreDefaults') || coreDefaultsFor(null);
        var obj = {
            voltage:   parseFloat($el.find('[data-field="voltage"]').val()) || defs.voltage,
            cpufreq:   mhzToFreq($el.find('[data-field="cpufreq"]').val()) || defs.cpufreq,
            psramfreq: mhzToFreq($el.find('[data-field="psramfreq"]').val()) || 133000000
        };
        if (isPartition) {
            obj.z80refresh = parseInt($el.find('[data-field="z80refresh"]').val(), 10) || 0;
            obj.addrDrive  = parseInt($el.find('[data-field="addrDrive"]').val(), 10) || 0;
            obj.dataDrive  = parseInt($el.find('[data-field="dataDrive"]').val(), 10) || 0;
            obj.ctrlDrive  = parseInt($el.find('[data-field="ctrlDrive"]').val(), 10) || 0;
            obj.addrSlew    = parseInt($el.find('[data-field="addrSlew"]').val(), 10) || 0;
            obj.dataSlew    = parseInt($el.find('[data-field="dataSlew"]').val(), 10) || 0;
            obj.ctrlSlew    = parseInt($el.find('[data-field="ctrlSlew"]').val(), 10) || 0;
            obj.addrSchmitt = parseInt($el.find('[data-field="addrSchmitt"]').val(), 10) || 0;
            obj.dataSchmitt = parseInt($el.find('[data-field="dataSchmitt"]').val(), 10) || 0;
            obj.ctrlSchmitt = parseInt($el.find('[data-field="ctrlSchmitt"]').val(), 10) || 0;
            obj.addrPull    = parseInt($el.find('[data-field="addrPull"]').val(), 10) || 0;
            obj.dataPull    = parseInt($el.find('[data-field="dataPull"]').val(), 10) || 0;
            obj.ctrlPull    = parseInt($el.find('[data-field="ctrlPull"]').val(), 10) || 0;

            // Collect pin overrides.
            var overrides = [];
            $el.find('[id^="pinOverrides-"] tbody tr').each(function() {
                var pin = $(this).find('.pin-name').val();
                if (!pin) return;
                var o = { pin: pin };
                var d = $(this).find('.pin-drive').val();
                var s = $(this).find('.pin-slew').val();
                var sc = $(this).find('.pin-schmitt').val();
                var p = $(this).find('.pin-pull').val();
                if (d !== '') o.drive = parseInt(d, 10);
                if (s !== '') o.slew = parseInt(s, 10);
                if (sc !== '') o.schmitt = parseInt(sc, 10);
                if (p !== '') o.pull = parseInt(p, 10);
                overrides.push(o);
            });
            if (overrides.length > 0) obj.pinOverrides = overrides;
        }
        return obj;
    }

    // -----------------------------------------------------------------------
    //  Memory Region Renderer
    // -----------------------------------------------------------------------

    function renderMemorySection(containerId, memoryArr) {
        var id = uid('mem');
        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-th"></i> Memory Regions <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body">';

        html += '<div class="table-responsive">';
        html += '<table class="table table-condensed table-bordered cfg-table" data-section="memory">';
        html += '<thead><tr>';
        html += '<th class="cfg-enable-col" title="Enable this memory region">En</th>';
        html += '<th title="Start address (16-bit, 512-byte aligned)">Address</th>';
        html += '<th title="Region size (512-byte increments)">Size</th>';
        html += '<th title="Memory type">Type</th>';
        html += '<th title="Function name (only when type is FUNC)">Function</th>';
        html += '<th title="T-cycle wait states per access">T-Wait</th>';
        html += '<th title="T-cycle synchronisation delay per access">T-Sync</th>';
        html += '<th title="Virtual PSRAM 64K bank number (0-63)">Bank</th>';
        html += '<th title="Task applied to this memory region">Task</th>';
        html += '<th title="ROM/data file to load into this region">File</th>';
        html += '<th title="Byte offset within file (for multi-image archives)">File Ofs</th>';
        html += '<th title="Force file load even if region disabled">Load</th>';
        html += '<th></th>';
        html += '</tr></thead>';
        html += '<tbody>';

        if (memoryArr) {
            for (var i = 0; i < memoryArr.length; i++) {
                html += renderMemoryRow(memoryArr[i], i);
            }
        }

        html += '</tbody></table></div>';
        html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-memory"><i class="fa fa-plus"></i> Add Region</button>';
        html += '</div></div></div></div>';

        var $memc = $('#' + containerId);
        $memc.html(html);

        // Re-rendering replaces the container's inner HTML but NOT the container element itself, so any
        // delegated handlers bound here on a previous render would otherwise accumulate — causing a single
        // "Add" click to add several rows and a confirm modal to open multiple times (the extra stacked
        // modals then block the page). Clear this section's event namespace before rebinding so every
        // render is idempotent.
        $memc.off('.cfgmem');

        // Bind add/remove handlers
        $memc.on('click.cfgmem', '[data-action="add-memory"]', function() {
            var $tbody = $(this).closest('.panel-body').find('table tbody');
            var idx = $tbody.find('tr').length;
            $tbody.append(renderMemoryRow({
                enable: 0, addr: 0, size: 0, type: "PHYSICAL", func: "",
                tcycwait: 0, tcycsync: 0, bank: 0, task: '', file: '', fileofs: 0, load: 0
            }, idx));
        });

        $memc.on('click.cfgmem', '[data-action="remove-row"]', function() {
            var row = $(this).closest('tr');
            modalConfirm('Remove this memory region?', function() { row.remove(); });
        });

        // Bind address/size validation: 16-bit, 512-byte aligned, addr+size <= 64K.
        bindMemAddrValidation($memc);

        // Enable/disable Function field based on type selection; update type tooltip.
        $memc.on('change.cfgmem', '[data-field="type"]', function() {
            var val = $(this).val();
            var $func = $(this).closest('tr').find('[data-field="func"]');
            if (val === 'FUNC') {
                $func.prop('disabled', false).css('opacity', '');
            } else {
                $func.prop('disabled', true).css('opacity', '0.4').val('');
            }
            $(this).attr('title', memTypeTooltips[val] || '');
        });

        // Update task tooltip on change.
        $memc.on('change.cfgmem', '[data-field="task"]', function() {
            $(this).attr('title', memoryTaskTooltips[$(this).val()] || '');
        });

        // File browse button.
        $memc.on('click.cfgmem', '[data-action="browse-file"]', function() {
            var $input = $(this).closest('td').find('[data-field="file"]');
            openFileBrowser($input);
        });
    }

    // Memory type tooltips keyed by type value.
    var memTypeTooltips = {
        PHYSICAL:     'Physical RAM/ROM on the host motherboard, accessed via Z80 bus',
        PHYSICALVRAM: 'Physical VRAM on the host, accessed via Z80 bus (wait states may apply)',
        PHYSICALHW:   'Physical hardware on the host, accessed via Z80 bus',
        RAM:          'Virtual R/W memory in PSRAM',
        VRAM:         'Virtual VRAM mirror in PSRAM (R/W, wait states may apply)',
        ROM:          'Read-only memory in PSRAM (writes blocked)',
        FUNC:         'Memory resolved via a named function providing virtual resources'
    };

    // Available task names for the Task dropdown.
    var memoryTasks = ['', 'COPYTOPHYSICAL', 'COPYTORAM'];
    var memoryTaskTooltips = {
        '':               'No task',
        'COPYTOPHYSICAL':  'Copy internal PSRAM to host physical memory',
        'COPYTORAM':       'Copy host physical memory into internal PSRAM'
    };

    function renderMemoryRow(mem, idx) {
        var chk = mem.enable ? ' checked' : '';
        var isFunc = (mem.type === 'FUNC');
        var funcDis = isFunc ? '' : ' disabled';
        var funcStyle = isFunc ? '' : 'opacity:0.4;';
        var html = '<tr>';
        html += '<td class="cfg-enable-col"><input type="checkbox" data-field="enable"' + chk + ' title="Enable this memory region"></td>';
        html += '<td><input type="text" class="cfg-hex-input cfg-addr-input" data-field="addr" value="' + toHex(mem.addr, 4) + '" title="Start address (16-bit, 512-byte aligned)"></td>';
        html += '<td><input type="text" class="cfg-hex-input cfg-size-input" data-field="size" value="' + toHex(mem.size, 4) + '" title="Region size (512-byte increments, addr+size &le; 0x10000)"></td>';
        html += '<td><select data-field="type" title="' + (memTypeTooltips[mem.type] || '') + '">';
        $.each(["PHYSICAL", "PHYSICALVRAM", "PHYSICALHW", "RAM", "VRAM", "ROM", "FUNC"], function(i, t) {
            html += '<option value="' + t + '"' + (mem.type === t ? ' selected' : '') + '>' + t + '</option>';
        });
        html += '</select></td>';
        html += '<td><input type="text" class="cfg-func-input" data-field="func" value="' + (mem.func || '') + '"' + funcDis + ' style="' + funcStyle + '" title="Function name (only when type is FUNC)"></td>';
        html += '<td><input type="number" class="cfg-num-input" data-field="tcycwait" min="0" max="255" value="' + (mem.tcycwait || 0) + '" title="T-cycle wait states inserted per access"></td>';
        html += '<td><input type="number" class="cfg-num-input" data-field="tcycsync" min="0" max="255" value="' + (mem.tcycsync || 0) + '" title="T-cycle synchronisation delay per access"></td>';
        html += '<td><input type="number" class="cfg-num-input" data-field="bank" min="0" max="63" value="' + (mem.bank || 0) + '" title="Virtual PSRAM 64K bank number (0-63)"></td>';
        html += '<td><select data-field="task" style="width:70px;font-size:11px;" title="' + (memoryTaskTooltips[mem.task || ''] || '') + '">';
        for (var t = 0; t < memoryTasks.length; t++) {
            var tv = memoryTasks[t];
            html += '<option value="' + tv + '"' + ((mem.task || '') === tv ? ' selected' : '') + '>' + (tv || '(none)') + '</option>';
        }
        html += '</select></td>';
        html += '<td><div class="input-group" style="width:200px;"><input type="text" class="cfg-file-input" data-field="file" value="' + (mem.file || '') + '" title="ROM/data file to load into this region">';
        html += '<span class="input-group-btn"><button type="button" class="btn btn-default btn-xs" data-action="browse-file" title="Browse SD card for file" style="height:22px;padding:1px 6px;"><i class="fa fa-folder-open"></i></button></span></div></td>';
        html += '<td><input type="number" class="cfg-num-input" data-field="fileofs" min="0" value="' + (mem.fileofs || 0) + '" title="Byte offset within file to start reading (for multi-image archives)"></td>';
        var loadChk = mem.load ? ' checked' : '';
        html += '<td class="cfg-enable-col"><input type="checkbox" data-field="load"' + loadChk + ' title="Force file load even if this memory region is disabled"></td>';
        html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row" title="Remove this memory region"><i class="fa fa-times"></i></button></td>';
        html += '</tr>';
        return html;
    }

    function collectMemory(containerId) {
        var arr = [];
        $('#' + containerId + ' table[data-section="memory"] tbody tr').each(function() {
            var $tr = $(this);
            arr.push({
                enable:    $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0,
                addr:      parseAddr($tr.find('[data-field="addr"]').val()),
                size:      parseAddr($tr.find('[data-field="size"]').val()),
                type:      $tr.find('[data-field="type"]').val(),
                func:      $tr.find('[data-field="func"]').val(),
                tcycwait:  parseInt($tr.find('[data-field="tcycwait"]').val(), 10) || 0,
                tcycsync:  parseInt($tr.find('[data-field="tcycsync"]').val(), 10) || 0,
                bank:      parseInt($tr.find('[data-field="bank"]').val(), 10) || 0,
                task:      $tr.find('[data-field="task"]').val(),
                file:      $tr.find('[data-field="file"]').val(),
                fileofs:   parseInt($tr.find('[data-field="fileofs"]').val(), 10) || 0,
                load:      $tr.find('[data-field="load"]').is(':checked') ? 1 : 0
            });
        });
        return arr;
    }

    // -----------------------------------------------------------------------
    //  I/O Region Renderer
    // -----------------------------------------------------------------------

    // -----------------------------------------------------------------------
    //  6502 CPU section
    // -----------------------------------------------------------------------
    // The two firmwares read different config shapes, and the difference is real rather than
    // cosmetic:
    //
    //   Z80    rp2350.z80[<partition>].{ core, memory, io, drivers, device, interlink }
    //   6502   rp2350.6502[<partition>].{ cputype, dbeoverride, phi2wired, core, memory, drivers, device, interlink }
    //
    // BOTH are arrays indexed by the active flash partition - each partition is a complete,
    // independent machine. Index 0 is the bootloader slot and is unused, so the personas are 1 and 2.
    //
    // What differs is the CONTENT. A 6502 partition has no "io" - a 6502 has no I/O address space,
    // its peripherals are memory mapped - and it carries "cputype" and "dbeoverride", which have no
    // Z80 equivalent. "device" and "interlink" apply to both: they are how an Open/experimenter
    // persona pulls individual chips into a board of its own design.
    // See M6502CPU_configFromJSON and Z80CPU_configFromJSON.
    function renderCpu6502Section(containerId, m6502Obj) {
        var id = uid('m6502');
        var cputype = (m6502Obj.cputype || '6502');
        // dbeoverride defaults the way the firmware defaults it: on for a 6502 (no DBE pin at all),
        // off for a 6512 (the host owns the bus through DBE) and for a 6510 (on the PICO6510 board the
        // same ESP32 pin is AEC_OVR: forcing it on would drive the address bus while the C64's VIC-II owns it).
        var dbeDefault = (cputype === '6512' || cputype === '6510') ? false : true;
        var dbe = (typeof m6502Obj.dbeoverride === 'boolean') ? m6502Obj.dbeoverride : dbeDefault;
        // phi2wired: a 6512-type host with socket pin 37 (its PHI2 in) linked to pin 39 (open on a
        // 6512), so the board's PHI2 return carries the host clock directly and the firmware must not
        // repeat it onto that line. Off unless the link is fitted; meaningless for a 6502 host.
        var phi2wired = (m6502Obj.phi2wired === true);

        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-microchip"></i> 6502 CPU Settings <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body cfg-core-form">';
        html += '<form class="form-horizontal">';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">CPU Type</label>';
        html += '<div class="col-sm-3"><select class="form-control" data-field="cputype">';
        html += '<option value="6502"' + (cputype === '6502' ? ' selected' : '') + '>6502</option>';
        html += '<option value="6512"' + (cputype === '6512' ? ' selected' : '') + '>6512</option>';
        html += '<option value="65C02"' + (cputype === '65C02' ? ' selected' : '') + '>65C02</option>';
        html += '<option value="65C12"' + (cputype === '65C12' ? ' selected' : '') + '>65C12</option>';
        html += '<option value="6510"' + (cputype === '6510' ? ' selected' : '') + '>6510</option>';
        html += '</select></div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">The 6502 generates PHI1/PHI2 from the host\'s PHI0 (pin 37); the 6512 takes both phases from the host. The 65C02/65C12 pair the same clocking with the CMOS instruction set ((zp), STZ, BRA, PHX/PHY... - what MOS 3.x and much later software needs; the BBC Master\'s CPU is a 65C12). Master mode auto-promotes to CMOS if left at 6502. The 6510 (Commodore 64, PICO6510 board) is the NMOS 6502 core with PHI2 generated from PHI0 and the on-chip I/O port at $0000/$0001 driving P0-P5; leave DBE Override off for it (AEC rules the bus).</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">DBE Override</label>';
        html += '<div class="col-sm-3"><input type="checkbox" data-field="dbeoverride"' + (dbe ? ' checked' : '') + '></div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">Ignore DBE and keep the bus. A 6502 host has no DBE pin, so this is normally on; a 6512 host drives it, so this is normally off - except where DBE is wired to PHI2, which would tri-state the address bus every PHI1.</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">PHI2 Wired (pin 37-39)</label>';
        html += '<div class="col-sm-3"><input type="checkbox" data-field="phi2wired"' + (phi2wired ? ' checked' : '') + '></div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">6512/65C12 hosts only. Tick when socket pin 37 (the host\'s PHI2 in) is linked to pin 39, which is unconnected on a 6512-type part: the board then sees the host clock directly instead of a repeated copy ~20ns late, giving the Model B\'s bus timing. Save this BEFORE fitting the link - with it unticked the firmware drives pin 39 itself and would fight the host clock. Never fit the link in a 6502 machine, where pin 39 is the CPU\'s PHI2 output.</span>';
        html += '</div>';

        // 6512 / 65C12 host timing (PICO6502_6512_HOST_DESIGN.md). Every key has a working default
        // (the Master 128 figures); the group is only shown, and only emitted, for a 6512-type CPU.
        var is6512 = (cputype === '6512' || cputype === '65C12');
        var t = m6502Obj;
        function numOr(v, d) { return (typeof v === 'number') ? v : d; }
        var clkfly   = (typeof t.clkfly === 'boolean') ? t.clkfly : true;
        var dbedrive = (t.dbedrive === true);
        html += '<div class="cfg-6512-timing" style="' + (is6512 ? '' : 'display:none;') + '">';
        html += '<div class="form-group"><label class="col-sm-3 control-label">6512 host timing</label>';
        html += '<span class="help-block col-sm-9" style="font-size:11px;">Advanced. The PHI2 copy the board drives on the pin-39 node is a FLYWHEEL (predicts the host\'s edges, immune to the clock chatter the RP2350\'s own flash/PSRAM traffic induces on pin 37); the RDY-gated clock lets the bus state machines see only the cycles the host accepts. Defaults are the measured BBC Master 128 values - change them only with a logic analyser or the clkcap/bustrace shell commands in hand.</span></div>';
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Flywheel copy</label>';
        html += '<div class="col-sm-1"><input type="checkbox" data-field="clkfly"' + (clkfly ? ' checked' : '') + '></div>';
        html += '<label class="col-sm-2 control-label">Low width (ns)</label><div class="col-sm-2"><input type="number" class="form-control input-sm" data-field="flylow" min="100" max="400" value="' + numOr(t.flylow, 254) + '"></div>';
        html += '<label class="col-sm-2 control-label">Resync window (ns)</label><div class="col-sm-2"><input type="number" class="form-control input-sm" data-field="flywin" min="12" max="200" value="' + numOr(t.flywin, 60) + '"></div>';
        html += '</div>';
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Copy fall lag (ns)</label>';
        html += '<div class="col-sm-2"><input type="number" class="form-control input-sm" data-field="flyfall" min="0" max="90" value="' + numOr(t.flyfall, 35) + '"></div>';
        html += '<label class="col-sm-3 control-label">Gated clock fall (ns)</label>';
        html += '<div class="col-sm-2"><input type="number" class="form-control input-sm" data-field="gclkfall" min="0" max="90" value="' + numOr(t.gclkfall, 9) + '"></div>';
        html += '</div>';
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Drive DBE high</label>';
        html += '<div class="col-sm-1"><input type="checkbox" data-field="dbedrive"' + (dbedrive ? ' checked' : '') + '></div>';
        html += '<span class="help-block col-sm-8" style="font-size:11px;">The RP2350 holds the DBE node high so the address buffers stay on during PHI1 (not needed on the Master, which only reads the CPU address in PHI2). Flywheel off = the edge follower: "Copy rise" is its rise after the host fall (0 = level repeater) and "Edge lockout" its glitch filter.</span>';
        html += '</div>';
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Copy rise (ns)</label>';
        html += '<div class="col-sm-2"><input type="number" class="form-control input-sm" data-field="phi2rise" min="0" max="240" value="' + numOr(t.phi2rise, 30) + '"></div>';
        html += '<label class="col-sm-3 control-label">Edge lockout (ns)</label>';
        html += '<div class="col-sm-2"><input type="number" class="form-control input-sm" data-field="clklock" min="0" max="230" value="' + numOr(t.clklock, 190) + '"></div>';
        html += '</div>';
        html += '</div>';

        html += '</form></div></div></div></div>';
        $('#' + containerId).html(html);
        // Show the timing group only for a 6512-type CPU.
        $('#' + containerId).find('[data-field="cputype"]').on('change', function () {
            var v = $(this).val();
            $('#' + containerId).find('.cfg-6512-timing').toggle(v === '6512' || v === '65C12');
        });
    }

    function collectCpu6502(containerId) {
        var $c = $('#' + containerId);
        var cputype = $c.find('[data-field="cputype"]').val() || '6502';
        var out = {
            cputype:     cputype,
            dbeoverride: $c.find('[data-field="dbeoverride"]').is(':checked'),
            phi2wired:   $c.find('[data-field="phi2wired"]').is(':checked')
        };
        if (cputype === '6512' || cputype === '65C12') {
            // The 6512 timing keys, emitted only for a 6512-type CPU (a 6502 host never reads them).
            out.clkfly   = $c.find('[data-field="clkfly"]').is(':checked');
            out.dbedrive = $c.find('[data-field="dbedrive"]').is(':checked');
            ['flylow', 'flywin', 'flyfall', 'gclkfall', 'phi2rise', 'clklock'].forEach(function (k) {
                var v = parseInt($c.find('[data-field="' + k + '"]').val(), 10);
                if (!isNaN(v)) out[k] = v;
            });
        }
        return out;
        // NB: bus-engine tuning lives with the machine DRIVER (see renderDriverTuning) - a BBC
        // Master's 65C12 needs different values to a Model B, so the knowledge is per-driver.
    }

    // -----------------------------------------------------------------------
    //  6809 partition (pico6809: MC6809 / HD6309)
    // -----------------------------------------------------------------------
    // rp2350.6809[<partition>].{ cputype, busmode, shadow, core, memory, drivers, device, interlink } -
    // see M6809CPU_configFromParsedRoot and M6809CPU_parseJSONStore. Like the 6502 there is no "io"
    // (the peripherals are memory mapped). The partition core carries only voltage/cpufreq/psramfreq:
    // the 6809 firmware reads no GPIO drive/slew/pin-override keys, so none is offered.
    //
    // The 6809 editor is written to be LOSSLESS: every element rendered (the partition, a memory
    // region, a driver, a ROM, an interface, a disc or tape entry) carries the object it was rendered
    // from, and collecting starts from that object and writes back only the fields whose value in the
    // form differs from what was displayed. A field the form does not show, a key it does not know and
    // a key that was absent (and left at its displayed default) all come back exactly as loaded.

    // Per-partition base object (what renderPartition6809 was given), keyed by "p1" / "p2".
    var part6809Base = {};

    function clone6809(o) { return (o === undefined) ? undefined : JSON.parse(JSON.stringify(o)); }
    function enc6809(o) { return encodeURIComponent(JSON.stringify(o || {})); }
    function dec6809($el) {
        var s = $el.attr('data-orig');
        try { return s ? JSON.parse(decodeURIComponent(s)) : {}; } catch (e) { return {}; }
    }
    function attr6809(s) {
        return String(s === undefined || s === null ? '' : s).replace(/&/g, '&amp;').replace(/"/g, '&quot;')
                                                             .replace(/</g, '&lt;').replace(/>/g, '&gt;');
    }
    // Write obj[key] = val only when the form value differs from the value that was displayed.
    function keep6809(obj, key, val, shown) {
        if (val !== shown) obj[key] = val;
    }
    // An enable/flag written back in the type it was loaded as (true/false or 1/0).
    function flag6809(orig, on) {
        return (typeof orig === 'boolean') ? !!on : (on ? 1 : 0);
    }
    // The firmware's three "enable" rules. Memory regions, drivers and ROMs: absent = on, a number other
    // than 1 = off, false = off (a memory region tests only numbers). Interfaces and their entries:
    // ON only when 1 or true.
    function on6809Default(e)   { return !((typeof e === 'number' && e !== 1) || e === false); }
    function onMem6809(e)       { return !(typeof e === 'number' && e !== 1); }
    function onIface6809(e)     { return (e === 1 || e === true); }

    // Machine drivers per firmware build. Base6809 carries only Open6809; Dragon6809 adds the Dragon
    // persona ("Dragon32" / "Dragon64", or "Dragon" + "model"). The description names the family:
    // "MC6809/HD6309 CPU Emulator (Dragon drivers, dbgsh)".
    var drivers6809BySeries = {
        'Dragon': ['Open6809', 'Dragon32', 'Dragon64'],
        'Open':   ['Open6809']
    };
    var drivers6809 = ['Open6809', 'Dragon32', 'Dragon64'];

    function detect6809Series() {
        var el = document.getElementById('fw-persona');
        var persona = el ? (el.getAttribute('data-persona') || '') : '';
        for (var series in drivers6809BySeries) {
            if (persona.indexOf(series + ' drivers') !== -1) return series;
        }
        return null;
    }

    var driver6809Catalogue = {
        'Open6809': { title: 'Open / experimenter (6809)',
                      blurb: 'A vanilla MC6809 / HD6309 with no machine-specific hardware, for bring-up, your own board or a host without a driver. Every cycle passes through to the host unless the memory map below says otherwise; System ROMs load into their bank:address (no load address = the image ends at $FFFF, where the vectors live). Runs on any 6809 firmware.' },
        'Dragon32': { title: 'Dragon Data Dragon 32',
                      blurb: 'The Dragon 32 persona. PHYSICAL: every cycle on the Dragon\'s bus - its own SAM, RAM, ROM and I/O do the work and the pico only overlays the virtual interfaces below. VIRTUAL: RAM and ROM are served from the pico (System ROM 1 = the BASIC ROM) - only $FF00-$FFDF and the video RAM writes reach the Dragon, the SAM is tracked. Virtual interfaces: a DragonDOS cartridge (no real cartridge may be fitted) and a cassette deck. Needs the Dragon6809 firmware.' },
        'Dragon64': { title: 'Dragon Data Dragon 64',
                      blurb: 'The Dragon 64 persona: the Dragon 32 driver plus the 64K machine. In VIRTUAL mode System ROM 1 is the 32K-mode BASIC and ROM 2 the 64K-mode BASIC (PIA1 PB2 selects, as on the board), the SAM\'s map type 1 gives 64K of RAM, and in either mode a virtual DragonDOS ROM steps aside while the machine is in 64K mode. The 6551 ACIA at $FF04 stays the Dragon\'s own. Needs the Dragon6809 firmware.' },
        'Dragon':   { title: 'Dragon (model by key)',
                      blurb: 'The Dragon persona with the model chosen by its "model" key (32 or 64). Needs the Dragon6809 firmware.' }
    };

    var iface6809Catalogue = {
        'DRAGONCART': { title: 'Cartridge (virtual ROM slot)',
                       blurb: 'A cartridge ROM from the SD card at $C000 (8K, mirrored to $FEFF) - a DragonDOS ROM with the floppy controller below, or any ROM-only cartridge. Changed or taken out live from the Cartridge menu (the Dragon cold-starts); with the slot empty the Dragon\'s own cartridge port answers $C000-$FEFF.' },
        'DRAGONFDC': { title: 'Floppy controller (WD2797, 4 drives)',
                       blurb: 'The DragonDOS floppy controller: the WD2797 + drive latch at $FF40-$FF5F and four drives of .vdk or .dsk (JVC) images on the SD card, changed live from the Floppy menu. While it is on, $FF40-$FF5F is the pico\'s - a real disc cartridge\'s controller there is not seen.' },
        'DRAGONDOS': { title: 'DragonDOS (cartridge ROM + floppy controller)',
                       blurb: 'The pico\'s own DragonDOS cartridge in one: the DOS ROM at $C000, the WD2797 + drive latch at $FF40, four drives of .vdk or .dsk (JVC) images on the SD card. The same as a Cartridge plus a Floppy controller interface (new configurations use those two).' },
        'CMT-CAS':   { title: 'Cassette deck (.cas)',
                       blurb: 'A virtual cassette: the tape queue plays in order into PIA1 (CLOAD / CLOADM), CSAVE is recorded into the record file.' }
    };
    var iface6809ByDriver = { 'Dragon32': ['DRAGONCART', 'DRAGONFDC', 'CMT-CAS'], 'Dragon64': ['DRAGONCART', 'DRAGONFDC', 'CMT-CAS'],
                              'Dragon': ['DRAGONCART', 'DRAGONFDC', 'CMT-CAS'] };

    function isDragon6809(name) { return /^dragon/i.test(name || ''); }

    // CPU type, bus mode and read shadow.
    var cpuTypes6809 = [
        ['6809e', 'MC6809E (E/Q from the host)'],
        ['6309e', 'HD63C09E (E/Q from the host)'],
        ['6809',  'MC6809 (crystal, internal clock)'],
        ['6309',  'HD63C09 (crystal, internal clock)']
    ];

    function select6809(field, opts, cur, extraAttr) {
        var html = '<select class="form-control input-sm" data-field="' + field + '"' + (extraAttr || '') + '>';
        var found = false;
        for (var i = 0; i < opts.length; i++) {
            var sel = (opts[i][0] === cur);
            if (sel) found = true;
            html += '<option value="' + attr6809(opts[i][0]) + '"' + (sel ? ' selected' : '') + '>' + opts[i][1] + '</option>';
        }
        // A value this form does not list (a vendor alias such as "mc6809e") stays selectable as loaded.
        if (!found && cur !== undefined && cur !== null && cur !== '')
            html += '<option value="' + attr6809(cur) + '" selected>' + attr6809(cur) + ' (as in config)</option>';
        return html + '</select>';
    }
    // The option of a list a loaded value displays as (case-insensitive), or the value itself.
    function pick6809(opts, v, dflt) {
        if (v === undefined || v === null || v === '') return dflt;
        var s = String(v).toLowerCase();
        for (var i = 0; i < opts.length; i++) if (String(opts[i][0]).toLowerCase() === s) return opts[i][0];
        return String(v);
    }

    function shown6809Cpu(part) {
        return {
            cputype: pick6809(cpuTypes6809, part.cputype, '6809e'),
            busmode: pick6809([['physical'], ['virtual']], part.busmode, 'physical'),
            shadow:  pick6809([['off'], ['on'], ['verify']], part.shadow, 'off')
        };
    }

    function renderCpu6809Section(containerId, part) {
        var id = uid('m6809');
        var s = shown6809Cpu(part);
        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-microchip"></i> 6809 CPU Settings <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body cfg-core-form">';
        html += '<form class="form-horizontal">';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">CPU Type</label>';
        html += '<div class="col-sm-4">' + select6809('cputype', cpuTypes6809, s.cputype) + '</div>';
        html += '<span class="help-block col-sm-5" style="font-size:11px;">The part the pico replaces. The E types (MC6809E, HD63C09E - the Dragon and CoCo) take the E and Q clocks from the host; the plain types run from a crystal on EXTAL/XTAL and drive E and Q themselves. The 6309 adds the Hitachi native-mode registers and instructions. Default MC6809E.</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Bus Mode</label>';
        html += '<div class="col-sm-3">' + select6809('busmode', [['physical', 'Physical'], ['virtual', 'Virtual']], s.busmode) + '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">Physical: every cycle, dummy cycles included, reaches the socket - the host\'s own RAM, ROM and I/O do the work. Virtual: only the PHYSICAL regions of the memory map reach the socket, RAM and ROM are served from the pico. An enabled driver of type VIRTUAL selects virtual mode as well.</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Read Shadow</label>';
        html += '<div class="col-sm-3">' + select6809('shadow', [['off', 'Off'], ['verify', 'Verify'], ['on', 'On']], s.shadow) + '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">Physical mode on a Dragon / CoCo: the pico keeps a copy of the host\'s RAM and serves reads from it (~99% of real speed instead of ~68%). <b>Verify</b> = still read the bus, serve from the copy and count every byte the copy got wrong - the bring-up setting; the debug shell shows the count. <b>On</b> = full speed, once that count stays at 0. <b>Off</b> for hosts without a SAM (the SBC, your own board): the copy\'s coherency rules are the SAM\'s.</span>';
        html += '</div>';

        html += '</form></div></div></div></div>';
        $('#' + containerId).html(html);
    }

    function collectCpu6809(containerId, obj, part) {
        var $c = $('#' + containerId);
        var s = shown6809Cpu(part);
        keep6809(obj, 'cputype', $c.find('[data-field="cputype"]').val(), s.cputype);
        keep6809(obj, 'busmode', $c.find('[data-field="busmode"]').val(), s.busmode);
        keep6809(obj, 'shadow',  $c.find('[data-field="shadow"]').val(), s.shadow);
    }

    // Core: the three keys the 6809 store reads. Absent keys (the global core applies) stay absent
    // unless edited, so rendering the displayed default does not turn into a partition override.
    function collectCore6809(containerId, base) {
        var core  = (base && typeof base === 'object') ? clone6809(base) : {};
        var form  = collectCore(containerId, false);
        var defs  = $('#' + containerId).data('coreDefaults') || coreDefaultsFor(null);
        var shown = {
            voltage:   parseFloat(core.voltage || defs.voltage) || defs.voltage,
            cpufreq:   mhzToFreq(freqToMHz(core.cpufreq || defs.cpufreq)) || defs.cpufreq,
            psramfreq: mhzToFreq(freqToMHz(core.psramfreq || 133000000)) || 133000000
        };
        keep6809(core, 'voltage',   form.voltage,   shown.voltage);
        keep6809(core, 'cpufreq',   form.cpufreq,   shown.cpufreq);
        keep6809(core, 'psramfreq', form.psramfreq, shown.psramfreq);
        return core;
    }

    // Memory map: {enable, addr, size, type, func, bank, task, file} - whole 512-byte blocks.
    var memTypes6809 = [['PHYSICAL', 'PHYSICAL'], ['PHYSICALVRAM', 'PHYSICALVRAM'], ['PHYSICALHW', 'PHYSICALHW'],
                        ['RAM', 'RAM'], ['VRAM', 'VRAM'], ['ROM', 'ROM'], ['FUNC', 'FUNC']];
    var memTypeTooltips6809 = {
        PHYSICAL:     'The host\'s own RAM/ROM: every access is a bus cycle',
        PHYSICALVRAM: 'The host\'s video RAM: every access is a bus cycle',
        PHYSICALHW:   'The host\'s I/O: every access is a bus cycle',
        RAM:          'Virtual RAM in the pico\'s PSRAM (no bus cycle)',
        VRAM:         'Write-through RAM: read from PSRAM, every write also sent to the host (video RAM the host must see)',
        ROM:          'Virtual ROM in PSRAM (writes ignored); "File" loads its image',
        FUNC:         'Served by a named firmware function (none is defined in the 6809 build yet)'
    };
    var memTasks6809 = [['', '(none)'], ['COPYTOPHYSICAL', 'COPYTOPHYSICAL'], ['COPYTORAM', 'COPYTORAM']];

    function shownMem6809(m) {
        return {
            enable: onMem6809(m.enable),
            addr:   (typeof m.addr === 'number') ? m.addr : parseAddr(toHex(m.addr, 4)),
            size:   (typeof m.size === 'number') ? m.size : parseAddr(toHex(m.size, 4)),
            type:   pick6809(memTypes6809, m.type, 'PHYSICAL'),
            func:   (m.func === undefined || m.func === null) ? '' : String(m.func),
            bank:   (typeof m.bank === 'number') ? m.bank : 0,
            task:   pick6809(memTasks6809, m.task, ''),
            file:   (m.file === undefined || m.file === null) ? '' : String(m.file)
        };
    }

    function renderMemRow6809(m) {
        var s = shownMem6809(m);
        var html = '<tr data-orig="' + enc6809(m) + '">';
        html += '<td class="cfg-enable-col"><input type="checkbox" data-field="enable"' + (s.enable ? ' checked' : '') + ' title="Enable this memory region"></td>';
        html += '<td><input type="text" class="cfg-hex-input cfg-addr-input" data-field="addr" value="' + toHex(s.addr, 4) + '" title="Start address (512-byte aligned)"></td>';
        html += '<td><input type="text" class="cfg-hex-input cfg-size-input" data-field="size" value="' + toHex(s.size, 4) + '" title="Region size (512-byte multiple, addr+size &le; 0x10000)"></td>';
        html += '<td>' + select6809('type', memTypes6809, s.type, ' title="' + attr6809(memTypeTooltips6809[s.type] || '') + '"') + '</td>';
        html += '<td><input type="text" class="cfg-func-input" data-field="func" value="' + attr6809(s.func) + '"' + (s.type === 'FUNC' ? '' : ' disabled style="opacity:0.4;"') + ' title="Function name (type FUNC only)"></td>';
        html += '<td><input type="number" class="cfg-num-input" data-field="bank" min="0" max="63" value="' + s.bank + '" title="PSRAM 64K bank (0-63) a virtual region lives in"></td>';
        html += '<td>' + select6809('task', memTasks6809, s.task, ' style="width:80px;font-size:11px;"') + '</td>';
        html += '<td><div class="input-group" style="width:220px;"><input type="text" class="cfg-file-input" data-field="file" value="' + attr6809(s.file) + '" title="Image loaded into the region (captured into the flash ROM store when the config is applied)">';
        html += '<span class="input-group-btn"><button type="button" class="btn btn-default btn-xs" data-action="browse-file" title="Browse SD card for file" style="height:22px;padding:1px 6px;"><i class="fa fa-folder-open"></i></button></span></div></td>';
        html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row" title="Remove this memory region"><i class="fa fa-times"></i></button></td>';
        html += '</tr>';
        return html;
    }

    function renderMemory6809(containerId, memoryArr) {
        var id = uid('mem');
        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-th"></i> Memory Regions <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body">';
        html += '<p class="text-muted" style="font-size:12px;">The 6809\'s map in 512-byte blocks. Anything not listed stays PHYSICAL (on the host\'s bus); a machine driver lays its own map over this one. An empty map is the vanilla CPU.</p>';
        html += '<div class="table-responsive">';
        html += '<table class="table table-condensed table-bordered cfg-table" data-section="memory">';
        html += '<thead><tr>';
        html += '<th class="cfg-enable-col" title="Enable this memory region">En</th>';
        html += '<th title="Start address (512-byte aligned)">Address</th>';
        html += '<th title="Region size (512-byte multiple)">Size</th>';
        html += '<th title="Memory type">Type</th>';
        html += '<th title="Function name (type FUNC only)">Function</th>';
        html += '<th title="PSRAM 64K bank (0-63)">Bank</th>';
        html += '<th title="Task run after the region is set up">Task</th>';
        html += '<th title="Image file loaded into the region">File</th>';
        html += '<th></th>';
        html += '</tr></thead><tbody>';
        for (var i = 0; i < (memoryArr || []).length; i++) {
            if (memoryArr[i] && typeof memoryArr[i] === 'object') html += renderMemRow6809(memoryArr[i]);
        }
        html += '</tbody></table></div>';
        html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-memory"><i class="fa fa-plus"></i> Add Region</button>';
        html += '</div></div></div></div>';

        var $c = $('#' + containerId);
        $c.html(html);
        $c.off('.cfgmem');
        $c.on('click.cfgmem', '[data-action="add-memory"]', function() {
            $(this).closest('.panel-body').find('table tbody').append(renderMemRow6809({
                enable: 1, addr: 0, size: 0x200, type: 'RAM', func: '', bank: 0, task: '', file: ''
            }));
        });
        $c.on('click.cfgmem', '[data-action="remove-row"]', function() {
            var row = $(this).closest('tr');
            modalConfirm('Remove this memory region?', function() { row.remove(); });
        });
        bindMemAddrValidation($c);
        $c.on('change.cfgmem', '[data-field="type"]', function() {
            var val = $(this).val();
            var $func = $(this).closest('tr').find('[data-field="func"]');
            if (val === 'FUNC') $func.prop('disabled', false).css('opacity', '');
            else $func.prop('disabled', true).css('opacity', '0.4');
            $(this).attr('title', memTypeTooltips6809[val] || '');
        });
        $c.on('click.cfgmem', '[data-action="browse-file"]', function() {
            openFileBrowser($(this).closest('td').find('[data-field="file"]'));
        });
    }

    function collectMemory6809(containerId) {
        var arr = [];
        $('#' + containerId + ' table[data-section="memory"] tbody tr').each(function() {
            var $tr = $(this);
            var m = dec6809($tr);
            var s = shownMem6809(m);
            var o = clone6809(m);
            var en = $tr.find('[data-field="enable"]').is(':checked');
            if (en !== s.enable) o.enable = flag6809(m.enable, en);
            keep6809(o, 'addr', parseAddr($tr.find('[data-field="addr"]').val()), s.addr);
            keep6809(o, 'size', parseAddr($tr.find('[data-field="size"]').val()), s.size);
            keep6809(o, 'type', $tr.find('[data-field="type"]').val(), s.type);
            keep6809(o, 'func', $tr.find('[data-field="func"]').val(), s.func);
            keep6809(o, 'bank', parseInt($tr.find('[data-field="bank"]').val(), 10) || 0, s.bank);
            keep6809(o, 'task', $tr.find('[data-field="task"]').val(), s.task);
            keep6809(o, 'file', $tr.find('[data-field="file"]').val(), s.file);
            arr.push(o);
        });
        return arr;
    }

    // Drivers. A ROM entry: {enable, file, loadaddr: [{enable, position, addr, bank, size}]}.
    function shownRom6809(r) {
        var la = (r.loadaddr && r.loadaddr.length && r.loadaddr[0] && typeof r.loadaddr[0] === 'object') ? r.loadaddr[0] : null;
        return {
            enable: on6809Default(r.enable),
            file:   (r.file === undefined || r.file === null) ? '' : String(r.file),
            at:     (la && typeof la.addr === 'number') ? toHex(la.addr, 4) : '',
            bank:   (la && typeof la.bank === 'number') ? la.bank : 0,
            slices: (r.loadaddr && r.loadaddr.length) ? r.loadaddr.length : 0
        };
    }

    function renderRomRow6809(r, idx, drvName) {
        var s = shownRom6809(r);
        var dragon = isDragon6809(drvName);
        var html = '<tr data-orig="' + enc6809(r) + '">';
        if (dragon) {
            var role = (idx === 0) ? 'BASIC (32K mode)' : (idx === 1 ? '64K-mode BASIC (D64)' : 'unused');
            html += '<td style="font-size:11px;white-space:nowrap;">' + role + '</td>';
        }
        html += '<td><input type="checkbox" data-field="rom-enable"' + (s.enable ? ' checked' : '') + ' title="Load this ROM"></td>';
        html += '<td><div class="input-group" style="width:280px;"><input type="text" class="form-control input-sm" data-field="rom-file" value="' + attr6809(s.file) + '" title="ROM image on the SD card">';
        html += '<span class="input-group-btn"><button type="button" class="btn btn-default btn-sm" data-action="browse-rom6809" title="Browse SD card for file"><i class="fa fa-folder-open"></i></button></span></div></td>';
        if (!dragon) {
            html += '<td><input type="text" class="cfg-hex-input" data-field="rom-at" value="' + s.at + '" placeholder="end at $FFFF" style="width:90px;" title="Load address (hex). Empty = the image ends at $FFFF."></td>';
            html += '<td><input type="number" class="cfg-num-input" data-field="rom-bank" min="0" max="63" value="' + s.bank + '" title="PSRAM bank (0 = the CPU\'s own 64K; bank-0 ROM blocks are made read-only)">';
            if (s.slices > 1) html += ' <small class="text-muted" title="Only the first load-address slice is shown; the others are kept as loaded.">+' + (s.slices - 1) + ' slice(s)</small>';
            html += '</td>';
        }
        html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-rom6809" title="Remove this ROM"><i class="fa fa-times"></i></button></td>';
        html += '</tr>';
        return html;
    }

    function collectRom6809($tr) {
        var r = dec6809($tr);
        var s = shownRom6809(r);
        var o = clone6809(r);
        var en = $tr.find('[data-field="rom-enable"]').is(':checked');
        if (en !== s.enable) o.enable = flag6809(r.enable, en);
        keep6809(o, 'file', $tr.find('[data-field="rom-file"]').val(), s.file);
        var $at = $tr.find('[data-field="rom-at"]');
        if ($at.length) {
            var at   = $.trim($at.val());
            var bank = parseInt($tr.find('[data-field="rom-bank"]').val(), 10) || 0;
            var atN  = (at === '') ? '' : toHex(parseAddr(at), 4);
            if (atN !== s.at || bank !== s.bank) {
                if (atN === '') {
                    // No load address: the image ends at $FFFF. A single slice is dropped; split
                    // images keep their other slices.
                    if (o.loadaddr && o.loadaddr.length > 1) o.loadaddr.shift(); else delete o.loadaddr;
                } else {
                    if (!o.loadaddr || !o.loadaddr.length) o.loadaddr = [{ enable: 1, position: 0, addr: 0, bank: 0, size: 0 }];
                    o.loadaddr[0].addr = parseAddr(atN);
                    o.loadaddr[0].bank = bank;
                }
            }
        }
        return o;
    }

    // DragonDOS: rom[0] = the DOS ROM, param[0..3] = drives 1-4 {enable, file, readonly}, speed, trace.
    function shownDos6809(iface) {
        var p = iface.param || [];
        var drives = [];
        for (var d = 0; d < 4; d++) {
            var e = (p[d] && typeof p[d] === 'object') ? p[d] : null;
            drives.push({
                present:  !!e,
                enable:   e ? onIface6809(e.enable) : true,
                file:     (e && e.file) ? String(e.file) : '',
                readonly: e ? !!((typeof e.readonly === 'number' && e.readonly) || e.readonly === true) : false
            });
        }
        var r0 = (iface.rom && iface.rom[0] && typeof iface.rom[0] === 'object') ? iface.rom[0] : null;
        return {
            rom:     r0 ? String(r0.file || '') : '',
            speed:   (typeof iface.speed === 'number') ? !!iface.speed : true,
            trace:   !!((typeof iface.trace === 'number' && iface.trace) || iface.trace === true),
            drives:  drives
        };
    }

    function shownCas6809(iface) {
        return {
            pad:    (typeof iface.pad === 'number' && iface.pad >= 0) ? iface.pad : 500,
            record: (typeof iface.record === 'string') ? iface.record : ''
        };
    }

    function fileCell6809(field, value, title, width) {
        return '<div class="input-group" style="width:' + (width || 300) + 'px;"><input type="text" class="form-control input-sm" data-field="' + field + '" value="' + attr6809(value) + '" title="' + attr6809(title) + '">' +
               '<span class="input-group-btn"><button type="button" class="btn btn-default btn-sm" data-action="browse-6809" title="Browse SD card for file"><i class="fa fa-folder-open"></i></button></span></div>';
    }

    function renderTapeRow6809(p) {
        var html = '<tr data-orig="' + enc6809(p) + '">';
        html += '<td><input type="checkbox" data-field="q-enable"' + (onIface6809(p.enable) ? ' checked' : '') + ' title="Play this tape"></td>';
        html += '<td>' + fileCell6809('q-file', p.file || '', 'A .cas tape image on the SD card') + '</td>';
        html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-tape6809" title="Remove this tape"><i class="fa fa-times"></i></button></td>';
        return html + '</tr>';
    }

    function renderIface6809(iface) {
        var name = String(iface.name || '');
        var on = onIface6809(iface.enable);
        var cat = iface6809Catalogue[name.toUpperCase()] || { title: name, blurb: '' };
        var html = '<div class="panel panel-default cfg-if-panel" data-if6809="1" data-orig="' + enc6809(iface) + '" style="margin-bottom:8px;border-left:3px solid #5bc0de;">';
        html += '<div class="panel-heading" style="padding:5px 10px;">';
        html += '<label style="font-size:12px;margin:0;"><input type="checkbox" data-field="if-enable"' + (on ? ' checked' : '') + ' title="Enable this interface"> <b>' + attr6809(cat.title) + '</b></label>';
        html += ' <button type="button" class="btn btn-danger btn-xs" data-action="remove-if6809" style="float:right;" title="Remove Interface"><i class="fa fa-times"></i></button>';
        html += '</div><div class="panel-body" style="padding:8px 10px;">';
        if (cat.blurb) html += '<p class="text-muted" style="font-size:11px;margin-bottom:6px;">' + cat.blurb + '</p>';

        var up = name.toUpperCase();
        if (up === 'DRAGONCART') {
            var sc = shownDos6809(iface);
            html += '<div class="form-inline" style="margin-bottom:6px;">';
            html += '<label style="font-size:12px;margin-right:6px;">Cartridge ROM</label>' + fileCell6809('dos-rom', sc.rom, 'The cartridge ROM image (e.g. roms/dragon/ddos12a.rom), 8K at $C000; empty = the slot starts empty', 320);
            html += '</div>';
        } else if (up === 'DRAGONDOS' || up === 'DRAGONFDC') {
            var s = shownDos6809(iface);
            html += '<div class="form-inline" style="margin-bottom:6px;">';
            if (up === 'DRAGONDOS')
                html += '<label style="font-size:12px;margin-right:6px;">DOS ROM</label>' + fileCell6809('dos-rom', s.rom, 'The DragonDOS ROM image (e.g. roms/dragon/ddos12a.rom), 8K at $C000', 320);
            html += ' <label style="font-size:12px;margin-left:12px;" title="Real disc timing: a transfer takes the cycles it takes on a real Dragon. Off = as fast as the DOS reads."><input type="checkbox" data-field="dos-speed"' + (s.speed ? ' checked' : '') + '> Real disc timing</label>';
            html += ' <label style="font-size:12px;margin-left:12px;" title="Log every controller command to the debug output (diagnostic)."><input type="checkbox" data-field="dos-trace"' + (s.trace ? ' checked' : '') + '> Trace</label>';
            html += '</div>';
            html += '<table class="table table-condensed table-bordered" data-section="dos-drives" style="width:auto !important;font-size:12px;margin-bottom:0;">';
            html += '<thead><tr><th>Drive</th><th title="Mount this drive">En</th><th title=".vdk or .dsk (JVC) image on the SD card">Disc image</th><th title="Refuse writes to this drive">Read only</th></tr></thead><tbody>';
            for (var d = 0; d < 4; d++) {
                var dv = s.drives[d];
                html += '<tr data-drive="' + d + '">';
                html += '<td>' + (d + 1) + '</td>';
                html += '<td><input type="checkbox" data-field="drv-en"' + (dv.enable ? ' checked' : '') + '></td>';
                html += '<td>' + fileCell6809('drv-file', dv.file, 'Disc image for drive ' + (d + 1) + ' (.vdk or .dsk/JVC); empty = no disc') + '</td>';
                html += '<td style="text-align:center;"><input type="checkbox" data-field="drv-ro"' + (dv.readonly ? ' checked' : '') + '></td>';
                html += '</tr>';
            }
            html += '</tbody></table>';
        } else if (up === 'CMT-CAS') {
            var c = shownCas6809(iface);
            html += '<div class="form-inline" style="margin-bottom:6px;">';
            html += '<label style="font-size:12px;margin-right:6px;" title="Milliseconds of leader played at each motor-on.">Leader pad (ms)</label><input type="number" class="form-control input-sm" data-field="cas-pad" min="0" max="10000" value="' + c.pad + '" style="width:90px;">';
            html += ' <label style="font-size:12px;margin:0 6px 0 14px;">Record to</label>' + fileCell6809('cas-record', c.record, 'CSAVE is recorded into this .cas file on the SD card; empty = no recording', 280);
            html += '</div>';
            html += '<table class="table table-condensed table-bordered" data-section="cas-queue" style="width:auto !important;font-size:12px;margin-bottom:4px;">';
            html += '<thead><tr><th title="Play this tape">En</th><th title="Tapes play in this order">Tape queue (.cas)</th><th></th></tr></thead><tbody>';
            var q = iface.param || [];
            for (var t = 0; t < q.length; t++) {
                if (q[t] && typeof q[t] === 'object') html += renderTapeRow6809(q[t]);
            }
            html += '</tbody></table>';
            html += '<button type="button" class="btn btn-success btn-xs" data-action="add-tape6809"><i class="fa fa-plus"></i> Add Tape</button>';
        } else {
            html += '<p style="font-size:12px;">Interface "' + attr6809(name) + '" is not a Dragon card - the firmware ignores it. Kept as loaded.</p>';
        }
        html += '</div></div>';
        return html;
    }

    function collectIface6809($p) {
        var f = dec6809($p);
        var o = clone6809(f);
        var name = String(f.name || '').toUpperCase();
        var on = $p.find('[data-field="if-enable"]').is(':checked');
        if (on !== onIface6809(f.enable)) o.enable = flag6809(f.enable, on);

        if (name === 'DRAGONCART' || name === 'DRAGONDOS') {
            var sr = shownDos6809(f);
            var rom = $.trim($p.find('[data-field="dos-rom"]').val());
            if (rom !== sr.rom) {
                if (!o.rom || !o.rom.length || typeof o.rom[0] !== 'object') o.rom = [{ enable: 1, file: rom }];
                else o.rom[0].file = rom;
            }
        }
        if (name === 'DRAGONDOS' || name === 'DRAGONFDC') {
            var s = shownDos6809(f);
            var sp = $p.find('[data-field="dos-speed"]').is(':checked');
            if (sp !== s.speed) o.speed = sp ? 1 : 0;
            var tr = $p.find('[data-field="dos-trace"]').is(':checked');
            if (tr !== s.trace) o.trace = flag6809(f.trace, tr);

            // Drives 1-4 are param[0..3] by position (a disabled entry still holds its drive's place).
            var params = clone6809(f.param) || [];
            var out = [];
            for (var d = 0; d < 4; d++) {
                var dv  = s.drives[d];
                var $r  = $p.find('tr[data-drive="' + d + '"]');
                var en  = $r.find('[data-field="drv-en"]').is(':checked');
                var fl  = $r.find('[data-field="drv-file"]').val();
                var ro  = $r.find('[data-field="drv-ro"]').is(':checked');
                var e   = dv.present ? params[d] : null;
                if (en === dv.enable && fl === dv.file && ro === dv.readonly) { out.push(e); continue; }
                if (!e) e = { enable: 1, file: '' };
                if (en !== dv.enable) e.enable = flag6809(e.enable, en);
                e.file = fl;
                if (ro !== dv.readonly) e.readonly = flag6809(e.readonly, ro);
                out.push(e);
            }
            // Untouched placeholders (no entry in the config) are not invented, but a drive set beyond
            // a gap needs the earlier positions filled.
            while (out.length && out[out.length - 1] === null) out.pop();
            for (var k = 0; k < out.length; k++) if (out[k] === null) out[k] = { enable: 1, file: '' };
            var extra = params.slice(4);
            var merged = out.concat(out.length === 4 ? extra : []);
            if (f.param !== undefined || merged.length) o.param = merged;
        } else if (name === 'CMT-CAS') {
            var c = shownCas6809(f);
            var pad = parseInt($p.find('[data-field="cas-pad"]').val(), 10);
            if (isNaN(pad) || pad < 0) pad = c.pad;
            keep6809(o, 'pad', pad, c.pad);
            keep6809(o, 'record', $p.find('[data-field="cas-record"]').val(), c.record);
            var q = [];
            $p.find('table[data-section="cas-queue"] tbody tr').each(function() {
                var $t = $(this);
                var p = dec6809($t);
                var n = clone6809(p);
                var qen = $t.find('[data-field="q-enable"]').is(':checked');
                if (qen !== onIface6809(p.enable)) n.enable = flag6809(p.enable, qen);
                keep6809(n, 'file', $t.find('[data-field="q-file"]').val(), p.file || '');
                q.push(n);
            });
            // Entries that were not objects were not rendered; an unchanged list comes back as loaded.
            if (f.param !== undefined || q.length) o.param = q;
        }
        return o;
    }

    function shownDrv6809(drv) {
        var model = /64/.test(String(drv.model === undefined ? '' : drv.model)) ? '64' : '32';
        return {
            enable: on6809Default(drv.enable),
            type:   pick6809([['PHYSICAL'], ['VIRTUAL']], drv.type, 'PHYSICAL'),
            video:  pick6809([['track'], ['all'], ['none']], drv.video, 'track'),
            model:  model
        };
    }

    function renderDriver6809(drv) {
        var drvId = uid('drv');
        var name  = String(drv.name || '');
        var s     = shownDrv6809(drv);
        var dragon = isDragon6809(name);
        var cat   = driver6809Catalogue[name] || { title: name || '(no name)', blurb: '' };
        var inBuild = (knownDrivers.indexOf(name) !== -1) || (name === 'Dragon' && knownDrivers.indexOf('Dragon32') !== -1);

        var html = '<div class="panel cfg-driver-panel panel-default" data-drv6809="1" data-orig="' + enc6809(drv) + '">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + drvId + '">';
        html += '<i class="fa fa-plug"></i> <b>' + attr6809(cat.title) + '</b> <small class="text-muted">(' + attr6809(name) + ')</small>';
        html += s.enable ? '<span class="label label-success" style="margin-left:6px;">ON</span>' : '<span class="label label-default" style="margin-left:6px;">OFF</span>';
        if (!inBuild) html += '<span class="label label-warning" style="margin-left:6px;" title="The running firmware does not carry this driver; it skips it at boot.">not in this firmware</span>';
        html += ' <button type="button" class="btn btn-danger btn-xs" data-action="remove-drv6809" style="float:right;margin-top:-1px;" title="Remove Driver"><i class="fa fa-times"></i></button>';
        html += ' <i class="fa fa-chevron-down" style="float:right;margin-top:3px;margin-right:8px;"></i>';
        html += '</div>';
        html += '<div id="' + drvId + '" class="panel-collapse collapse in"><div class="panel-body">';
        if (cat.blurb) html += '<p class="text-muted" style="font-size:12px;">' + cat.blurb + '</p>';

        html += '<div class="form-inline" style="margin-bottom:10px;">';
        html += '<label style="font-size:12px;margin-right:10px;" title="PHYSICAL = the host\'s own RAM and ROM on the bus; VIRTUAL = RAM and ROM in the pico (selects the virtual bus mode)">Type: ' +
                select6809('drv-type', [['PHYSICAL', 'PHYSICAL'], ['VIRTUAL', 'VIRTUAL']], s.type) + '</label>';
        if (dragon) {
            html += '<label style="font-size:12px;margin-right:10px;" title="VIRTUAL mode: which RAM is written through to the Dragon for its video. Track = the RAM the SAM displays, copied once when it is first displayed (page flipping costs one copy per page); All = all RAM is write-through (always coherent, every RAM write is a bus write); None = no host display.">Video: ' +
                    select6809('drv-video', [['track', 'Track the SAM'], ['all', 'All RAM'], ['none', 'None']], s.video) + '</label>';
            if (name === 'Dragon' || drv.model !== undefined)
                html += '<label style="font-size:12px;margin-right:10px;" title="Which Dragon. A &quot;model&quot; key overrides the 32/64 in the driver name.">Model: ' +
                        select6809('drv-model', [['32', 'Dragon 32'], ['64', 'Dragon 64']], s.model) + '</label>';
        }
        html += '<label style="font-size:12px;" title="Enable or disable this driver"><input type="checkbox" data-field="drv-enable"' + (s.enable ? ' checked' : '') + '> Enabled</label>';
        html += '</div>';

        // System ROMs.
        html += '<div data-section="drv-roms6809" style="margin-bottom:10px;">';
        html += '<h5 style="font-size:13px;font-weight:bold;margin-bottom:4px;border-bottom:1px solid #eee;padding-bottom:4px;">System ROMs</h5>';
        if (dragon) html += '<p class="text-muted" style="font-size:11px;margin-bottom:4px;">VIRTUAL mode only - a physical Dragon runs its own ROMs. ROM 1 is the BASIC at $8000 (the Dragon 64\'s 32K-mode BASIC); ROM 2 is the Dragon 64\'s 64K-mode BASIC.</p>';
        html += '<table class="table table-condensed table-bordered cfg-rom-table" data-section="drv-rom6809" style="width:auto !important;"><thead><tr>';
        if (dragon) html += '<th>Use</th>';
        html += '<th title="Load this ROM">En</th><th title="ROM image file on the SD card">File</th>';
        if (!dragon) html += '<th title="Load address (hex). Empty = the image ends at $FFFF.">Load at</th><th title="PSRAM bank">Bank</th>';
        html += '<th></th></tr></thead><tbody>';
        var roms = drv.rom || [];
        for (var r = 0; r < roms.length; r++) {
            if (roms[r] && typeof roms[r] === 'object') html += renderRomRow6809(roms[r], r, name);
        }
        html += '</tbody></table>';
        html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-rom6809" title="Add a system ROM"><i class="fa fa-plus"></i> Add ROM</button>';
        html += '</div>';

        // Interfaces (the Dragon's virtual cards). Open6809 has none: any it carries are kept as loaded.
        var ifs = iface6809ByDriver[name];
        if (ifs) {
            html += '<div data-section="interfaces6809">';
            html += '<h5 style="font-size:13px;font-weight:bold;margin-bottom:8px;border-bottom:1px solid #eee;padding-bottom:4px;">Interfaces</h5>';
            var list = drv['if'] || [];
            for (var i = 0; i < list.length; i++) {
                if (list[i] && typeof list[i] === 'object') html += renderIface6809(list[i]);
            }
            html += '<div class="cfg-add-if-controls btn-group" style="margin-top:6px;">';
            html += '<button type="button" class="btn btn-success btn-xs dropdown-toggle" data-toggle="dropdown">';
            html += '<i class="fa fa-plus"></i> Add Interface <span class="caret"></span></button>';
            html += '<ul class="dropdown-menu" role="menu">';
            for (var k = 0; k < ifs.length; k++) html += catMenuItem(iface6809Catalogue, ifs[k], 'add-if6809', 'data-ifname');
            html += '</ul></div>';
            html += '</div>';
        }
        html += '</div></div></div>';
        return html;
    }

    function collectDriver6809($d) {
        var drv = dec6809($d);
        var s = shownDrv6809(drv);
        var o = clone6809(drv);
        var en = $d.find('[data-field="drv-enable"]').first().is(':checked');
        if (en !== s.enable) o.enable = flag6809(drv.enable, en);
        keep6809(o, 'type', $d.find('[data-field="drv-type"]').first().val(), s.type);
        var $v = $d.find('[data-field="drv-video"]').first();
        if ($v.length) keep6809(o, 'video', $v.val(), s.video);
        var $m = $d.find('[data-field="drv-model"]').first();
        if ($m.length && $m.val() !== s.model) o.model = parseInt($m.val(), 10);

        var roms = [];
        $d.find('table[data-section="drv-rom6809"] tbody tr').each(function() { roms.push(collectRom6809($(this))); });
        if (drv.rom !== undefined || roms.length) o.rom = roms;

        var $ifs = $d.find('[data-section="interfaces6809"]');
        if ($ifs.length) {
            var ifs = [];
            $ifs.find('[data-if6809]').each(function() { ifs.push(collectIface6809($(this))); });
            if (drv['if'] !== undefined || ifs.length) o['if'] = ifs;
        }
        return o;
    }

    function newDriver6809(name) {
        if (name === 'Dragon32')
            return { enable: 1, name: name, type: 'PHYSICAL', video: 'track', rom: [ { enable: 1, file: 'roms/dragon/d32.rom' } ], 'if': [] };
        if (name === 'Dragon64')
            return { enable: 1, name: name, type: 'PHYSICAL', video: 'track',
                     rom: [ { enable: 1, file: 'roms/dragon/d64rom1.rom' }, { enable: 1, file: 'roms/dragon/d64rom2.rom' } ], 'if': [] };
        return { enable: 1, name: name, type: 'PHYSICAL', rom: [] };
    }

    function newIface6809(name) {
        if (name === 'DRAGONCART')
            return { name: 'DRAGONCART', type: 'VIRTUAL', enable: 1, rom: [ { enable: 1, file: 'roms/dragon/ddos12a.rom' } ] };
        if (name === 'DRAGONFDC')
            return { name: 'DRAGONFDC', type: 'VIRTUAL', enable: 1, speed: 1, rom: [],
                     param: [ { enable: 1, file: '' }, { enable: 1, file: '' }, { enable: 1, file: '' }, { enable: 1, file: '' } ] };
        if (name === 'DRAGONDOS')
            return { name: 'DRAGONDOS', type: 'VIRTUAL', enable: 1, speed: 1,
                     rom: [ { enable: 1, file: 'roms/dragon/ddos12a.rom' } ],
                     param: [ { enable: 1, file: '' }, { enable: 1, file: '' }, { enable: 1, file: '' }, { enable: 1, file: '' } ] };
        return { name: 'CMT-CAS', type: 'VIRTUAL', enable: 1, pad: 500, record: '', rom: [], param: [] };
    }

    function renderDrivers6809(containerId, driversArr) {
        var id = uid('drv');
        var html = '<div class="cfg-section cfg-devpanel">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-plug"></i> Drivers <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body" data-section="drivers6809">';
        var n = 0;
        for (var d = 0; d < (driversArr || []).length; d++) {
            if (driversArr[d] && typeof driversArr[d] === 'object') { html += renderDriver6809(driversArr[d]); n++; }
        }
        if (!n) html += '<p class="text-muted cfg-no-drivers" style="font-size:12px;">No drivers configured: the CPU runs as a vanilla 6809 with every cycle on the host\'s bus.</p>';
        html += '<div class="btn-group cfg-btn-add" style="margin-top:8px;">';
        html += '<button type="button" class="btn btn-success btn-xs dropdown-toggle" data-toggle="dropdown">';
        html += '<i class="fa fa-plus"></i> Add Driver <span class="caret"></span></button>';
        html += '<ul class="dropdown-menu" role="menu">';
        for (var k = 0; k < knownDrivers.length; k++) html += catMenuItem(driver6809Catalogue, knownDrivers[k], 'add-drv6809', 'data-drvname');
        html += '</ul></div>';
        html += '</div></div></div></div>';

        var $c = $('#' + containerId);
        $c.off();
        $c.html(html);

        $c.on('click', '[data-action="add-drv6809"]', function(e) {
            e.preventDefault();
            var name = $(this).data('drvname') || '';
            if (!name) return;
            var $section = $(this).closest('[data-section="drivers6809"]');
            $section.find('.cfg-no-drivers').remove();
            $(renderDriver6809(newDriver6809(name))).insertBefore($(this).closest('.btn-group'));
        });
        $c.on('click', '[data-action="remove-drv6809"]', function(e) {
            e.stopPropagation();
            var $d = $(this).closest('[data-drv6809]');
            modalConfirm('Remove this driver and all its interfaces?', function() { $d.remove(); });
        });
        $c.on('click', '[data-action="add-rom6809"]', function() {
            var $d = $(this).closest('[data-drv6809]');
            var name = dec6809($d).name;
            var $tb = $(this).closest('[data-section="drv-roms6809"]').find('tbody');
            $tb.append(renderRomRow6809({ enable: 1, file: '' }, $tb.find('tr').length, name));
        });
        $c.on('click', '[data-action="remove-rom6809"]', function() {
            var row = $(this).closest('tr');
            modalConfirm('Remove this ROM entry?', function() { row.remove(); });
        });
        $c.on('click', '[data-action="browse-rom6809"]', function() {
            openFileBrowser($(this).closest('td').find('[data-field="rom-file"]'));
        });
        $c.on('click', '[data-action="browse-6809"]', function() {
            openFileBrowser($(this).closest('.input-group').find('input'));
        });
        $c.on('click', '[data-action="add-if6809"]', function(e) {
            e.preventDefault();
            var name = $(this).data('ifname') || '';
            if (!name) return;
            $(renderIface6809(newIface6809(name))).insertBefore($(this).closest('.cfg-add-if-controls'));
        });
        $c.on('click', '[data-action="remove-if6809"]', function(e) {
            e.stopPropagation();
            var $p = $(this).closest('[data-if6809]');
            modalConfirm('Remove this interface?', function() { $p.remove(); });
        });
        $c.on('click', '[data-action="add-tape6809"]', function() {
            $(this).closest('.panel-body').find('table[data-section="cas-queue"] tbody').append(renderTapeRow6809({ enable: 1, file: '' }));
        });
        $c.on('click', '[data-action="remove-tape6809"]', function() {
            var row = $(this).closest('tr');
            modalConfirm('Remove this tape from the queue?', function() { row.remove(); });
        });
    }

    function collectDrivers6809(containerId) {
        var arr = [];
        $('#' + containerId + ' [data-drv6809]').each(function() { arr.push(collectDriver6809($(this))); });
        return arr;
    }

    // One 6809 partition: the base object is kept so collect6809Partition() writes back everything the
    // form does not edit.
    function renderPartition6809(prefix, part, title) {
        part = (part && typeof part === 'object') ? part : {};
        part6809Base[prefix] = clone6809(part);
        renderCpu6809Section('cfg-' + prefix + '-cpu6502', part);
        renderCoreSection('cfg-' + prefix + '-core', part.core || {}, title + ' Core Settings', false, coreDefaultsFor(part));
        renderMemory6809('cfg-' + prefix + '-memory', part.memory || []);
        $('#cfg-' + prefix + '-io').empty();
        renderDrivers6809('cfg-' + prefix + '-drivers', part.drivers || []);
        // Devices and interlinks: the 6502 rules (memory decode, cpu.IRQ) with the 6809's own cpu.* pins.
        // A Dragon persona has its own floppy controller (DRAGONFDC) and a fixed PSRAM layout: the firmware
        // refuses the WD2797 catalogue device there, so it is not offered.
        var dragon6809 = (part.drivers || []).some(function(d) { return d && /^Dragon/i.test(String(d.name || '')); });
        PicoZ80Devices.renderDeviceSection('cfg-' + prefix + '-device', part.device || part.devices || [], '6809',
                                           dragon6809 ? ['WD2797'] : []);
        PicoZ80Devices.renderInterlinkSection('cfg-' + prefix + '-interlink', part.interlink || [], '6809');
    }

    function collect6809Partition(prefix) {
        var base = part6809Base[prefix] || {};
        var obj  = clone6809(base);
        collectCpu6809('cfg-' + prefix + '-cpu6502', obj, base);
        var core = collectCore6809('cfg-' + prefix + '-core', base.core);
        if (base.core !== undefined || Object.keys(core).length) obj.core = core;
        var mem = collectMemory6809('cfg-' + prefix + '-memory');
        if (base.memory !== undefined || mem.length) obj.memory = mem;
        var drv = collectDrivers6809('cfg-' + prefix + '-drivers');
        if (base.drivers !== undefined || drv.length) obj.drivers = drv;
        // The device list goes back under the key it was loaded from ("device", or the legacy "devices").
        var devKey = (base.device === undefined && base.devices !== undefined) ? 'devices' : 'device';
        var dev = PicoZ80Devices.collectDevice('cfg-' + prefix + '-device');
        if (base[devKey] !== undefined || dev.length) obj[devKey] = dev;
        var il = PicoZ80Devices.collectInterlink('cfg-' + prefix + '-interlink');
        if (base.interlink !== undefined || il.length) obj.interlink = il;
        return obj;
    }

    function renderIOSection(containerId, ioArr) {
        // A 6502 has no separate I/O address space: peripherals are memory mapped, so an interface's
        // "port" is just an address and belongs in the Memory Regions table. Render nothing rather
        // than an empty panel the user cannot usefully fill in.
        if (cpuIs6502()) {
            $('#' + containerId).empty();
            return;
        }

        var id = uid('io');
        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-exchange"></i> I/O Regions <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body">';

        html += '<div class="table-responsive">';
        html += '<table class="table table-condensed table-bordered cfg-table" data-section="io">';
        html += '<thead><tr>';
        html += '<th class="cfg-enable-col" title="Enable this I/O region">En</th>';
        html += '<th title="I/O start address (16-bit)">Address</th>';
        html += '<th title="I/O address range size">Size</th>';
        html += '<th title="I/O type (Physical device or virtual Function)">Type</th>';
        html += '<th title="Function name (only when type is FUNC)">Function</th>';
        html += '<th></th>';
        html += '</tr></thead>';
        html += '<tbody>';

        if (ioArr) {
            for (var i = 0; i < ioArr.length; i++) {
                html += renderIORow(ioArr[i]);
            }
        }

        html += '</tbody></table></div>';
        html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-io"><i class="fa fa-plus"></i> Add I/O Region</button>';
        html += '</div></div></div></div>';

        var $ioc = $('#' + containerId);
        $ioc.html(html);

        // Clear this section's event namespace before rebinding — the container element persists across
        // re-renders, so delegated handlers bound here would otherwise accumulate (a single "Add I/O
        // Region" click adding multiple rows, and the remove-confirm modal opening more than once, whose
        // extra stacked modals block the page). See the matching note in renderMemorySection.
        $ioc.off('.cfgio');

        $ioc.on('click.cfgio', '[data-action="add-io"]', function() {
            var $tbody = $(this).closest('.panel-body').find('table tbody');
            $tbody.append(renderIORow({ enable: 0, addr: 0, size: 0, type: "PHYSICAL", func: "" }));
        });

        $ioc.on('click.cfgio', '[data-action="remove-row"]', function() {
            var row = $(this).closest('tr');
            modalConfirm('Remove this I/O region?', function() { row.remove(); });
        });

        // Bind address/size validation: 16-bit, addr+size <= 64K (except 0+0x10000).
        bindIOAddrValidation($ioc);

        // Enable/disable Function field based on type selection; update tooltip.
        $ioc.on('change.cfgio', '[data-field="type"]', function() {
            var val = $(this).val();
            var $func = $(this).closest('tr').find('[data-field="func"]');
            if (val === 'FUNC') {
                $func.prop('disabled', false).css('opacity', '');
            } else {
                $func.prop('disabled', true).css('opacity', '0.4').val('');
            }
            $(this).attr('title', ioTypeTooltips[val] || '');
        });
    }

    // I/O type tooltips.
    var ioTypeTooltips = {
        PHYSICAL: 'Physical I/O device on the host, accessed via Z80 bus',
        FUNC:     'I/O resolved via a named function providing a virtual device'
    };

    function renderIORow(io) {
        var chk = io.enable ? ' checked' : '';
        var isFunc = (io.type === 'FUNC');
        var funcDis = isFunc ? '' : ' disabled';
        var funcStyle = isFunc ? '' : 'opacity:0.4;';
        var html = '<tr>';
        html += '<td class="cfg-enable-col"><input type="checkbox" data-field="enable"' + chk + ' title="Enable this I/O region"></td>';
        html += '<td><input type="text" class="cfg-hex-input cfg-addr-input" data-field="addr" value="' + toHex(io.addr, 4) + '" title="I/O start address (16-bit)"></td>';
        html += '<td><input type="text" class="cfg-hex-input cfg-size-input" data-field="size" value="' + toHex(io.size, 4) + '" title="I/O address range size (addr+size &le; 0x10000)"></td>';
        html += '<td><select data-field="type" title="' + (ioTypeTooltips[io.type] || '') + '">';
        $.each(["PHYSICAL", "FUNC"], function(i, t) {
            html += '<option value="' + t + '"' + (io.type === t ? ' selected' : '') + '>' + t + '</option>';
        });
        html += '</select></td>';
        html += '<td><input type="text" class="cfg-func-input" data-field="func" value="' + (io.func || '') + '"' + funcDis + ' style="' + funcStyle + '" title="Function name (only when type is FUNC)"></td>';
        html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row" title="Remove this I/O region"><i class="fa fa-times"></i></button></td>';
        html += '</tr>';
        return html;
    }

    function collectIO(containerId) {
        var arr = [];
        $('#' + containerId + ' table[data-section="io"] tbody tr').each(function() {
            var $tr = $(this);
            arr.push({
                enable: $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0,
                addr:   parseAddr($tr.find('[data-field="addr"]').val()),
                size:   parseAddr($tr.find('[data-field="size"]').val()),
                type:   $tr.find('[data-field="type"]').val(),
                func:   $tr.find('[data-field="func"]').val()
            });
        });
        return arr;
    }

    // -----------------------------------------------------------------------
    //  ROM Entry Renderer (a single ROM file with its load addresses)
    // -----------------------------------------------------------------------

    function renderRomEntry(rom, romIdx, hideLoadAddr) {
        var romId = uid('rom');
        var romChk = rom.enable ? ' checked' : '';
        var html = '<div class="panel panel-default" style="margin-bottom:4px; border-left:2px solid #5cb85c;" data-rom-idx="' + romIdx + '">';
        html += '<div class="panel-heading" style="padding:3px 8px; font-size:11px; cursor:pointer;" data-toggle="collapse" data-target="#' + romId + '">';
        html += '<input type="checkbox" data-field="rom-enable"' + romChk + ' style="margin-right:4px;" title="Enable loading this ROM file">';
        html += '<input type="text" data-field="rom-file" value="' + (rom.file || '') + '" style="width:220px;font-size:11px;" title="ROM image file path on the SD card">';
        html += ' <button type="button" class="btn btn-default btn-xs" data-action="browse-file-rom" title="Browse SD card for ROM file" style="padding:0px 4px;font-size:10px;"><i class="fa fa-folder-open"></i></button>';
        html += ' <button type="button" class="btn btn-danger btn-xs" data-action="remove-rom" title="Remove this ROM entry" style="padding:0px 4px;font-size:10px;float:right;margin-right:20px;"><i class="fa fa-times"></i></button>';
        if (!hideLoadAddr) html += ' <i class="fa fa-chevron-right" style="float:right;margin-top:2px;"></i>';
        html += '</div>';
        if (!hideLoadAddr) {
            html += '<div id="' + romId + '" class="panel-collapse collapse">';
            html += '<div class="panel-body" style="padding:6px;">';
            html += renderRomLoadAddrs(rom.loadaddr);
            html += '</div></div>';
        }
        html += '</div>';
        return html;
    }

    // -----------------------------------------------------------------------
    //  ROM Load Address Renderer (nested within interface)
    // -----------------------------------------------------------------------

    function renderRomLoadAddrs(loadaddrs) {
        if (!loadaddrs || loadaddrs.length === 0) return '<em>No load addresses</em>';
        var html = '<table class="table table-condensed table-bordered cfg-rom-table" data-section="loadaddr">';
        html += '<thead><tr>';
        html += '<th title="Enable this load address entry">En</th>';
        html += '<th title="Byte offset within the ROM file to start reading from">Position</th>';
        html += '<th title="Target address in the Z80 memory map to load data into">Addr</th>';
        html += '<th title="Virtual PSRAM 64K bank number (0-63)">Bank</th>';
        html += '<th title="Number of bytes to load from the ROM file">Size</th>';
        html += '<th title="T-cycle wait states inserted per access to this region">T-Wait</th>';
        html += '<th title="T-cycle synchronisation delay per access">T-Sync</th>';
        html += '<th></th></tr></thead>';
        html += '<tbody>';
        for (var i = 0; i < loadaddrs.length; i++) {
            var la = loadaddrs[i];
            var chk = la.enable ? ' checked' : '';
            html += '<tr>';
            html += '<td><input type="checkbox" data-field="enable"' + chk + ' title="Enable this load address entry"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="position" value="' + toHex(la.position, 4) + '" style="width:70px;" title="Byte offset within ROM file"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="addr" value="' + toHex(la.addr, 4) + '" style="width:70px;" title="Target Z80 memory address"></td>';
            html += '<td><input type="number" data-field="bank" min="0" max="63" value="' + (la.bank || 0) + '" style="width:50px;" title="Virtual PSRAM 64K bank (0-63)"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="size" value="' + toHex(la.size, 4) + '" style="width:70px;" title="Number of bytes to load"></td>';
            html += '<td><input type="number" data-field="tcycwait" min="0" max="255" value="' + (la.tcycwait || 0) + '" style="width:45px;" title="T-cycle wait states per access"></td>';
            html += '<td><input type="number" data-field="tcycsync" min="0" max="255" value="' + (la.tcycsync || 0) + '" style="width:45px;" title="T-cycle sync delay per access"></td>';
            html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row" title="Remove this load address"><i class="fa fa-times"></i></button></td>';
            html += '</tr>';
        }
        html += '</tbody></table>';
        html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-loadaddr"><i class="fa fa-plus"></i> Add</button>';
        return html;
    }

    function collectLoadAddrs($container) {
        var arr = [];
        $container.find('table[data-section="loadaddr"] tbody tr').each(function() {
            var $tr = $(this);
            arr.push({
                enable:   $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0,
                position: parseAddr($tr.find('[data-field="position"]').val()),
                addr:     parseAddr($tr.find('[data-field="addr"]').val()),
                bank:     parseInt($tr.find('[data-field="bank"]').val(), 10) || 0,
                size:     parseAddr($tr.find('[data-field="size"]').val()),
                tcycwait: parseInt($tr.find('[data-field="tcycwait"]').val(), 10) || 0,
                tcycsync: parseInt($tr.find('[data-field="tcycsync"]').val(), 10) || 0
            });
        });
        return arr;
    }

    // -----------------------------------------------------------------------
    //  Address Map Renderer (for interface addrmap)
    // -----------------------------------------------------------------------

    function renderAddrMapTable(addrmaps) {
        if (!addrmaps || addrmaps.length === 0) return '';
        var html = '<div style="margin-top:6px;"><b style="font-size:11px;">Address Map</b>';
        html += '<table class="table table-condensed table-bordered cfg-rom-table" data-section="addrmap">';
        html += '<thead><tr>';
        html += '<th title="Enable this address remap">En</th>';
        html += '<th title="Source address in the Z80 memory map">Src Addr</th>';
        html += '<th title="Size of the remapped region in bytes">Size</th>';
        html += '<th title="Destination address the source is remapped to">Dst Addr</th>';
        html += '<th></th></tr></thead>';
        html += '<tbody>';
        for (var i = 0; i < addrmaps.length; i++) {
            var am = addrmaps[i];
            var chk = am.enable ? ' checked' : '';
            html += '<tr>';
            html += '<td><input type="checkbox" data-field="enable"' + chk + ' title="Enable this address remap"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="srcaddr" value="' + toHex(am.srcaddr, 4) + '" style="width:70px;" title="Source Z80 memory address"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="size" value="' + toHex(am.size, 4) + '" style="width:70px;" title="Remapped region size in bytes"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="dstaddr" value="' + toHex(am.dstaddr, 4) + '" style="width:70px;" title="Destination address"></td>';
            html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row" title="Remove this address remap"><i class="fa fa-times"></i></button></td>';
            html += '</tr>';
        }
        html += '</tbody></table></div>';
        return html;
    }

    function collectAddrMap($container) {
        var arr = [];
        $container.find('table[data-section="addrmap"] tbody tr').each(function() {
            var $tr = $(this);
            arr.push({
                enable:  $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0,
                srcaddr: parseAddr($tr.find('[data-field="srcaddr"]').val()),
                size:    parseAddr($tr.find('[data-field="size"]').val()),
                dstaddr: parseAddr($tr.find('[data-field="dstaddr"]').val())
            });
        });
        return arr;
    }

    // -----------------------------------------------------------------------
    //  I/O Map Renderer (for interface iomap)
    // -----------------------------------------------------------------------

    function renderIOMapTable(iomaps) {
        if (!iomaps || iomaps.length === 0) return '';
        var html = '<div style="margin-top:6px;"><b style="font-size:11px;">I/O Map</b>';
        html += '<table class="table table-condensed table-bordered cfg-rom-table" data-section="iomap">';
        html += '<thead><tr>';
        html += '<th title="Enable this I/O port remap">En</th>';
        html += '<th title="Source I/O port address">Src Addr</th>';
        html += '<th title="Use full 16-bit I/O addressing (BC register)">16-bit</th>';
        html += '<th title="Number of consecutive I/O ports to remap">Size</th>';
        html += '<th title="Destination I/O port address the source is remapped to">Dst Addr</th>';
        html += '<th></th></tr></thead>';
        html += '<tbody>';
        for (var i = 0; i < iomaps.length; i++) {
            var im = iomaps[i];
            var chk = im.enable ? ' checked' : '';
            var chk16 = im['16bit'] ? ' checked' : '';
            html += '<tr>';
            html += '<td><input type="checkbox" data-field="enable"' + chk + ' title="Enable this I/O port remap"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="srcaddr" value="' + toHex(im.srcaddr, 2) + '" style="width:50px;" title="Source I/O port address"></td>';
            html += '<td><input type="checkbox" data-field="16bit"' + chk16 + ' title="Use full 16-bit I/O addressing (BC register)"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="size" value="' + toHex(im.size, 2) + '" style="width:50px;" title="Number of consecutive ports to remap"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="dstaddr" value="' + toHex(im.dstaddr, 2) + '" style="width:50px;" title="Destination I/O port address"></td>';
            html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row" title="Remove this I/O remap"><i class="fa fa-times"></i></button></td>';
            html += '</tr>';
        }
        html += '</tbody></table></div>';
        return html;
    }

    function collectIOMap($container) {
        var arr = [];
        $container.find('table[data-section="iomap"] tbody tr').each(function() {
            var $tr = $(this);
            arr.push({
                enable:  $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0,
                srcaddr: parseAddr($tr.find('[data-field="srcaddr"]').val()),
                "16bit": $tr.find('[data-field="16bit"]').is(':checked') ? 1 : 0,
                size:    parseAddr($tr.find('[data-field="size"]').val()),
                dstaddr: parseAddr($tr.find('[data-field="dstaddr"]').val())
            });
        });
        return arr;
    }

    // -----------------------------------------------------------------------
    //  Param (disk/file) Renderer (for interface param)
    // -----------------------------------------------------------------------

    // Per-interface parameter descriptions: paramHints[interfaceName][paramIndex] = hint text.
    // Shown as placeholder/title on the param value input to guide the user.
    var paramHints = {
        'CMT': {
            0: 'Tape 1 - MZF file, played first on motor-on (e.g. CMT/game.mzf)',
            1: 'Tape 2 - next MZF, auto-advanced on the following LOAD',
            2: 'Tape 3 - next MZF in the queue',
            3: 'Tape 4 - next MZF in the queue',
            4: 'Tape 5 - next MZF in the queue',
            5: 'Tape 6 - next MZF in the queue'
        },
        'BBC-JIMRAM': {
            0: 'Optional image loaded into the paged RAM at boot (e.g. jim/BBC/JIM_Init.bin); leave empty for zeroed RAM'
        },
        'BBC-PRN': {
            0: 'Spool folder on the SD card for the print jobs (default prn/BBC - it must exist; create it in the File Manager)'
        },
        'BBC-RS423': {
            0: 'Transport: usb (the pico\'s third USB serial port), tcp://:2323 (listen for one terminal), or tcp://a.b.c.d:port (connect out - IP address, no names)'
        },
        'BBC-TTX': {
            0: 'Channel 0 (control latch channel 0, the ROM\'s default): an SD path to a .t42 packet stream or an 860-byte-field capture (played in a loop), or tcp://a.b.c.d:port for a teletext packet server; empty = no signal on this channel',
            1: 'Channel 1: a second source (file or tcp://a.b.c.d:port); empty = no signal',
            2: 'Channel 2: a third source (file or tcp://a.b.c.d:port); empty = no signal',
            3: 'Channel 3: a fourth source (file or tcp://a.b.c.d:port); empty = no signal'
        },
        'BBC-FDC': {
            0: 'Drive 0, side A: single-sided image, a two-sided image (DSD / ADL / DDD: both sides in this file), an ADFS image (.adf) or an MMB disc (kind MMB, file:<disc>) - DFS drive 0 / ADFS :0. Or a RAM disc: ram:200K (SSD), ram:400K (DSD), ram:160K / 320K / 640K (ADFS S / M / L) - formatted empty in PSRAM, lost at power-off unless a persist path follows: ram:400K:dsk/BBC/scratch.dsd loads that file at boot and "Save RAM discs" (Floppy menu, debug shell, or a config apply) writes it back',
            1: 'Drive 0, side B: a second single-sided image (.ssd / mmb:<disc>) making drive 0 two-sided - DFS drive 2. Overrides the second side of a two-sided image in A. Leave empty for a single-sided disc',
            2: 'Drive 1, side A: .ssd / .dsd / .adf / .adl / mmb/BEEB.MMB:<disc> - DFS drive 1 / ADFS :1',
            3: 'Drive 1, side B: second single-sided image - DFS drive 3. Leave empty for a single-sided disc'
        },
        'BBC-MMC': {
            0: 'A directory of .ssd/.dsd images (e.g. mmfs) presented as a FAT32 card for MMFS2 - sub-directories allowed, long names shortened to 8.3 as Windows does; a BEEB.MMB in it serves the original MMFS as well. Or an MMB image (e.g. mmb/BEEB.MMB) served alone as BEEB.MMB - up to 511 x 200K discs'
        },
        'BBC-SCSI': {
            0: 'Drive :0 - hard disc image, raw 256-byte sectors (hd/BBC/scsi0.dat, 20MbHDD.adl ...); ADFS boots from here (*CONFIGURE BOOT). Or a RAM disc: ram:2M (any size up to what the PSRAM arena has, formatted empty), ram:2M:hd/BBC/fast.dat to load that file at boot and write it back on "Save RAM discs"',
            1: 'Drive :1 - second image (ADFS *MOUNT :1)',
            2: 'Drive :2 - third image',
            3: 'Drive :3 - fourth image'
        },
        'CMT-ACI': {
            0: 'Tape 1 - .wav / .aif recording or a raw binary (e.g. cmt/apple1/BASIC.wav), played first; each R reads the next record',
            1: 'Tape 2 - loaded when tape 1 ends (or aci next/sel in the debug shell)',
            2: 'Tape 3 - next tape in the carousel',
            3: 'Tape 4 - next tape in the carousel',
            4: 'Tape 5 - next tape in the carousel',
            5: 'Tape 6 - next tape in the carousel'
        },
        'CMT-UEF': {
            0: 'Tape 1 - UEF image, plain or gzipped (e.g. tapes/ELITE.uef), played first on motor-on',
            1: 'Tape 2 - loaded when tape 1 ends (or bbc tape next/sel in the debug shell)',
            2: 'Tape 3 - next UEF in the carousel',
            3: 'Tape 4 - next UEF in the carousel',
            4: 'Tape 5 - next UEF in the carousel',
            5: 'Tape 6 - next UEF in the carousel'
        },
        'Celestite': {
            0: 'MZ-1R12 RAM backing file (e.g. ram/CELESTITE_R12.ram)',
            1: 'MZ-1R37 EMM backing file (e.g. ram/CELESTITE_R37.ram)'
        },
        'MZ-1R12': { 0: 'RAM backing file (e.g. ram/RAMBOARD1.ram)' },
        'MZ-1R23': { 0: 'Kanji ROM file', 1: 'Dictionary ROM file' },
        'FDC':     { 0: 'Floppy disk image A: (CPC DSK format, e.g. dsk/Disk1_A_LOCOSCRIPT.dsk)' },
        'X1FDC': {
            0: 'Drive 0 disk image - .d88 or a flat sector dump (.2d/.2dd/.dsk/.img), e.g. dsk/X1/1942/1942.d88',
            1: 'Drive 1 disk image - geometry is read from the image, so 2D (320K), 2DD (640K) and the 1M '
             + '2HD / 2D-256 formats all work',
            2: 'Drive 2 disk image (heap permitting - the boot log reports how many drives were buffered)',
            3: 'Drive 3 disk image (heap permitting)'
        },
        'MZ80FIO': {
            0: 'Drive 1 disk image (CPC DSK, e.g. dsk/MZ80K/disk1.dsk)',
            1: 'Drive 2 disk image (CPC DSK)',
            2: 'Drive 3 disk image (CPC DSK)',
            3: 'Drive 4 disk image (CPC DSK)'
        },
        'MZ-8BIO3': { 0: 'Base I/O port (default 0xB0). Channel A -> USB CDC 2, channel B -> USB CDC 3.' },
        'MZ-1E24':  { 0: 'Base I/O port (default 0xB0). Channel A -> USB CDC 2, channel B -> USB CDC 3.' }
    };

    // Known parameter types and how to render their value editor.
    // Each entry: { label, renderValue(val), collectValue($td) }
    // New parameter types can be added here as the firmware evolves.
    var paramTypes = {
        file: {
            label: 'File',
            renderValue: function(val, hint) {
                var ph = hint ? ' placeholder="' + hint + '" title="' + hint + '"' : '';
                return '<div class="input-group" style="display:flex;width:100%;min-width:260px;">'
                     + '<input type="text" data-field="param-value" value="' + (val || '') + '"' + ph + ' style="font-size:11px;flex:1;width:100%;min-width:0;">'
                     + '<span class="input-group-btn"><button type="button" class="btn btn-default btn-xs" data-action="browse-file-param" title="Browse" style="height:22px;padding:1px 6px;">'
                     + '<i class="fa fa-folder-open"></i></button></span></div>';
            },
            collectValue: function($td) {
                return $td.find('[data-field="param-value"]').val() || '';
            }
        },
        ip: {
            label: 'IP Address',
            renderValue: function(val) {
                return '<input type="text" data-field="param-value" value="' + (val || '') + '"'
                     + ' placeholder="xxx.xxx.xxx.xxx[:port]"'
                     + ' title="IP address of the netfs fileserver with optional port (e.g. 192.168.1.100 or 192.168.1.100:8080)"'
                     + ' style="font-size:11px;width:200px;font-family:monospace;">';
            },
            collectValue: function($td) {
                return $td.find('[data-field="param-value"]').val() || '';
            }
        },
        // Numeric base I/O port (e.g. the RS-232C serial card at 0xB0). Stored in the config as a
        // JSON number; displayed and accepted in hex (0xNN) or decimal.
        port: {
            label: 'Port',
            renderValue: function(val, hint) {
                var ph = hint ? ' placeholder="' + hint + '" title="' + hint + '"' : ' title="Base Z80 I/O port, e.g. 0xB0"';
                var shown = (val === '' || val === undefined || val === null)
                          ? ''
                          : (typeof val === 'number' ? '0x' + (val & 0xFF).toString(16).toUpperCase() : val);
                return '<input type="text" data-field="param-value" value="' + shown + '"'
                     + ' placeholder="0xB0"' + ph
                     + ' style="font-size:11px;width:90px;font-family:monospace;">';
            },
            collectValue: function($td) {
                var raw = ($td.find('[data-field="param-value"]').val() || '').trim();
                var n = (/^0x/i.test(raw)) ? parseInt(raw.slice(2), 16) : parseInt(raw, 10);
                if (isNaN(n)) n = 0xB0;
                return n & 0xFF;
            }
        }
    };

    // List of type keys for the dropdown, in display order.
    var paramTypeOrder = ['file', 'ip', 'port'];

    // Detect which param type a config object uses (by checking which known key is present).
    function detectParamType(paramObj) {
        for (var i = 0; i < paramTypeOrder.length; i++) {
            var key = paramTypeOrder[i];
            if (paramObj.hasOwnProperty(key)) return key;
        }
        return paramTypeOrder[0];  // default
    }

    function renderParamTable(params, ifName, drvName) {
        if (!params || params.length === 0) return '';
        var html = '<table class="table table-condensed table-bordered cfg-param-table" data-section="param" style="width:100% !important;">';
        html += '<thead><tr><th style="width:1%;" title="Enable this parameter">En</th><th style="width:1%;white-space:nowrap;" title="Parameter type">Type</th><th title="Parameter value">Value</th><th style="width:1%;"></th></tr></thead>';
        html += '<tbody>';
        for (var i = 0; i < params.length; i++) {
            html += renderParamRow(params[i], ifName, i, drvName);
        }
        html += '</tbody></table>';
        return html;
    }

    // Always-visible param section with Add button (even when no params exist).
    function renderParamSection(params, ifName, drvName) {
        var html = '<div data-section="params-wrapper" style="margin-top:6px;"><b style="font-size:11px;">Parameters</b>';
        if (params && params.length > 0) {
            html += renderParamTable(params, ifName, drvName);
        } else {
            // Empty table ready to receive rows
            html += '<table class="table table-condensed table-bordered cfg-param-table" data-section="param">';
            html += '<thead><tr><th title="Enable this parameter">En</th><th title="Parameter type">Type</th><th title="Parameter value">Value</th><th></th></tr></thead>';
            html += '<tbody></tbody></table>';
        }
        html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-param" title="Add a parameter"><i class="fa fa-plus"></i> Add Parameter</button>';
        html += '</div>';
        return html;
    }

    // Machine-specific hint overrides: paramHintsByDriver[driverName][interfaceName][paramIndex]. The X1 is the
    // one machine so far whose cassette takes a different file format - .tap sampled bitstreams rather than the
    // MZ series' MZF records - so its tape slots need their own wording.
    var paramHintsByDriver = {
        'X1': {
            'CMT': {
                0: 'Tape 1 - .tap file, played first on PLAY (e.g. CMT/X1/game.tap)',
                1: 'Tape 2 - next .tap, stepped to by FF / APSS +1',
                2: 'Tape 3 - next .tap in the queue',
                3: 'Tape 4 - next .tap in the queue',
                4: 'Tape 5 - next .tap in the queue',
                5: 'Tape 6 - next .tap in the queue'
            }
        }
    };

    // Fixed parameter SLOTS: interfaces whose parameters have a fixed meaning by position show that
    // meaning in the Type column instead of the generic type selector, so a user can see at a glance
    // which file goes where (the BBC floppy's two sides per drive, the tape carousel's slots).
    var paramSlotLabels = {
        'BBC-FDC': ['Drive 0 \u00b7 Side A', 'Drive 0 \u00b7 Side B', 'Drive 1 \u00b7 Side A', 'Drive 1 \u00b7 Side B'],
        'BBC-MMC': ['Image folder or MMB'],
        'BBC-SCSI': ['Drive :0', 'Drive :1', 'Drive :2', 'Drive :3'],
        'BBC-JIMRAM': ['Init image (optional)'],
        'BBC-PRN': ['Spool folder'],
        'BBC-RS423': ['Transport'],
        'BBC-TTX': ['Channel 0', 'Channel 1', 'Channel 2', 'Channel 3'],
        'CMT-UEF': ['Tape 1', 'Tape 2', 'Tape 3', 'Tape 4', 'Tape 5', 'Tape 6'],
        'CMT-ACI': ['Tape 1', 'Tape 2', 'Tape 3', 'Tape 4', 'Tape 5', 'Tape 6']
    };
    function getParamSlotLabel(ifName, paramIdx) {
        var l = ifName && paramSlotLabels[ifName];
        return (l && l[paramIdx]) ? l[paramIdx] : null;
    }
    // Image KIND choices for slots whose file cannot be classified by name alone (archives name
    // BBC images freely, e.g. ACORN3_A.BBC). Stored as the parameter's "type"; "auto" = by extension.
    var paramSlotKinds = {
        'BBC-FDC': [
            { value: 'auto', label: 'Auto (by extension and size)' },
            { value: 'ssd',  label: 'SSD - DFS, one side' },
            { value: 'dsd',  label: 'DSD - DFS, both sides in this file' },
            { value: 'mmb',  label: 'MMB disc (file:<disc>)' },
            { value: 'adf',  label: 'ADF - ADFS S/M/L, side after side' },
            { value: 'adl',  label: 'ADL - ADFS L, sides interleaved' },
            { value: 'dds',  label: 'DDS - double density DFS, one side' },
            { value: 'ddd',  label: 'DDD - double density DFS, both sides' }
        ]
    };

    function getParamHint(ifName, paramIdx, drvName) {
        var byDrv = drvName && paramHintsByDriver[drvName] && paramHintsByDriver[drvName][ifName];
        if (byDrv && byDrv[paramIdx]) return byDrv[paramIdx];
        return (ifName && paramHints[ifName] && paramHints[ifName][paramIdx]) ? paramHints[ifName][paramIdx] : '';
    }

    function renderParamRow(paramObj, ifName, paramIdx, drvName) {
        var pType = detectParamType(paramObj);
        var pValue = paramObj[pType] || '';
        var chk = paramObj.enable ? ' checked' : '';
        // Look up the per-interface hint for this param index (a machine-specific one wins where it exists).
        var hint = getParamHint(ifName, paramIdx, drvName);
        var slot = getParamSlotLabel(ifName, paramIdx);
        var html = '<tr data-param-type="' + pType + '">';
        html += '<td style="width:30px;"><input type="checkbox" data-field="enable"' + chk + ' title="Enable this parameter"></td>';
        if (slot) {
            // Fixed slot: the position IS the meaning - show it, keep the (file) type implicit. Where the
            // slot's image kind matters (the BBC floppy), a kind selector sits under the label.
            var kinds = paramSlotKinds[ifName];
            html += '<td style="width:120px;white-space:nowrap;font-size:11px;" title="' + hint.replace(/"/g, '&quot;') + '"><b>' + slot + '</b>' +
                    '<input type="hidden" data-field="param-type" value="' + pType + '">';
            if (kinds) {
                var cur = paramObj.type || 'auto';
                html += '<br><select data-field="param-kind" style="font-size:11px;width:118px;margin-top:2px;" title="Image kind">';
                for (var ki = 0; ki < kinds.length; ki++)
                    html += '<option value="' + kinds[ki].value + '"' + (kinds[ki].value === cur ? ' selected' : '') + '>' + kinds[ki].label + '</option>';
                html += '</select>';
            }
            html += '</td>';
        } else {
            html += '<td style="width:80px;"><select data-field="param-type" style="font-size:11px;width:75px;" title="Parameter type">';
            for (var i = 0; i < paramTypeOrder.length; i++) {
                var key = paramTypeOrder[i];
                var pt = paramTypes[key];
                html += '<option value="' + key + '"' + (key === pType ? ' selected' : '') + '>' + pt.label + '</option>';
            }
            html += '</select></td>';
        }
        html += '<td class="cfg-param-value-cell">' + paramTypes[pType].renderValue(pValue, hint) + '</td>';
        html += '<td style="width:30px;"><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row"><i class="fa fa-times"></i></button></td>';
        html += '</tr>';
        return html;
    }

    function collectParam($container) {
        var arr = [];
        $container.find('table[data-section="param"] tbody tr').each(function() {
            var $tr = $(this);
            var pType = $tr.find('[data-field="param-type"]').val() || 'file';
            var pt = paramTypes[pType];
            var obj = { enable: $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0 };
            if (pt) {
                obj[pType] = pt.collectValue($tr.find('.cfg-param-value-cell'));
            }
            var $kind = $tr.find('[data-field="param-kind"]');
            if ($kind.length && $kind.val() && $kind.val() !== 'auto') obj.type = $kind.val();
            arr.push(obj);
        });
        return arr;
    }

    // -----------------------------------------------------------------------
    //  Interface (driver sub-component) Renderer
    // -----------------------------------------------------------------------

    function renderInterface(iface, ifIdx, drvName) {
        var ifId = uid('if');
        var chk = iface.enable ? ' checked' : '';
        var nameLabel = iface.name || ('Interface ' + ifIdx);
        var enabledLabel = iface.enable ? '<span class="label label-success" style="margin-left:6px;">ON</span>' : '<span class="label label-default" style="margin-left:6px;">OFF</span>';

        var html = '<div class="panel cfg-if-panel" data-if-idx="' + ifIdx + '">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + ifId + '">';
        html += '<b>' + nameLabel + '</b>' + enabledLabel;
        html += ' <button type="button" class="btn btn-danger btn-xs" data-action="remove-interface" style="float:right;margin-top:-1px;" title="Remove this interface"><i class="fa fa-times"></i></button>';
        html += ' <i class="fa fa-chevron-down" style="float:right;margin-top:2px;margin-right:8px;"></i>';
        html += '</div>';
        html += '<div id="' + ifId + '" class="panel-collapse collapse">';
        html += '<div class="panel-body">';

        // Basic fields
        html += '<div class="form-inline" style="margin-bottom:8px;">';
        html += '<label style="font-size:12px;margin-right:8px;" title="Interface card or peripheral name (e.g. RFS, TZFS, MZ-1E05)">Name: <input type="text" class="form-control input-sm" data-field="if-name" value="' + (iface.name || '') + '" style="width:100px;" title="Interface name identifier"></label>';
        html += '<label style="font-size:12px;margin-right:8px;" title="VIRTUAL = emulated in software, PHYSICAL = real hardware on the bus">Type: <select class="form-control input-sm" data-field="if-type" title="VIRTUAL = emulated in software, PHYSICAL = real hardware"><option value="VIRTUAL"' + (iface.type === 'VIRTUAL' ? ' selected' : '') + '>VIRTUAL</option><option value="PHYSICAL"' + (iface.type === 'PHYSICAL' ? ' selected' : '') + '>PHYSICAL</option></select></label>';
        html += '<label style="font-size:12px;margin-right:8px;" title="Enable or disable this interface"><input type="checkbox" data-field="if-enable"' + chk + ' title="Enable this interface"> Enabled</label>';
        html += '</div>';
        // BBC Econet: station, network, fileserver address, our AUN port.
        if (iface.name === 'BBC-NET') {
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="net-opts">';
            html += '<label style="font-size:12px;margin-right:8px;" title="Our Econet station number 1-254. 0 = the low byte of the pico\'s IP address (AUN convention - what aund expects).">Station: <input type="text" class="form-control input-sm" data-field="if-net-station" value="' + (iface.station !== undefined ? iface.station : 0) + '" style="width:50px;"></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="Our Econet network number (0 = local).">Net: <input type="text" class="form-control input-sm" data-field="if-net-net" value="' + (iface.net !== undefined ? iface.net : 0) + '" style="width:40px;"></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="IP address[:port] of the fileserver (AUN station 254 unless changed below). Empty = <our subnet>.254:32768.">Fileserver: <input type="text" class="form-control input-sm" data-field="if-net-server" value="' + (iface.server || '') + '" style="width:150px;" placeholder="192.168.1.10:32768"></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="Econet station number of the fileserver (254 is the convention).">FS station: <input type="text" class="form-control input-sm" data-field="if-net-serverstation" value="' + (iface.serverstation !== undefined ? iface.serverstation : 254) + '" style="width:50px;"></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="UDP port the pico listens on for AUN (32768 normally; another port when the fileserver runs on the same machine as a simulator).">AUN port: <input type="text" class="form-control input-sm" data-field="if-net-aunport" value="' + (iface.aunport !== undefined ? iface.aunport : 32768) + '" style="width:60px;"></label>';
            html += '</div>';
        }
        // Apple I ACI: the minimum leader played before each record.
        if (iface.name === 'CMT-ACI') {
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="aci-opts">';
            html += '<label style="font-size:12px;margin-right:8px;" title="Seconds of leader tone played before each record, at least (0.1-30). The ACI firmware\'s own ~3s settle delay after R is always waited out on top, so a short value is safe; raise it only for a loader of your own that needs a long tone.">Leader (s): <input type="text" class="form-control input-sm" data-field="if-aci-leader" value="' + (iface.leader !== undefined ? iface.leader : 1.0) + '" style="width:60px;"></label>';
            html += '</div>';
        }
        // BBC floppy controller: which chip, and (1770) which board decode/latch it sits behind.
        if (iface.name === 'BBC-FDC') {
            var fdcChip  = (iface.chip === '1770') ? '1770' : '8271';
            var fdcBoard = (iface.board === 'master' || iface.board === 'acorn' || iface.board === 'watford') ? iface.board : 'auto';
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="fdc-chip">';
            html += '<label style="font-size:12px;margin-right:8px;" title="8271: the Model B\'s own controller at $FE80 (DFS 0.90/1.20, Watford/Solidisk 8271 ROMs). 1770: WD1770 behind a drive-control latch - double density and ADFS capable (DFS 2.2x, DDFS, ADFS ROMs).">Chip: <select class="form-control input-sm" data-field="if-fdc-chip" onchange="$(this).closest(\'[data-section=fdc-chip]\').find(\'[data-field=if-fdc-board]\').prop(\'disabled\', this.value !== \'1770\')">' +
                    '<option value="8271"' + (fdcChip === '8271' ? ' selected' : '') + '>Intel 8271 ($FE80)</option>' +
                    '<option value="1770"' + (fdcChip === '1770' ? ' selected' : '') + '>WD1770</option></select></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="1770 only. Acorn: the Model B 1770 upgrade board - latch $FE80, chip $FE84. Master: the Master 128 on-board controller - latch $FE24, chip $FE28 (the MOS DFS/ADFS banks are preset). Auto follows Master mode.">Board: <select class="form-control input-sm" data-field="if-fdc-board"' + (fdcChip === '1770' ? '' : ' disabled') + '>' +
                    '<option value="auto"' + (fdcBoard === 'auto' ? ' selected' : '') + '>Auto (Master mode decides)</option>' +
                    '<option value="acorn"' + (fdcBoard === 'acorn' ? ' selected' : '') + '>Acorn 1770 board ($FE80/$FE84)</option>' +
                    '<option value="master"' + (fdcBoard === 'master' ? ' selected' : '') + '>Master 128 ($FE24/$FE28)</option>' +
                    '<option value="watford"' + (fdcBoard === 'watford' ? ' selected' : '') + '>Watford 1770 board ($FE80/$FE84)</option></select></label>';
            html += '</div>';
        }

        // BBC hard disc interface: which controller the ROM sees, and the PSRAM block cache size.
        if (iface.name === 'BBC-SCSI') {
            var scsiCache = (iface.cache >= 64 && iface.cache <= 512) ? iface.cache : 128;
            var scsiChip  = (iface.chip === 'ide') ? 'ide' : 'scsi';
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="scsi-cache">';
            html += '<label style="font-size:12px;margin-right:8px;" title="SCSI: the Acorn SCSI host adapter at $FC40-$FC43 - ADFS 1.30/1.50 and the Acorn Winchester utilities (SuperForm, HDINIT). IDE: the 8-bit IDE / CompactFlash interface at $FC40-$FC47 (J.G. Harston, RetroClinic) - ADFS 1.33/1.53 IDE and JGH\'s HDInit; drives :0,:1 on IDE device 0, :2,:3 on device 1. The images are the same either way.">Controller: <select class="form-control input-sm" data-field="if-scsi-chip">' +
                    '<option value="scsi"' + (scsiChip === 'scsi' ? ' selected' : '') + '>Acorn SCSI ($FC40-$FC43)</option>' +
                    '<option value="ide"' + (scsiChip === 'ide' ? ' selected' : '') + '>8-bit IDE / CF ($FC40-$FC47)</option></select></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="Write-back block cache in PSRAM, 64-512 KB. It is allocated last, from what the other interfaces leave (the cassette deck alone takes 2.6 MB); the console reports the PSRAM arena at boot.">Cache (KB): <input type="text" class="form-control input-sm" data-field="if-scsi-cache" value="' + scsiCache + '" style="width:60px;"></label>';
            html += '<span class="text-muted" style="font-size:11px;">images: raw 256-byte sectors (scsi0.dat, NNMbHDD.adl); optional .dsc beside each; "readonly": 1 in the config protects a drive</span>';
            html += '</div>';
        }

        // BBC RS423: baud pacing.
        if (iface.name === 'BBC-RS423') {
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="rs423-opts">';
            html += '<label style="font-size:12px;margin-right:8px;" title="Deliver and accept bytes at the selected baud rate (10 bit-times per byte) - period file-transfer software times its protocol on the line. Off = as fast as the ACIA is read."><input type="checkbox" data-field="if-rs423-pace"' + (iface.pace === 0 ? '' : ' checked') + '> pace bytes to the baud rate</label>';
            html += '<span class="text-muted" style="font-size:11px;">*FX 8,7 *FX 7,7 = 19200 baud; *FX 3,1 sends output here, *FX 2,1 takes input from here</span>';
            html += '</div>';
        }

        // BBC printer: job idle time, form-feed split, optional network forward.
        if (iface.name === 'BBC-PRN') {
            var prnIdle = (iface.idle >= 1 && iface.idle <= 120) ? iface.idle : 3;
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="prn-opts">';
            html += '<label style="font-size:12px;margin-right:8px;" title="Seconds without a byte from the BBC that end the print job (the file is closed and, when a forward is set, sent).">Job ends after (s): <input type="text" class="form-control input-sm" data-field="if-prn-idle" value="' + prnIdle + '" style="width:50px;"></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="A form feed (CHR$12) also ends the job - one file per page for software that ejects pages."><input type="checkbox" data-field="if-prn-splitff"' + (iface.splitff == 1 ? ' checked' : '') + '> split at form feed</label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="Optional: a network printer\'s raw / JetDirect port, e.g. raw://192.168.1.50:9100 - each finished job is streamed there as well as kept on the card. Leave empty to keep jobs on the card only.">Forward to: <input type="text" class="form-control input-sm" data-field="if-prn-forward" value="' + (iface.forward || '') + '" placeholder="raw://192.168.1.50:9100" style="width:200px;"></label>';
            html += '</div>';
        }

        // BBC JIM paged RAM: size and the optional byte-mode window.
        if (iface.name === 'BBC-JIMRAM') {
            var jimSize = (iface.size >= 64 && iface.size <= 2048) ? iface.size : 512;
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="jim-size">';
            html += '<label style="font-size:12px;margin-right:8px;" title="PSRAM taken from the arena at boot, 64-2048 KB. The Winchester cache is allocated after it, from what is left.">Size (KB): <input type="text" class="form-control input-sm" data-field="if-jim-size" value="' + jimSize + '" style="width:70px;"></label>';
            html += '<label style="font-size:12px;margin-right:8px;" title="Also decode $FC00-$FC02 (24-bit byte address) and $FC03 (the byte, stepping on after each access). Off by default: $FC00-$FC03 is the test-hardware allocation other boards use."><input type="checkbox" data-field="if-jim-bytemode"' + (iface.bytemode == 1 ? ' checked' : '') + '> byte mode at $FC00-$FC03</label>';
            html += '<span class="text-muted" style="font-size:11px;">page registers $FCFD/$FCFE, window $FD00-$FDFF</span>';
            html += '</div>';
        }

        // Base I/O Port relocation — only for cards whose ports can be moved. Defaults to the card's
        // authentic base; changing it relocates the whole register block on a custom/experimenter board.
        var reloc = getRelocation(iface.name);
        if (reloc) {
            var curBase = ifaceBasePort(iface, reloc);
            var spanNote = 'default ' + toHex(reloc.base, 2) + ', ' + reloc.size + ' port' + (reloc.size > 1 ? 's' : '');
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="iobase">';
            html += '<label style="font-size:12px;margin-right:8px;" title="Relocate this card\'s I/O ports. The firmware installs the card at base .. base+' + (reloc.size - 1) + '. Leave at the default for authentic behaviour.">Base I/O Port: <input type="text" class="form-control input-sm cfg-hex-input" data-field="if-iobase" value="' + toHex(curBase, 2) + '" style="width:70px;" title="Base I/O port for this card (' + spanNote + ')"></label>';
            html += '<span class="text-muted" style="font-size:11px;">' + spanNote + '</span>';
            html += '</div>';
        }

        // Base Memory Address relocation — for memory-mapped cards (e.g. the CMT cassette 8255). Same idea as the
        // I/O base above, but a Z80 MEMORY address; the firmware overlays the 512-byte block containing it, so an
        // experimenter can place the deck wherever their monitor ROM expects it.
        var memReloc = getMemRelocation(iface.name, drvName);
        if (memReloc) {
            var curMemBase = ifaceBaseAddr(iface, memReloc);
            var memNote = 'default ' + toHex(memReloc.base, 4) + ', 512-byte block';
            html += '<div class="form-inline" style="margin-bottom:8px;" data-section="membase">';
            html += '<label style="font-size:12px;margin-right:8px;" title="Relocate this memory-mapped card. The firmware overlays the 512-byte block containing this address. Leave at the default for authentic behaviour.">Base Memory Address: <input type="text" class="form-control input-sm cfg-hex-input" data-field="if-membase" value="' + toHex(curMemBase, 4) + '" style="width:70px;" title="Base memory address for this card (' + memNote + ')"></label>';
            html += '<span class="text-muted" style="font-size:11px;">' + memNote + '</span>';
            html += '</div>';
        }

        // ROMs - shown only where the interface can take one (maxRom > 0), or where a legacy
        // config already carries entries (those must remain visible and editable).  Interfaces
        // like the PCW's PRINTER/MEMORY never use ROMs, and an empty section with a disabled
        // Add button only confuses.
        var ifRomLimits = getIfRomLimits(iface.name);
        if (ifRomLimits.maxRom > 0 || (iface.rom && iface.rom.length > 0)) {
            html += '<div data-section="roms" style="margin-top:6px;"><b style="font-size:11px;">ROM Files</b>';
            if (iface.rom && iface.rom.length > 0) {
                for (var r = 0; r < iface.rom.length; r++) {
                    html += renderRomEntry(iface.rom[r], r, ifRomLimits.noLoadAddr);
                }
            }
            html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-rom" style="margin-top:4px;" title="Add a ROM file entry"><i class="fa fa-plus"></i> Add ROM</button>';
            html += '</div>';
        }

        // Address Map — for memory-relocatable cards the single "Base Memory Address" field above owns the addrMap,
        // so the raw table is suppressed to avoid two editors writing the same entry.
        if (iface.addrmap && !memReloc) {
            html += renderAddrMapTable(iface.addrmap);
        }

        // I/O Map — for relocatable cards the single "Base I/O Port" field above owns the ioMap, so the
        // raw table is suppressed to avoid two editors writing the same entry.
        if (iface.iomap && !reloc) {
            html += renderIOMapTable(iface.iomap);
        }

        // Params section - suppressed entirely for noParams interfaces (PCW PRINTER/MEMORY have no
        // parameters; showing an empty block was confusing).  Legacy stale param entries drop off
        // on the next save since the hidden section contributes nothing to collect.
        if (!ifRomLimits.noParams) {
            // Tape decks render the FULL 6-slot carousel even when the stored config has fewer
            // entries (configs saved by older filepacks carried a single slot).
            if (iface.name === 'CMT-UEF' || iface.name === 'CMT-ACI' || iface.name === 'CMT') {
                iface.param = iface.param || [];
                while (iface.param.length < 6) iface.param.push({ enable: 1, file: '' });
            }
            // The BBC floppy renders its four fixed slots (two drives x two sides) whatever was stored.
            if (iface.name === 'BBC-FDC') {
                iface.param = iface.param || [];
                while (iface.param.length < 4) iface.param.push({ enable: 1, file: '' });
            }
            html += renderParamSection(iface.param, iface.name, drvName);
        }

        html += '</div></div></div>';
        return html;
    }

    function collectInterface($ifPanel) {
        var iface = {
            name:   $ifPanel.find('[data-field="if-name"]').first().val(),
            type:   $ifPanel.find('[data-field="if-type"]').first().val(),
            enable: $ifPanel.find('[data-field="if-enable"]').first().is(':checked') ? 1 : 0
        };
        // BBC Econet options.
        if (iface.name === 'BBC-NET') {
            var $st = $ifPanel.find('[data-field="if-net-station"]').first();
            if ($st.length) {
                iface.station = parseInt($st.val(), 10) || 0;
                iface.net = parseInt($ifPanel.find('[data-field="if-net-net"]').first().val(), 10) || 0;
                var srv = ($ifPanel.find('[data-field="if-net-server"]').first().val() || '').trim();
                if (srv) iface.server = srv; else delete iface.server;
                iface.serverstation = parseInt($ifPanel.find('[data-field="if-net-serverstation"]').first().val(), 10) || 254;
                iface.aunport = parseInt($ifPanel.find('[data-field="if-net-aunport"]').first().val(), 10) || 32768;
            }
        }
        // Apple I ACI leader (seconds).
        if (iface.name === 'CMT-ACI') {
            var $ldr = $ifPanel.find('[data-field="if-aci-leader"]').first();
            if ($ldr.length) {
                var ldr = parseFloat($ldr.val());
                iface.leader = (ldr >= 0.1 && ldr <= 30) ? ldr : 1.0;
            }
        }
        // BBC floppy controller chip/board (board stored only when explicit; "auto" follows Master mode).
        if (iface.name === 'BBC-FDC') {
            var $chip = $ifPanel.find('[data-field="if-fdc-chip"]').first();
            var $brd  = $ifPanel.find('[data-field="if-fdc-board"]').first();
            if ($chip.length) iface.chip = $chip.val();
            if ($brd.length && $brd.val() !== 'auto') iface.board = $brd.val();
        }
        // BBC RS423: pacing.
        if (iface.name === 'BBC-RS423') {
            var $rsp = $ifPanel.find('[data-field="if-rs423-pace"]').first();
            if ($rsp.length) iface.pace = $rsp.is(':checked') ? 1 : 0;
        }
        // BBC printer: idle time, form-feed split, forward.
        if (iface.name === 'BBC-PRN') {
            var $pid = $ifPanel.find('[data-field="if-prn-idle"]').first();
            if ($pid.length) { var ps = parseInt($pid.val(), 10); iface.idle = (ps >= 1 && ps <= 120) ? ps : 3; }
            var $pff = $ifPanel.find('[data-field="if-prn-splitff"]').first();
            if ($pff.length) iface.splitff = $pff.is(':checked') ? 1 : 0;
            var $pfw = $ifPanel.find('[data-field="if-prn-forward"]').first();
            if ($pfw.length) iface.forward = ($pfw.val() || '').trim();
        }
        // BBC JIM paged RAM: size and byte mode.
        if (iface.name === 'BBC-JIMRAM') {
            var $jsz = $ifPanel.find('[data-field="if-jim-size"]').first();
            if ($jsz.length) {
                var jkb = parseInt($jsz.val(), 10);
                iface.size = (jkb >= 64 && jkb <= 2048) ? jkb : 512;
            }
            var $jbm = $ifPanel.find('[data-field="if-jim-bytemode"]').first();
            if ($jbm.length) iface.bytemode = $jbm.is(':checked') ? 1 : 0;
        }
        // BBC hard disc interface: controller and cache size.
        if (iface.name === 'BBC-SCSI') {
            var $hdChip = $ifPanel.find('[data-field="if-scsi-chip"]').first();
            if ($hdChip.length) iface.chip = ($hdChip.val() === 'ide') ? 'ide' : 'scsi';
            var $cch = $ifPanel.find('[data-field="if-scsi-cache"]').first();
            if ($cch.length) {
                var kb = parseInt($cch.val(), 10);
                iface.cache = (kb >= 64 && kb <= 512) ? kb : 128;
            }
        }

        // Collect ROMs
        var $romPanels = $ifPanel.find('[data-rom-idx]');
        if ($romPanels.length > 0) {
            iface.rom = [];
            var ifLimitsForRom = getIfRomLimits(iface.name);
            $romPanels.each(function() {
                var $romPanel = $(this);
                var la = collectLoadAddrs($romPanel);
                // Interfaces with noLoadAddr hide the loadaddr UI; emit a default
                // disabled entry so the config parser stores the ROM file to flash.
                if (la.length === 0 && ifLimitsForRom.noLoadAddr) {
                    la = [{ enable: 0, position: 0, addr: 0, bank: 0, size: 0, tcycwait: 0, tcycsync: 0 }];
                }
                var rom = {
                    file:   $romPanel.find('[data-field="rom-file"]').val(),
                    enable: $romPanel.find('[data-field="rom-enable"]').is(':checked') ? 1 : 0,
                    loadaddr: la
                };
                iface.rom.push(rom);
            });
        }

        // Collect addrmap
        var addrmap = collectAddrMap($ifPanel);
        if (addrmap.length > 0) iface.addrmap = addrmap;

        // Collect iomap
        var iomap = collectIOMap($ifPanel);
        if (iomap.length > 0) iface.iomap = iomap;

        // Base I/O Port relocation — for relocatable cards the single base field owns the ioMap entry.
        // Emit one entry (camelCase srcAddr/dstAddr, matching the firmware parser) only when the base
        // differs from the card default; at the default we leave no ioMap so the driver uses its default.
        var reloc = getRelocation(iface.name);
        if (reloc) {
            var $base = $ifPanel.find('[data-field="if-iobase"]').first();
            if ($base.length) {
                var baseVal = parseAddr($base.val()) & 0xFF;
                if (baseVal !== reloc.base) {
                    // Lowercase keys — both firmware config passes (runtime driver setup and
                    // store/validate) read srcaddr/dstaddr, consistent with the rest of the schema.
                    iface.iomap = [{ enable: 1, srcaddr: reloc.base, "16bit": 0, size: reloc.size, dstaddr: baseVal }];
                } else {
                    delete iface.iomap;
                }
            }
        }

        // Base Memory Address relocation — for memory-mapped cards (CMT) the single base field owns the addrMap
        // entry. Emit one entry only when the base differs from the card default; at the default leave no addrMap.
        var drvNameForIf = $ifPanel.closest('[data-driver-idx]').find('[data-field="drv-name"]').first().val();
        var memReloc = getMemRelocation(iface.name, drvNameForIf);
        if (memReloc) {
            var $mbase = $ifPanel.find('[data-field="if-membase"]').first();
            if ($mbase.length) {
                var mbaseVal = parseAddr($mbase.val()) & 0xFFFF;
                if (mbaseVal !== memReloc.base) {
                    iface.addrmap = [{ enable: 1, srcaddr: memReloc.base, size: memReloc.size, dstaddr: mbaseVal }];
                } else {
                    delete iface.addrmap;
                }
            }
        }

        // Collect params
        var params = collectParam($ifPanel);
        if (params.length > 0) iface.param = params;

        return iface;
    }

    // -----------------------------------------------------------------------
    //  Drivers Section Renderer
    // -----------------------------------------------------------------------

    function renderDriversSection(containerId, driversArr) {
        var id = uid('drv');
        // cfg-devpanel frees this panel body from sb-admin.css's .panel-body overflow so the
        // Add Driver menu can hang outside it, the same as the Devices/Connections panels.
        var html = '<div class="cfg-section cfg-devpanel">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-plug"></i> Drivers <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body" data-section="drivers">';

        if (driversArr && driversArr.length > 0) {
            for (var d = 0; d < driversArr.length; d++) {
                html += renderDriver(driversArr[d], d);
            }
        } else {
            html += '<p class="text-muted cfg-no-drivers" style="font-size:12px;">No drivers configured. Select a Persona first, then customise here.</p>';
        }

        // Add Driver is a dropdown of the machine drivers this firmware carries, matching the
        // Devices panel: you pick the machine from the menu and it arrives named, rather than
        // getting a blank row you then have to identify. knownDrivers is already narrowed to
        // the host series by renderConfig(), so the menu never offers a driver this build
        // cannot load.
        html += '<div class="btn-group cfg-btn-add" style="margin-top:8px;">';
        html += '<button type="button" class="btn btn-success btn-xs dropdown-toggle" data-toggle="dropdown">';
        html += '<i class="fa fa-plus"></i> Add Driver <span class="caret"></span></button>';
        html += '<ul class="dropdown-menu" role="menu">';
        for (var kd = 0; kd < knownDrivers.length; kd++) {
            html += catMenuItem(driverCatalogue, knownDrivers[kd], 'add-driver', 'data-drvname');
        }
        if (knownDrivers.length === 0)
            html += '<li><a href="#" class="text-muted">This firmware has no machine drivers built in</a></li>';
        html += '</ul></div>';
        html += '</div></div></div></div>';

        var $container = $('#' + containerId);
        $container.off();  // Remove all previously delegated handlers to prevent duplicates on re-render.
        $container.html(html);

        // Bind add-driver handler
        $container.on('click', '[data-action="add-driver"]', function(e) {
            e.preventDefault();   // NB: not `return false` - that would stop the click reaching
                                  // Bootstrap's document handler, leaving the menu stuck open.
            var $section = $(this).closest('[data-section="drivers"]');
            var idx      = $section.find('[data-driver-idx]').length;
            var name     = $(this).data('drvname') || '';
            if (!name) return;
            // A driver is added because that hardware is in the machine, so PHYSICAL and
            // enabled is the case that needs no further clicks; VIRTUAL is the deliberate
            // choice and stays one dropdown away.
            var $group = $(this).closest('.btn-group');
            $section.find('.cfg-no-drivers').remove();   // drop the "none configured" note
            $(renderDriver({ name: name, enable: 1, type: "PHYSICAL", "if": [] }, idx)).insertBefore($group);
        });

        // Bind remove-driver handler
        $container.on('click', '[data-action="remove-driver"]', function(e) {
            e.stopPropagation();
            var $drv = $(this).closest('[data-driver-idx]');
            var name = $drv.find('[data-field="drv-name"]').val() || 'this driver';
            modalConfirm('Remove driver "' + name + '" and all its interfaces?', function() {
                $drv.remove();
            });
        });

        // Bind add/remove/browse for driver-level ROM entries.
        $container.on('click', '[data-action="add-drv-rom"]', function() {
            var $tbody = $(this).closest('[data-section="drv-roms"]').find('table[data-section="drv-rom"] tbody');
            $tbody.append(renderDrvRomRow({ enable: 0, file: '' }));
        });
        $container.on('click', '[data-action="remove-drv-rom"]', function() {
            var row = $(this).closest('tr');
            modalConfirm('Remove this system ROM entry?', function() {
                row.remove();
            });
        });
        $container.on('click', '[data-action="browse-drv-rom"]', function() {
            var $input = $(this).closest('td').find('[data-field="file"]');
            openFileBrowser($input);
        });
        // Sideways socket rows: browse targets the row's file field; ticking RAM greys it out
        // (a RAM socket has no image - the firmware ignores the file when ram is set anyway).
        $container.on('click', '[data-action="browse-skt-rom"]', function() {
            var $input = $(this).closest('tr').find('[data-field="skt-file"]');
            openFileBrowser($input);
        });
        // Master mode has its own socket set: the tick shows the Master table and hides the Model B
        // one (both stay in the form and both are saved), so flipping modes keeps every ROM.
        $container.on('change', '[data-field="drv-mastermode"]', function() {
            var on = $(this).is(':checked');
            var $card = $(this).closest('[data-driver-idx]');
            $card.find('[data-section="drv-sockets"][data-sockset="b"]').toggle(!on);
            $card.find('[data-section="drv-sockets"][data-sockset="master"]').toggle(on);
        });

        $container.on('change', '[data-field="skt-ram"]', function() {
            var $tr = $(this).closest('tr');
            var isRam = $(this).is(':checked');
            $tr.find('[data-field="skt-file"]').prop('disabled', isRam);
            $tr.find('[data-field="skt-fileoffset"]').prop('disabled', isRam);
            $tr.find('[data-action="browse-skt-rom"]').prop('disabled', isRam);   // RAM socket: no file to pick.
            $tr.find('[data-field="skt-persist"]').prop('disabled', !isRam);      // Save applies to RAM sockets.
        });

        // Bind remove-interface handler
        $container.on('click', '[data-action="remove-interface"]', function(e) {
            e.stopPropagation();
            var $iface = $(this).closest('[data-if-idx]');
            var ifName = $iface.find('[data-field="if-name"]').first().val() || 'this interface';
            modalConfirm('Remove interface "' + ifName + '"?', function() {
                $iface.remove();
            });
        });

        // Canonical RFS ROM/bank layout, pre-populated when an RFS interface is added.
        // RFS has a lot of fields to configure by hand, so we fill in the known-good
        // defaults: the MROM plus three USER_ROM banks (32/40/48/56), each a full 512K
        // bank load. The machine token (e.g. MZ800, MZ700) is substituted into the ROM
        // directory and filename so every driver gets its matching image paths.
        function rfsDefaultInterface(machine) {
            var m = machine || 'MZ800';
            function rom(prefix, bank, tcycsync, tcycwait) {
                return {
                    file: 'roms/' + m + '/' + prefix + '_PICOZ80_' + m + '_256.bin',
                    enable: 1,
                    loadaddr: [{ enable: 1, position: 0, addr: 0, bank: bank, size: 524288, tcycwait: tcycwait || 0, tcycsync: tcycsync }]
                };
            }
            return {
                name: 'RFS',
                type: 'VIRTUAL',
                enable: 1,
                rom: [
                    // MROM (monitor) is a real ROM with a natural wait state on hardware -> tSync on, tWait 1.
                    // The User ROMs hold no timing-critical code -> tSync off, tWait 0 (free-running for speed).
                    rom('MROM',         32, 1, 1),
                    rom('USER_ROM',     40, 0, 0),
                    rom('USER_ROM_II',  48, 0, 0),
                    rom('USER_ROM_III', 56, 0, 0)
                ],
                param: [{ enable: 1, file: 'roms/SHARP_MZ80A_RFS_CPM_IMAGE_1.img' }]
            };
        }

        // TZFS default layout. TZFS boots the machine monitor (1Z-013A on the MZ-700) at 0x0000, which enters TZFS at
        // 0xE800. The TZFS core (tzfs_PICOZ80_<machine>.rom) is sliced across tranZPUter RAM banks 0/1/2/3 exactly as the
        // real tranZPUter / FusionX loadTZFS() does — the firmware's TZFS memory-mode banking then pages those banks into
        // the F000 window. The build produces a per-machine picoZ80 ROM so the user just copies it, no renaming needed.
        function tzfsDefaultInterface(machine) {
            var m = machine || 'MZ700';
            return {
                name: 'TZFS',
                type: 'VIRTUAL',
                enable: 1,
                rom: [
                    {
                        file: 'roms/' + m + '/monitor_1z-013a.rom',
                        enable: 1,
                        loadaddr: [{ enable: 1, position: 0x0000, addr: 0x0000, bank: 0, size: 0x1000, tcycwait: 0, tcycsync: 1 }]
                    },
                    {
                        file: 'roms/' + m + '/tzfs_PICOZ80_' + m + '.rom',
                        enable: 1,
                        loadaddr: [
                            { enable: 1, position: 0x0000, addr: 0xE800, bank: 0, size: 0x1800, tcycwait: 0, tcycsync: 1 },
                            { enable: 1, position: 0x1800, addr: 0xF000, bank: 1, size: 0x1000, tcycwait: 0, tcycsync: 1 },
                            { enable: 1, position: 0x2800, addr: 0xF000, bank: 2, size: 0x1000, tcycwait: 0, tcycsync: 1 },
                            { enable: 1, position: 0x3800, addr: 0x1200, bank: 3, size: 0xBE00, tcycwait: 0, tcycsync: 1 },
                            // tcycwait 1: this slice holds the QD (Quick Disk) engine, whose SIO protocol needs
                            // authentic real-Z80-with-wait-state pacing against a physical drive. The CMT timing
                            // loops (bank 2 slice) and DASM/ASM (0x1200 slice) stay at zero-wait - calibrated there.
                            { enable: 1, position: 0xF600, addr: 0xF000, bank: 3, size: 0x1000, tcycwait: 1, tcycsync: 1 }
                        ]
                    }
                ],
                param: [{ enable: 1, file: '' }]
            };
        }

        // CMT (virtual cassette deck) default. No ROM - the `param` list is the ordered tape queue of MZF files,
        // fed one-by-one onto the cassette read-data line on motor-enable (and the write line is captured to record).
        // Start with two empty slots the user fills via Browse; add more for a multi-program tape.
        function cmtDefaultInterface() {
            return {
                name: 'CMT',
                type: 'VIRTUAL',
                enable: 0,
                rom: [],
                param: [
                    { enable: 1, file: '' },
                    { enable: 1, file: '' }
                ]
            };
        }

        // Bind add-interface handler: creates a new interface with ROM/param sections
        // pre-populated based on the interface's known ROM constraints.
        $container.on('click', '[data-action="add-interface"]', function(e) {
            e.preventDefault();
            var $controls = $(this).closest('.cfg-add-if-controls');
            var $ifSection = $controls.closest('[data-section="interfaces"]');
            var ifName = $(this).data('ifname') || '';
            if (!ifName) return;   // the "no interfaces" placeholder entry
            var nextIdx = $ifSection.find('[data-if-idx]').length;
            var drvName = $controls.closest('[data-driver-idx]').find('[data-field="drv-name"]').first().val();
            var newIface;
            if (ifName === 'RFS') {
                // RFS gets its full machine-specific default layout so the average
                // user doesn't have to hand-enter four ROMs, banks and load addresses.
                newIface = rfsDefaultInterface(drvName);
            } else if (ifName === 'TZFS') {
                // TZFS gets its monitor + multi-bank tzfs.rom slice layout pre-populated.
                newIface = tzfsDefaultInterface(drvName);
            } else if (ifName === 'CMT') {
                // CMT (virtual cassette deck): no ROM; the param list is the ordered MZF tape queue.
                newIface = cmtDefaultInterface();
            } else if (ifName === 'BBC-NET') {
                // BBC virtual Econet: no ROM, no params - station/fileserver options on the panel.
                newIface = { name: 'BBC-NET', type: 'VIRTUAL', enable: 0, rom: [], param: [], station: 0, net: 0, serverstation: 254, aunport: 32768 };
            } else if (ifName === 'BBC-FDC') {
                // BBC virtual 8271: no ROM; two drive-image parameters.
                newIface = { name: 'BBC-FDC', type: 'VIRTUAL', enable: 0, rom: [],
                             param: [ { enable: 1, file: '' }, { enable: 1, file: '' },
                                      { enable: 1, file: '' }, { enable: 1, file: '' } ] };
            } else if (ifName === 'BBC-SCSI') {
                // BBC virtual SCSI host adapter: no ROM; four hard disc image slots (ADFS :0-:3), cache in KB.
                newIface = { name: 'BBC-SCSI', type: 'VIRTUAL', enable: 0, rom: [], cache: 128, chip: 'scsi',
                             param: [ { enable: 1, file: '', readonly: 0 }, { enable: 0, file: '', readonly: 0 },
                                      { enable: 0, file: '', readonly: 0 }, { enable: 0, file: '', readonly: 0 } ] };
            } else if (ifName === 'BBC-RS423') {
                // BBC virtual RS423: no ROM; the transport and the pacing switch.
                newIface = { name: 'BBC-RS423', type: 'VIRTUAL', enable: 0, rom: [], pace: 1,
                             param: [ { enable: 1, file: 'usb' } ] };
            } else if (ifName === 'BBC-TTX') {
                // BBC virtual teletext adapter: no ROM (the Teletext ROM goes in a sideways socket); four channel sources.
                newIface = { name: 'BBC-TTX', type: 'VIRTUAL', enable: 0, rom: [],
                             param: [ { enable: 1, file: '' }, { enable: 1, file: '' },
                                      { enable: 1, file: '' }, { enable: 1, file: '' } ] };
            } else if (ifName === 'BBC-PRN') {
                // BBC virtual printer: no ROM; the spool folder, idle time, split and forward.
                newIface = { name: 'BBC-PRN', type: 'VIRTUAL', enable: 0, rom: [], idle: 3, splitff: 0, forward: '',
                             param: [ { enable: 1, file: 'prn/BBC' } ] };
            } else if (ifName === 'BBC-JIMRAM') {
                // BBC JIM paged RAM: no ROM; size in KB, optional init image, byte mode off.
                newIface = { name: 'BBC-JIMRAM', type: 'VIRTUAL', enable: 0, rom: [], size: 512, bytemode: 0,
                             param: [ { enable: 1, file: '' } ] };
            } else if (ifName === 'BBC-MMC') {
                // BBC virtual MMFS card: no ROM; one parameter, the image folder (MMFS2 + MMFS) or an MMB.
                newIface = { name: 'BBC-MMC', type: 'VIRTUAL', enable: 0, rom: [],
                             param: [ { enable: 1, file: 'mmfs' } ] };
            } else if (ifName === 'CMT-ACI') {
                // Apple I ACI cassette: one ROM (the card's PROM, fixed at $C100); a 6-slot carousel.
                newIface = { name: 'CMT-ACI', type: 'VIRTUAL', enable: 0, leader: 1.0,
                             rom: [ { file: 'roms/apple1/wozaci.rom', enable: 1,
                                      loadaddr: [ { enable: 0, position: 0, addr: 0, bank: 0, size: 0, tcycwait: 0, tcycsync: 0 } ] } ],
                             param: [ { enable: 1, file: '' }, { enable: 1, file: '' },
                                      { enable: 1, file: '' }, { enable: 1, file: '' },
                                      { enable: 1, file: '' }, { enable: 1, file: '' } ] };
            } else if (ifName === 'CMT-UEF') {
                // BBC UEF cassette deck: no ROM; the param list is the 6-slot tape carousel.
                newIface = { name: 'CMT-UEF', type: 'VIRTUAL', enable: 0, rom: [],
                             param: [ { enable: 1, file: '' }, { enable: 1, file: '' },
                                      { enable: 1, file: '' }, { enable: 1, file: '' },
                                      { enable: 1, file: '' }, { enable: 1, file: '' } ] };
            } else {
                var limits = getIfRomLimits(ifName, drvName);
                // Build initial ROM entries based on minRom for this interface.
                var roms = [];
                for (var ri = 0; ri < limits.minRom; ri++) {
                    roms.push({ file: '', enable: 0, loadaddr: [{ enable: 0, position: 0, addr: 0, bank: 0, size: 0, tcycwait: 0, tcycsync: 0 }] });
                }
                newIface = {
                    name: ifName,
                    type: 'VIRTUAL',
                    enable: 0,
                    rom: roms,
                    param: [{ file: '', enable: 1 }]
                };
            }
            var html = renderInterface(newIface, nextIdx, drvName);
            var $newIf = $(html).insertBefore($controls);
            updateAddRomBtn($newIf);
        });

        // Helper: update Add ROM button state based on current count vs maxRom.
        function updateAddRomBtn($ifPanel) {
            var ifName = $ifPanel.find('[data-field="if-name"]').first().val() || '';
            var drvName = $ifPanel.closest('[data-driver-idx]').find('[data-field="drv-name"]').first().val();
            var limits = getIfRomLimits(ifName, drvName);
            var $romsSection = $ifPanel.find('[data-section="roms"]');
            var $btn = $romsSection.find('[data-action="add-rom"]');
            var currentCount = $romsSection.find('[data-rom-idx]').length;
            if (currentCount >= limits.maxRom) {
                $btn.prop('disabled', true).attr('title', 'Maximum ' + limits.maxRom + ' ROM(s) for ' + ifName);
            } else {
                $btn.prop('disabled', false).attr('title', 'Add a ROM file entry');
            }
        }

        // Bind add-rom handler: adds a new ROM file entry, enforcing per-interface maxRom limit.
        $container.on('click', '[data-action="add-rom"]', function() {
            var $ifPanel = $(this).closest('[data-if-idx]');
            var ifName = $ifPanel.find('[data-field="if-name"]').first().val() || '';
            var drvName = $ifPanel.closest('[data-driver-idx]').find('[data-field="drv-name"]').first().val();
            var limits = getIfRomLimits(ifName, drvName);
            var $romsSection = $(this).closest('[data-section="roms"]');
            var currentCount = $romsSection.find('[data-rom-idx]').length;
            if (currentCount >= limits.maxRom) return;  // button should be disabled, but guard anyway
            var newRom = { file: '', enable: 0, loadaddr: [{ enable: 0, position: 0, addr: 0, bank: 0, size: 0, tcycwait: 0, tcycsync: 0 }] };
            $(renderRomEntry(newRom, currentCount, limits.noLoadAddr)).insertBefore($(this));
            updateAddRomBtn($ifPanel);
        });

        // Bind remove-rom handler.
        $container.on('click', '[data-action="remove-rom"]', function(e) {
            e.stopPropagation();
            var $ifPanel = $(this).closest('[data-if-idx]');
            var $romEntry = $(this).closest('[data-rom-idx]');
            modalConfirm('Remove this ROM entry?', function() {
                $romEntry.remove();
                updateAddRomBtn($ifPanel);
            });
        });

        // Bind add-loadaddr handler
        $container.on('click', '[data-action="add-loadaddr"]', function() {
            var $tbody = $(this).prev('table').find('tbody');
            var html = '<tr>';
            html += '<td><input type="checkbox" data-field="enable" title="Enable this load address entry"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="position" value="0x0000" style="width:70px;" title="Byte offset within ROM file"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="addr" value="0x0000" style="width:70px;" title="Target Z80 memory address"></td>';
            html += '<td><input type="number" data-field="bank" min="0" max="63" value="0" style="width:50px;" title="Virtual PSRAM 64K bank (0-63)"></td>';
            html += '<td><input type="text" class="cfg-hex-input" data-field="size" value="0x0000" style="width:70px;" title="Number of bytes to load"></td>';
            html += '<td><input type="number" data-field="tcycwait" min="0" max="255" value="0" style="width:45px;" title="T-cycle wait states per access"></td>';
            html += '<td><input type="number" data-field="tcycsync" min="0" max="255" value="0" style="width:45px;" title="T-cycle sync delay per access"></td>';
            html += '<td><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-row" title="Remove this load address"><i class="fa fa-times"></i></button></td>';
            html += '</tr>';
            $tbody.append(html);
        });

        // Bind add-param handler
        $container.on('click', '[data-action="add-param"]', function() {
            var $tbody = $(this).closest('[data-section="params-wrapper"]').find('table[data-section="param"] tbody');
            // Default new parameters to enabled — the firmware skips disabled params, so a user
            // who adds e.g. a disk image for drive 2-4 expects it to be active. Empty-value params
            // are still skipped by the firmware, so an enabled-but-blank row is harmless.
            $tbody.append(renderParamRow({ file: '', enable: 1 }));
        });

        // When the param type dropdown changes, swap the value editor.
        $container.on('change', '[data-field="param-type"]', function() {
            var newType = $(this).val();
            var $cell = $(this).closest('tr').find('.cfg-param-value-cell');
            var pt = paramTypes[newType];
            if (pt) {
                $cell.html(pt.renderValue(''));
            }
            $(this).closest('tr').attr('data-param-type', newType);
        });

        // Bind generic remove-row inside drivers
        $container.on('click', '.cfg-if-panel [data-action="remove-row"]', function() {
            var row = $(this).closest('tr');
            modalConfirm('Remove this row?', function() { row.remove(); });
        });

        // File browse buttons for ROM files and param (disk image) files.
        $container.on('click', '[data-action="browse-file-rom"]', function(e) {
            e.stopPropagation();  // Don't toggle the collapse panel
            var $input = $(this).closest('.panel-heading').find('[data-field="rom-file"]');
            openFileBrowser($input);
        });
        $container.on('click', '[data-action="browse-file-param"]', function() {
            var $input = $(this).closest('td').find('[data-field="param-value"]');
            openFileBrowser($input);
        });

        // Toggle chevron icons on collapse show/hide
        $container.on('show.bs.collapse', '.panel-collapse', function() {
            $(this).prev('.panel-heading').find('.fa-chevron-right').removeClass('fa-chevron-right').addClass('fa-chevron-down');
        });
        $container.on('hide.bs.collapse', '.panel-collapse', function() {
            $(this).prev('.panel-heading').find('.fa-chevron-down').removeClass('fa-chevron-down').addClass('fa-chevron-right');
        });

        // Set initial Add ROM button state for all existing interfaces.
        $container.find('[data-if-idx]').each(function() {
            updateAddRomBtn($(this));
        });
    }

    // Render a single driver-level ROM row (simple: enable + file, no loadaddr).
    function renderDrvRomRow(rom) {
        var chk = rom.enable ? ' checked' : '';
        // 6502: the image's load address. The row keeps the full original "loadaddr" (split images,
        // other banks, offsets) and writes it back untouched unless the address is edited.
        var la = (cpuIs6502() && rom.loadaddr && rom.loadaddr.length) ? rom.loadaddr : null;
        var html = '<tr' + (la ? ' data-loadaddr="' + encodeURIComponent(JSON.stringify(la)) + '"' : '') + '>';
        html += '<td style="width:30px;text-align:center;"><input type="checkbox" data-field="enable"' + chk + ' title="Enable this ROM to overwrite the host ROM"></td>';
        html += '<td><div class="input-group" style="width:280px;"><input type="text" data-field="file" value="' + (rom.file || '') + '" style="font-size:11px;" title="ROM image file path on the SD card">';
        html += '<span class="input-group-btn"><button type="button" class="btn btn-default btn-xs" data-action="browse-drv-rom" title="Browse SD card for ROM file" style="height:22px;padding:1px 6px;"><i class="fa fa-folder-open"></i></button></span></div></td>';
        if (cpuIs6502()) {
            var lav = la ? '0x' + (la[0].addr || 0).toString(16).toUpperCase() : '';
            html += '<td><input type="text" data-field="loadaddr" value="' + lav + '" placeholder="top" style="font-size:11px;width:70px;" title="Address the image loads at (hex, e.g. 0xE000). Empty = placed so it ends at $FFFF, where the 6502 vectors live."></td>';
        }
        html += '<td style="width:30px;"><button type="button" class="btn btn-danger btn-xs cfg-btn-remove" data-action="remove-drv-rom" title="Remove this ROM entry"><i class="fa fa-times"></i></button></td>';
        html += '</tr>';
        return html;
    }

    // Bus-engine tuning, rendered INSIDE each 6502 machine driver panel: the driver's compiled-in
    // defaults apply when a field is left empty, and a filled field becomes a JSON key in the
    // driver object which the firmware applies as an override (M6502CPU_configDriversFromJSON).
    // Machine knowledge is per-driver - a BBC Master (65C12) will need different values to a
    // Model B - so this deliberately does NOT live in the CPU section.
    function renderDriverTuning(driver) {
        function hx(v) { return (typeof v === 'number') ? '0x' + v.toString(16).toUpperCase() : ''; }
        function addrRow(label, f1, ph1, f2, ph2, help) {
            var h = '<div class="form-group" style="margin-bottom:6px;">';
            h += '<label class="col-sm-3 control-label" style="font-size:12px;">' + label + '</label>';
            h += '<div class="col-sm-2"><input type="text" class="form-control input-sm" data-field="drv-' + f1 + '" value="' + hx(driver[f1]) + '" placeholder="' + ph1 + '"></div>';
            h += '<div class="col-sm-2"><input type="text" class="form-control input-sm" data-field="drv-' + f2 + '" value="' + hx(driver[f2]) + '" placeholder="' + ph2 + '"></div>';
            h += '<span class="help-block col-sm-5" style="font-size:11px;">' + help + '</span>';
            h += '</div>';
            return h;
        }
        function triRow(label, field, help) {
            var v = (typeof driver[field] === 'boolean') ? (driver[field] ? '1' : '0') : '';
            var h = '<div class="form-group" style="margin-bottom:6px;">';
            h += '<label class="col-sm-3 control-label" style="font-size:12px;">' + label + '</label>';
            h += '<div class="col-sm-2"><select class="form-control input-sm" data-field="drv-' + field + '">';
            h += '<option value=""' + (v === '' ? ' selected' : '') + '>default</option>';
            h += '<option value="1"' + (v === '1' ? ' selected' : '') + '>on</option>';
            h += '<option value="0"' + (v === '0' ? ' selected' : '') + '>off</option>';
            h += '</select></div>';
            h += '<span class="help-block col-sm-7" style="font-size:11px;">' + help + '</span>';
            h += '</div>';
            return h;
        }
        var html = '<div data-section="drv-tuning" style="margin-bottom:10px;">';
        html += '<h5 style="font-size:13px;font-weight:bold;margin-bottom:8px;border-bottom:1px solid #eee;padding-bottom:4px;">Bus Engine Tuning <small style="font-weight:normal;">(empty = this driver\'s defaults; declaring the I/O window is what enables speculation)</small></h5>';
        html += '<form class="form-horizontal" onsubmit="return false;">';
        html += addrRow('I/O Window (lo / hi)', 'ioregionlo', 'e.g. 0xFC00', 'ioregionhi', 'e.g. 0xFF00',
                        'Where the host\'s memory-mapped registers live. The bus engine never serves, bursts or speculates into or across this window - and with no window declared it speculates nowhere (correct on any board, just slower).');
        html += addrRow('Shadow Write Window (lo / hi)', 'shadowwrlo', 'e.g. 0x0000', 'shadowwrhi', 'e.g. 0x8000',
                        'Host RAM this CPU is the only writer of: writes go through to the shadow so later reads can be served. Leave empty if anything else (DMA, a video circuit writing) can alter RAM behind the CPU\'s back.');
        html += addrRow('Paging Register / Decode Mask', 'pageregaddr', 'e.g. 0xFE30', 'pageregmask', 'e.g. 0xFFF0',
                        'A write to (address & mask) == register invalidates the paged region below. Without it, any I/O write conservatively invalidates the whole shadow.');
        html += addrRow('Paged Region (lo / hi)', 'pageregionlo', 'e.g. 0x8000', 'pageregionhi', 'e.g. 0xC000',
                        'The window the paging register banks (BBC: sideways ROM $8000-$BFFF).');
        var bs = (typeof driver.burstspec === 'number') ? String(driver.burstspec) : '';
        html += '<div class="form-group" style="margin-bottom:6px;">';
        html += '<label class="col-sm-3 control-label" style="font-size:12px;">Burst Depth</label>';
        html += '<div class="col-sm-2"><select class="form-control input-sm" data-field="drv-burstspec">';
        html += '<option value=""' + (bs === '' ? ' selected' : '') + '>default (BBC-B: 3)</option>';
        for (var b = 1; b <= 6; b++) html += '<option value="' + b + '"' + (bs === String(b) ? ' selected' : '') + '>' + b + '</option>';
        html += '</select></div>';
        html += '<span class="help-block col-sm-7" style="font-size:11px;">Speculative opcode-fetch depth in bytes. The BBC-B default 3 measured fastest (Elite, Galaxians); reduce if a disc filing system misbehaves.</span>';
        html += '</div>';
        html += triRow('Shadow Serve', 'busserve', 'Serve warm reads from the shadow while the bus still runs the identical cycle.');
        html += triRow('Bus Pipeline', 'buspipe', '1-cycle pipelined bus operations (the ladder engine). The core speed feature.');
        html += triRow('Fast Fetch', 'fastfetch', 'Opcode fetches use the fast path and the burst stream.');
        html += '</form></div>';
        return html;
    }

    // One sideways-socket table (OS socket row + sockets 0-15). set = 'b' (the Model B set:
    // "sockets"/"ossocket") or 'master' (the Master mode set: "mastersockets"/"masterossocket",
    // where banks 4-7 are the Master's fixed RAM and greyed). A BBC-B driver renders both, the
    // Master mode tick showing one and hiding the other, so flipping modes never means re-entering
    // the ROMs; the real Master (BBC-Master) has the one set.
    function renderBbcSocketTable(socketsArr, osSocket, set, visible, twoSets) {
            var skts = {};
            if (socketsArr && socketsArr.length) {
                for (var si = 0; si < socketsArr.length; si++) {
                    var so = socketsArr[si];
                    if (typeof so.socket === 'number') skts[so.socket] = so;
                }
            }
            var html = '';
            html += '<div data-section="drv-sockets" data-sockset="' + set + '" style="margin-top:22px;margin-bottom:10px;' + (visible ? '' : 'display:none;') + '">';
            var setNote = set === 'master'
                ? ' - <span style="color:#31708f;">Master mode set</span> <small style="font-weight:normal;">(used while Master mode is ticked; the Model B set is kept for when it is not. Put the MOS 3.x image in the OS Socket; banks 4-7 are the Master\'s fixed RAM)</small>'
                : (twoSets ? ' - <span style="color:#31708f;">Model B set</span> <small style="font-weight:normal;">(used while Master mode is not ticked; the Master mode set is kept separately)</small>' : '');
            html += '<h5 style="font-size:13px;font-weight:bold;margin-bottom:8px;border-bottom:1px solid #eee;padding-bottom:4px;">Sideways ROM / RAM Sockets' + setNote + ' <small style="font-weight:normal;">(an enabled socket overrides the physical bank: ROM file = virtual ROM, RAM = 16K virtual sideways RAM)</small></h5>';
            html += '<div class="table-responsive">';
            // Full-width table: the ROM Image column takes every pixel the fixed columns leave, so
            // long SD paths (roms/BBC/962/MMFS_..._v1_55_MMFS.rom) stay readable.
            html += '<table class="table table-condensed table-bordered cfg-rom-table" data-section="drv-socket" data-sockset="' + set + '" style="width:100% !important;">';
            html += '<thead><tr>';
            html += '<th style="font-size:12px;width:1%;white-space:nowrap;">Socket</th>';
            html += '<th class="cfg-enable-col" style="width:1%;" title="Enable: this socket overrides the physical bank">En</th>';
            html += '<th class="cfg-enable-col" style="width:1%;" title="Sideways RAM instead of a ROM image">RAM</th>';
            html += '<th style="font-size:12px;" title="ROM image file (16K) - ignored when RAM is ticked">ROM Image</th>';
            html += '<th style="font-size:12px;width:1%;white-space:nowrap;" title="Byte offset of this 16K bank inside a larger image (decimal or 0x hex). Lets one 128K Master MOS MegaROM file feed the OS socket and several sideways sockets: MOS 3.20 layout is +0 MOS, then 16K banks in order 9,10,11,12,13,14,15 (bank 15 = Terminal + MOS overflow, REQUIRED for Master mode boot; bank 12 = BASIC4)">Offset</th>';
            html += '<th class="cfg-enable-col" style="width:1%;" title="Type VIRTUAL: keep this bank\'s physical ROM on the bus instead of capturing it into the pico at boot (for ROM boards that page themselves with writes). No effect when the socket is enabled - it is virtual anyway.">Bus</th>';
            html += '<th style="font-size:12px;width:1%;white-space:nowrap;" title="Persistence for a RAM socket: where its contents survive power-off. Default = the driver-level Persistence setting; Flash = RP2350 FlashRAM (instant restore, short save pause); SD = SD card file (no pause, restore reboot); Off = never saved - pick Off for games that use their sideways RAM as scratch space, so play never triggers saves.">Save</th>';
            html += '<th style="width:1%;"></th>';
            html += '</tr></thead><tbody>';
            // OS Socket: a 16K OS ROM virtualised over $C000-$FFFF - the I/O window ($FC00-$FEFF)
            // always passes through to the bus; $C000-$FBFF and the $FF00-$FFFF vectors come from
            // the image. ROM only, hence no RAM tick.
            var osk = osSocket || {};
            html += '<tr data-socket="os" style="background:#f5faff;">';
            html += '<td style="font-size:12px;white-space:nowrap;"><b>OS Socket</b></td>';
            html += '<td><input type="checkbox" data-field="skt-enable"' + (osk.enable ? ' checked' : '') + '></td>';
            html += '<td></td>';
            html += '<td><input type="text" class="form-control input-sm" data-field="skt-file" value="' + (osk.file || '') + '" placeholder="roms/bbc/OS12.rom" style="min-width:220px;width:100%;"></td>';
            html += '<td><input type="text" class="form-control input-sm" data-field="skt-fileoffset" value="' + (osk.fileoffset || '') + '" placeholder="0" style="width:80px;"></td>';
            html += '<td></td>';
            html += '<td></td>';
            html += '<td><button type="button" class="btn btn-default btn-xs" data-action="browse-skt-rom" title="Browse SD card"><i class="fa fa-folder-open"></i></button></td>';
            html += '</tr>';
            for (var sn = 0; sn < 16; sn++) {
                var sk = skts[sn] || {};
                var isRam = !!sk.ram;
                // Master mode: banks 4-7 ARE the Master 128's fixed 64K sideways RAM - provided
                // by the driver automatically, blank at power-on, never persisted. Grey the rows.
                var masterFixed = set === 'master' && sn >= 4 && sn <= 7;
                if (masterFixed) isRam = true;
                var dis = masterFixed ? ' disabled' : '';
                html += '<tr data-socket="' + sn + '"' + (masterFixed ? ' title="Master mode: banks 4-7 are the Master 128\'s fixed sideways RAM - managed automatically, blank at power-on, not persisted."' : '') + '>';
                html += '<td style="font-size:12px;white-space:nowrap;">Socket ' + sn + (masterFixed ? ' <small class="text-muted">(Master RAM)</small>' : '') + '</td>';
                html += '<td><input type="checkbox" data-field="skt-enable"' + ((sk.enable || masterFixed) ? ' checked' : '') + dis + '></td>';
                html += '<td><input type="checkbox" data-field="skt-ram"' + (isRam ? ' checked' : '') + dis + '></td>';
                html += '<td><input type="text" class="form-control input-sm" data-field="skt-file" value="' + (sk.file || '') + '" placeholder="roms/bbc/&lt;image&gt;.rom" style="min-width:220px;width:100%;"' + (isRam ? ' disabled' : '') + '></td>';
                html += '<td style="white-space:nowrap;"><input type="text" class="form-control input-sm" data-field="skt-fileoffset" value="' + (sk.fileoffset || '') + '" placeholder="0" style="width:80px;"' + (isRam ? ' disabled' : '') + '></td>';
                html += '<td><input type="checkbox" data-field="skt-nocap"' + (sk.capture === false ? ' checked' : '') + dis + '></td>';
                html += '<td style="white-space:nowrap;"><select data-field="skt-persist" class="form-control input-sm" style="width:auto;"' + ((isRam && !masterFixed) ? '' : ' disabled') + '>' +
                        '<option value=""' + (!sk.persist ? ' selected' : '') + '>Default</option>' +
                        '<option value="flash"' + (sk.persist === 'flash' ? ' selected' : '') + '>Flash</option>' +
                        '<option value="sd"' + (sk.persist === 'sd' ? ' selected' : '') + '>SD</option>' +
                        '<option value="off"' + (sk.persist === 'off' ? ' selected' : '') + '>Off</option>' +
                        '</select></td>';
                html += '<td><button type="button" class="btn btn-default btn-xs" data-action="browse-skt-rom" title="Browse SD card"' + (isRam ? ' disabled' : '') + '><i class="fa fa-folder-open"></i></button></td>';
                html += '</tr>';
            }
            html += '</tbody></table></div></div>';
            return html;
    }

    function renderDriver(driver, drvIdx) {
        var drvId = uid('drv');
        var chk = driver.enable ? ' checked' : '';
        var nameLabel = driver.name || ('Driver ' + drvIdx);
        var enabledLabel = driver.enable ? '<span class="label label-success" style="margin-left:6px;">ON</span>' : '<span class="label label-default" style="margin-left:6px;">OFF</span>';

        // Get valid interfaces for this driver.
        var validIfs = getDriverInterfaces(driver.name);

        var html = '<div class="panel cfg-driver-panel panel-default" data-driver-idx="' + drvIdx + '">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + drvId + '">';
        html += '<i class="fa fa-plug"></i> <b>' + nameLabel + '</b>' + enabledLabel;
        html += ' <button type="button" class="btn btn-danger btn-xs" data-action="remove-driver" style="float:right;margin-top:-1px;" title="Remove Driver"><i class="fa fa-times"></i></button>';
        html += ' <i class="fa fa-chevron-down" style="float:right;margin-top:3px;margin-right:8px;"></i>';
        html += '</div>';
        html += '<div id="' + drvId + '" class="panel-collapse collapse">';
        html += '<div class="panel-body">';

        // Driver basic fields
        html += '<div class="form-inline" style="margin-bottom:10px;">';
        // No Name control: the machine is chosen from the Add Driver menu and fixed from then on.
        // Re-pointing an existing driver at a different machine would strand the interfaces, ROMs
        // and params already configured beneath it - removing it and adding the right one is the
        // honest operation. The name still travels with the panel in a hidden field, which is what
        // collectDrivers() and the interface/ROM limit lookups read. The heading displays it.
        // Fall back to the first known driver for a nameless legacy entry, which is what the old
        // select did by virtue of selecting its first option.
        html += '<input type="hidden" data-field="drv-name" value="' + (driver.name || knownDrivers[0] || '') + '">';
        // A driver with no "type" key shows what the firmware will do with it: the BBC-B treats a missing
        // type as PHYSICAL (VIRTUAL moves its RAM into the pico), so it must not display - and then
        // save - as VIRTUAL just because that is the first option.
        var isBbc = (driver.name === 'BBC-B' || driver.name === 'BBC-Master');
        var drvType = driver.type || (isBbc ? 'PHYSICAL' : '');
        html += '<label style="font-size:12px;margin-right:10px;" title="VIRTUAL = emulated in software, PHYSICAL = real hardware">Type: <select class="form-control input-sm" data-field="drv-type" title="VIRTUAL = emulated in software, PHYSICAL = real hardware"><option value="VIRTUAL"' + (drvType === 'VIRTUAL' ? ' selected' : '') + '>VIRTUAL</option><option value="PHYSICAL"' + (drvType === 'PHYSICAL' ? ' selected' : '') + '>PHYSICAL</option></select></label>';
        // Video Blanking only applies to the MZ-80K, which lacks video wait-state generation.
        if (driver.name === 'MZ80K') {
            html += '<label style="font-size:12px;margin-right:10px;" title="MZ-80K SP-1002 only: IGNORE makes the monitor/RFS video-blanking wait (SYNC on 8255 port C) return immediately, so the display is fast in virtual mode. NORMAL polls the real blanking signal (needed on real hardware to avoid snow). Applications are unaffected either way.">Video Blanking: <select class="form-control input-sm" data-field="drv-vblank"><option value="NORMAL"' + (driver.vblank === 'IGNORE' ? '' : ' selected') + '>NORMAL</option><option value="IGNORE"' + (driver.vblank === 'IGNORE' ? ' selected' : '') + '>IGNORE</option></select></label>';
        }
        html += '<label style="font-size:12px;" title="Enable or disable this driver"><input type="checkbox" data-field="drv-enable"' + chk + ' title="Enable this driver"> Enabled</label>';
        html += '</div>';
        // BBC-B machine options on their own line below Type/Enabled (the house layout: the Type
        // line carries only Type and Enabled). Model A host = the same machine with 16K RAM - the
        // option overlays 16K virtual (PSRAM) RAM at $4000-$7FFF so the OS sees a 32K Model B.
        if (isBbc) {
            html += '<div class="form-inline" style="margin-bottom:10px;">';
            if (driver.name === 'BBC-B') {   // Model A overlay and Master mode: Model B host only (the Master host implies the model)
            html += '<label style="font-size:12px;margin-right:10px;" title="BBC Model A host: overlay 16K virtual RAM at $4000-$7FFF to bring the machine up to Model B 32K. Screen modes that place video RAM in this window need hardware verification - the video ULA reads host DRAM directly."><input type="checkbox" data-field="drv-modelaram"' + (driver.modelaram ? ' checked' : '') + '> Model A host (add 16K virtual RAM)</label>';
            html += '<label style="font-size:12px;margin-right:10px;" title="Give the Model B the Master 128 memory model: LYNNE 20K shadow screen RAM, HAZEL 8K OS workspace, ANDY 4K filing RAM, all paged by a virtualised ACCCON ($FE34, swallowed - it never reaches the Model B ROMSEL alias). Wants a MOS 3.x image in the OS Socket of the Master mode socket set (use the offset field for a >16K image). The sockets below switch with this tick: Master mode has its own set of sockets and OS socket, the Model B set is kept, so flipping modes never means re-entering the ROMs. The displayed bank always lives in physical RAM so the video ULA sees it; bank flips stream ~10ms."><input type="checkbox" data-field="drv-mastermode"' + (driver.mastermode ? ' checked' : '') + '> Master mode (LYNNE/HAZEL/ANDY)</label>';
            }
            html += '<label style="font-size:12px;margin-right:10px;" title="When a >16K OS ROM image presets banks 9-15, also fill banks 9 (DFS) and 13 (ADFS). Off by default: they need the Master 128 floppy controller this host does not have, and leaving bank 13 empty lets the host\'s own filing ROM (MMFS) show through - matching the FILE 13 default."><input type="checkbox" data-field="drv-presetdiscroms"' + (driver.presetdiscroms ? ' checked' : '') + '> Preset DFS/ADFS banks</label>';
            if (driver.name === 'BBC-Master') {   // the real Master: its own HD146818, or the pico's tap in its place
            html += '<label style="font-size:12px;margin-right:10px;" title="The Master\'s CMOS RAM (*CONFIGURE) and real-time clock. Host: the machine\'s own HD146818 and battery. Virtual: the pico answers in its place over the System VIA - the chip and battery no longer matter. The 50 CMOS bytes persist as set under Persistence (SD card file ram/BBC_CMOS.bin or FlashRAM); on the first boot without a saved image the host\'s own chip is copied as the MOS reads it (*STATUS reads it all), so a good battery\'s settings carry over - with a dead one, hold R at power-on for the factory set. The clock comes from the ESP32 (a browser visit or the gateway\'s SNTP), re-synced every 15 minutes; *TIME= still works and holds until the next boot.">CMOS/RTC <select data-field="drv-cmos" class="form-control input-sm" style="display:inline-block;width:auto;">' +
                    '<option value="host"' + ((driver.cmos || 'host') === 'host' ? ' selected' : '') + '>Host chip</option>' +
                    '<option value="virtual"' + (driver.cmos === 'virtual' ? ' selected' : '') + '>Virtual (pico)</option>' +
                    '</select></label>';
            }
            html += '<label style="font-size:12px;margin-right:10px;" title="Where the virtual CMOS and sideways-RAM socket contents persist. SD card: zero emulation pause, restored content needs one automatic reboot ~1s after power-on. Flash: stored in the RP2350 FlashRAM - present BEFORE the machine boots (battery-backed Master feel, no reboot) at the cost of a short (~50ms/4K) machine pause per save and flash wear (~100K saves per slot). Off: nothing persists.">Persistence <select data-field="drv-persist" class="form-control input-sm" style="display:inline-block;width:auto;">' +
                    '<option value="sd"' + ((driver.persist || 'sd') === 'sd' ? ' selected' : '') + '>SD card</option>' +
                    '<option value="flash"' + (driver.persist === 'flash' ? ' selected' : '') + '>Flash</option>' +
                    '<option value="off"' + (driver.persist === 'off' ? ' selected' : '') + '>Off</option>' +
                    '</select></label>';
            html += '</div>';
            // VIRTUAL mode (Type = VIRTUAL): the CPU's RAM lives in the pico and only screen memory is
            // written to the machine; physical ROMs are captured into virtual sockets at boot.
            var spd = (driver.speed || 'real').toLowerCase();
            if (spd !== 'max') spd = 'real';             // only Real and Max are offered.
            html += '<div class="form-inline" style="margin-bottom:10px;">';
            html += '<label style="font-size:12px;margin-right:10px;" title="Type VIRTUAL only: how fast the CPU runs once its RAM no longer costs bus cycles. Real = paced to the machine\'s own clock (authentic speed - timing-sensitive games and sound behave); Max = unthrottled (the OS and its clock stay correct - they run off the VIA timers - but games without frame locking may be unplayably fast).">VIRTUAL speed <select data-field="drv-speed" class="form-control input-sm" style="display:inline-block;width:auto;">' +
                    '<option value="real"' + (spd === 'real' ? ' selected' : '') + '>Real</option>' +
                    '<option value="max"' + (spd === 'max' ? ' selected' : '') + '>Max</option>' +
                    '</select></label>';
            var tmg = (driver.timing || 'locked').toLowerCase() === 'free' ? 'free' : 'locked';
            html += '<label style="font-size:12px;margin-right:10px;" title="Type PHYSICAL only: Locked = the CPU is held to the machine\'s own clock (authentic speed; it waits inside the pico, the bus never sees an extra cycle, I/O lands at its real cycle). Free = the CPU runs as fast as the engine goes - virtual ROMs and on-chip RAM reads cost no bus time, so it can outrun a real 6502.">PHYSICAL timing <select data-field="drv-timing" class="form-control input-sm" style="display:inline-block;width:auto;">' +
                    '<option value="locked"' + (tmg === 'locked' ? ' selected' : '') + '>Locked to bus</option>' +
                    '<option value="free"' + (tmg === 'free' ? ' selected' : '') + '>Free</option>' +
                    '</select></label>';
            html += '<label style="font-size:12px;margin-right:10px;" title="Type VIRTUAL only: at boot, read every physical ROM not already overridden by a socket below (the OS and each sideways bank) into the pico, so ROM code runs without bus cycles too. Sideways RAM (a test write sticks) and empty banks stay on the bus. Untick to keep all physical ROMs on the bus, or tick Bus on a single socket row to keep just that bank (boards that page inside their own ROM space).">' +
                    '<input type="checkbox" data-field="drv-romcapture"' + (driver.romcapture === false ? '' : ' checked') + '> Capture physical ROMs (VIRTUAL)</label>';
            html += '</div>';
        }

        // AppleI: where the keyboard and display live. physical = the machine's own PIA, keyboard and
        // video terminal; virtual = a virtual PIA on a USB serial port (a bare board needs nothing
        // else); mirror = both at once - the real ones keep working and USB serial joins them.
        if (driver.name === 'AppleI') {
            var term = (driver.terminal || 'physical').toLowerCase();
            var usbp = (typeof driver.usb === 'number') ? driver.usb : 2;
            html += '<div class="form-inline" style="margin-bottom:10px;">';
            html += '<label style="font-size:12px;margin-right:10px;" title="Physical: the machine\'s own keyboard and video terminal. Virtual: a virtual PIA at $D010-$D013 answers instead and the keyboard and display are a USB serial port - for a board with no keyboard or video. Mirror: the real keyboard and display keep working and the USB serial port is joined to both - typed characters are served ahead of the physical keyboard (paste programs in), displayed characters go to both, and the real display still paces the output.">Terminal <select data-field="drv-terminal" class="form-control input-sm" style="display:inline-block;width:auto;">' +
                    '<option value="physical"' + (term === 'physical' ? ' selected' : '') + '>Physical</option>' +
                    '<option value="virtual"' + (term === 'virtual' ? ' selected' : '') + '>Virtual (USB serial)</option>' +
                    '<option value="mirror"' + (term === 'mirror' ? ' selected' : '') + '>Mirror (both)</option>' +
                    '</select></label>';
            html += '<label style="font-size:12px;margin-right:10px;" title="The USB serial port the virtual or mirrored terminal uses. Avoid a port a catalogue device (ACIA, 8251, DART, printer) is already using.">USB port <select data-field="drv-usb" class="form-control input-sm" style="display:inline-block;width:auto;">' +
                    '<option value="2"' + (usbp === 2 ? ' selected' : '') + '>Serial A (2)</option>' +
                    '<option value="3"' + (usbp === 3 ? ' selected' : '') + '>Serial B (3)</option>' +
                    '<option value="4"' + (usbp === 4 ? ' selected' : '') + '>Printer port (4)</option>' +
                    '</select></label>';
            html += '</div>';
        }

        // 6502 machine drivers carry the bus-engine tuning (per-driver machine knowledge).
        if (cpuIs6502()) {
            html += renderDriverTuning(driver);
        }

        // BBC-B: sideways ROM/RAM sockets. 16 rows matching the BBC's ROMSEL banks: an enabled
        // socket OVERRIDES the physical bank - ROM file = virtual ROM, RAM tick = 16K sideways
        // RAM. The ROMSEL write still reaches the hardware latch; reads/writes of the selected
        // overridden bank are served from PSRAM.
        if (isBbc) {
            if (driver.name === 'BBC-B') {
                // Older config: Master mode on with no Master-mode set yet - both modes shared the one
                // set, so seed the Master table from it; nothing changes until the user edits a set.
                var mSk = driver.mastersockets, mOs = driver.masterossocket;
                var mEmpty = !(mSk && mSk.length) && !(mOs && mOs.enable);
                if (driver.mastermode && mEmpty) { mSk = driver.sockets; mOs = driver.ossocket; }
                html += renderBbcSocketTable(driver.sockets, driver.ossocket, 'b', !driver.mastermode, true);
                html += renderBbcSocketTable(mSk, mOs, 'master', !!driver.mastermode, true);
            } else {
                html += renderBbcSocketTable(driver.sockets, driver.ossocket, 'b', true, false);
            }
        }

        // Driver-level ROMs — system ROMs that overwrite the host's ROMs when enabled.
        // The driver knows the load layout so no loadaddr is needed, just file + enable.
        html += '<div data-section="drv-roms" style="margin-bottom:10px;">';
        html += '<h5 style="font-size:13px;font-weight:bold;margin-bottom:8px;border-bottom:1px solid #eee;padding-bottom:4px;">System ROMs</h5>';
        html += '<div class="table-responsive">';
        html += '<table class="table table-condensed table-bordered cfg-rom-table" data-section="drv-rom" style="width:auto !important;">';
        html += '<thead><tr>';
        html += '<th title="Enable loading this ROM to overwrite the host ROM">En</th>';
        html += '<th title="ROM image file on the SD card">File</th>';
        if (cpuIs6502()) html += '<th title="Load address (hex). Empty = the image ends at $FFFF.">Load at</th>';
        html += '<th></th>';
        html += '</tr></thead><tbody>';
        if (driver.rom && driver.rom.length > 0) {
            for (var dr = 0; dr < driver.rom.length; dr++) {
                html += renderDrvRomRow(driver.rom[dr]);
            }
        }
        html += '</tbody></table></div>';
        html += '<button type="button" class="btn btn-success btn-xs cfg-btn-add" data-action="add-drv-rom" title="Add a system ROM file"><i class="fa fa-plus"></i> Add ROM</button>';
        html += '</div>';

        // Interfaces - always show section with Add button
        html += '<div data-section="interfaces">';
        html += '<h5 style="font-size:13px;font-weight:bold;margin-bottom:8px;border-bottom:1px solid #eee;padding-bottom:4px;">Interfaces</h5>';
        if (driver['if'] && driver['if'].length > 0) {
            for (var i = 0; i < driver['if'].length; i++) {
                html += renderInterface(driver['if'][i], i, driver.name);
            }
        }
        // Add Interface mirrors Add Driver and Add Device: the menu lists only the interfaces this
        // driver supports, so the card is picked and added in a single click.
        html += '<div class="cfg-add-if-controls btn-group" style="margin-top:6px;">';
        html += '<button type="button" class="btn btn-success btn-xs dropdown-toggle" data-toggle="dropdown">';
        html += '<i class="fa fa-plus"></i> Add Interface <span class="caret"></span></button>';
        html += '<ul class="dropdown-menu" role="menu">';
        for (var ki = 0; ki < validIfs.length; ki++) {
            html += catMenuItem(interfaceCatalogue, validIfs[ki], 'add-interface', 'data-ifname');
        }
        if (validIfs.length === 0)
            html += '<li><a href="#" class="text-muted">&lt;empty&gt;</a></li>';
        html += '</ul></div>';
        html += '</div>';

        html += '</div></div></div>';
        return html;
    }

    function collectDrivers(containerId) {
        var arr = [];
        $('#' + containerId + ' [data-driver-idx]').each(function() {
            var $drv = $(this);
            var driver = {
                name:   $drv.find('[data-field="drv-name"]').first().val(),
                enable: $drv.find('[data-field="drv-enable"]').first().is(':checked') ? 1 : 0,
                type:   $drv.find('[data-field="drv-type"]').first().val(),
                // Video Blanking select is only rendered for the MZ-80K; default to NORMAL otherwise.
                vblank: $drv.find('[data-field="drv-vblank"]').first().val() || 'NORMAL'
            };

            // 6502 bus-engine tuning: emit ONLY the keys the user set - an absent key keeps
            // the driver's own default (see M6502CPU_configDriversFromJSON).
            if (cpuIs6502()) {
                ['ioregionlo', 'ioregionhi', 'shadowwrlo', 'shadowwrhi',
                 'pageregaddr', 'pageregmask', 'pageregionlo', 'pageregionhi'].forEach(function(f) {
                    var t = ($drv.find('[data-field="drv-' + f + '"]').first().val() || '').trim();
                    if (t === '') return;
                    var v = parseInt(t, t.toLowerCase().indexOf('0x') === 0 ? 16 : 10);
                    if (!isNaN(v) && v >= 0 && v <= 0xFFFF) driver[f] = v;
                });
                var bsv = $drv.find('[data-field="drv-burstspec"]').first().val();
                if (bsv) driver.burstspec = parseInt(bsv, 10);
                ['busserve', 'buspipe', 'fastfetch'].forEach(function(f) {
                    var v = $drv.find('[data-field="drv-' + f + '"]').first().val();
                    if (v === '1') driver[f] = true;
                    if (v === '0') driver[f] = false;
                });
                var $tm = $drv.find('[data-field="drv-terminal"]');
                if ($tm.length) {
                    var tmv = $tm.first().val();
                    if (tmv && tmv !== 'physical') driver.terminal = tmv;
                    else delete driver.terminal;
                    var up = parseInt($drv.find('[data-field="drv-usb"]').first().val(), 10);
                    if (!isNaN(up) && up !== 2) driver.usb = up;
                    else delete driver.usb;
                }
                var $mA = $drv.find('[data-field="drv-modelaram"]');
                if ($mA.length) driver.modelaram = $mA.first().is(':checked');
                var $mM = $drv.find('[data-field="drv-mastermode"]');
                if ($mM.length) driver.mastermode = $mM.first().is(':checked');
                var $pdr = $drv.find('[data-field="drv-presetdiscroms"]');
                if ($pdr.length) {
                    if ($pdr.first().is(':checked')) driver.presetdiscroms = true;
                    else delete driver.presetdiscroms;
                }
                var pMode = $drv.find('[data-field="drv-persist"]').first().val();
                if (pMode && pMode !== 'sd') driver.persist = pMode;
                var $cmo = $drv.find('[data-field="drv-cmos"]');
                if ($cmo.length) {
                    if ($cmo.first().val() === 'virtual') driver.cmos = 'virtual';
                    else delete driver.cmos;
                }
                var spdV = $drv.find('[data-field="drv-speed"]').first().val();
                if (spdV && spdV !== 'real') driver.speed = spdV;
                else delete driver.speed;
                var tmgV = $drv.find('[data-field="drv-timing"]').first().val();
                if (tmgV === 'free') driver.timing = 'free';
                else delete driver.timing;
                var $rc = $drv.find('[data-field="drv-romcapture"]');
                if ($rc.length && !$rc.first().is(':checked')) driver.romcapture = false;
                else delete driver.romcapture;

                // Sideways sockets: emit only rows with something set (enable/RAM/file) so an
                // untouched table adds nothing to the config. A BBC-B driver has two tables - the
                // Model B set ("sockets"/"ossocket") and the Master mode set ("mastersockets"/
                // "masterossocket") - both collected whichever is showing, so a mode flip loses nothing.
                var sets = { b: { sockets: [], os: null }, master: { sockets: [], os: null } };
                $drv.find('table[data-section="drv-socket"]').each(function() {
                    var set = $(this).attr('data-sockset') === 'master' ? 'master' : 'b';
                    $(this).find('tbody tr').each(function() {
                        var $tr = $(this);
                        // Master set: 4-7 are the driver-provided fixed RAM - never emitted.
                        var snum = parseInt($tr.attr('data-socket'), 10);
                        if (set === 'master' && snum >= 4 && snum <= 7) return;
                        var en  = $tr.find('[data-field="skt-enable"]').is(':checked');
                        var ram = $tr.find('[data-field="skt-ram"]').is(':checked');
                        var fil = ($tr.find('[data-field="skt-file"]').val() || '').trim();
                        // Offset: decimal or 0x hex; omitted/invalid = 0 (key left out).
                        var ofsT = ($tr.find('[data-field="skt-fileoffset"]').val() || '').trim();
                        var ofs  = ofsT === '' ? 0 : parseInt(ofsT, ofsT.toLowerCase().indexOf('0x') === 0 ? 16 : 10);
                        if (isNaN(ofs) || ofs < 0) ofs = 0;
                        if ($tr.attr('data-socket') === 'os') {
                            if (en || fil !== '') {
                                sets[set].os = { enable: en ? 1 : 0, file: fil };
                                if (ofs > 0) sets[set].os.fileoffset = ofs;
                            }
                            return;
                        }
                        var nocap = $tr.find('[data-field="skt-nocap"]').is(':checked');
                        if (!en && !ram && fil === '' && !nocap) return;
                        var sEnt = {
                            socket: snum,
                            enable: en ? 1 : 0,
                            ram:    ram,
                            file:   fil
                        };
                        if (nocap) sEnt.capture = false;
                        if (ofs > 0) sEnt.fileoffset = ofs;
                        var sp = $tr.find('[data-field="skt-persist"]').first().val();
                        if (ram && sp) sEnt.persist = sp;
                        sets[set].sockets.push(sEnt);
                    });
                });
                if (sets.b.sockets.length > 0) driver.sockets  = sets.b.sockets;
                if (sets.b.os)                 driver.ossocket = sets.b.os;
                if ($drv.find('table[data-section="drv-socket"][data-sockset="master"]').length) {
                    if (sets.master.sockets.length > 0) driver.mastersockets  = sets.master.sockets;
                    if (sets.master.os)                 driver.masterossocket = sets.master.os;
                }
            }

            // Collect driver-level ROMs
            var drvRoms = [];
            $drv.find('table[data-section="drv-rom"] tbody tr').each(function() {
                var $tr = $(this);
                var romEnt = {
                    enable: $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0,
                    file:   $tr.find('[data-field="file"]').val() || ''
                };
                var $la = $tr.find('[data-field="loadaddr"]');
                if ($la.length) {
                    var lat = ($la.val() || '').trim();
                    var orig = null;
                    try { orig = $tr.attr('data-loadaddr') ? JSON.parse(decodeURIComponent($tr.attr('data-loadaddr'))) : null; } catch (e) { orig = null; }
                    if (lat !== '') {
                        var lv = /^(0x)?[0-9a-f]{1,4}$/i.test(lat) ? parseInt(lat.replace(/^0x/i, ''), 16) : NaN;   // always hex.
                        if (!isNaN(lv) && lv >= 0 && lv <= 0xFFFF) {
                            // Unchanged address: keep the original slices exactly. Edited: one slice,
                            // the whole file (size 0) at the new address in the live bank.
                            romEnt.loadaddr = (orig && orig.length && orig[0].addr === lv) ? orig
                                            : [{ enable: 1, position: 0, addr: lv, bank: 0, size: 0 }];
                        }
                    }
                }
                drvRoms.push(romEnt);
            });
            if (drvRoms.length > 0) {
                driver.rom = drvRoms;
            }

            // Collect interfaces
            var $ifs = $drv.find('[data-if-idx]');
            if ($ifs.length > 0) {
                driver['if'] = [];
                $ifs.each(function() {
                    driver['if'].push(collectInterface($(this)));
                });
            }

            arr.push(driver);
        });
        return arr;
    }

    // -----------------------------------------------------------------------
    //  ESP32 Core Settings Renderer
    // -----------------------------------------------------------------------

    function renderESP32Core(containerId, espCore) {
        var id = uid('esp-core');
        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-microchip"></i> ESP32 Core <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body cfg-core-form">';
        html += '<form class="form-horizontal">';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Device</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="text" class="form-control" data-field="device" value="' + (espCore.device || 'Z80') + '">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">Device type identifier</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Mode</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="number" class="form-control" data-field="mode" min="0" value="' + (espCore.mode || 0) + '">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">Operating mode</span>';
        html += '</div>';

        // WiFi settings
        html += '<hr style="margin:10px 0;">';
        html += '<div style="font-size:12px;font-weight:bold;margin-bottom:8px;">Network Interfaces</div>';

        var wifiChk = (espCore.wifi_enable === undefined || espCore.wifi_enable) ? ' checked' : '';
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">WiFi Enable</label>';
        html += '<div class="col-sm-3">';
        html += '<div style="padding-top:5px;"><input type="checkbox" data-field="wifi_enable"' + wifiChk + ' title="Enable WiFi network interface"> Enable</div>';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">Enable/disable WiFi (requires reboot). Ignored if WiFi not compiled in.</span>';
        html += '</div>';

        // NCM (USB Network) settings

        var ncmChk = (espCore.ncm === undefined || espCore.ncm) ? ' checked' : '';
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">NCM Enable</label>';
        html += '<div class="col-sm-3">';
        html += '<div style="padding-top:5px;"><input type="checkbox" data-field="ncm"' + ncmChk + ' title="Enable USB NCM network interface"> Enable</div>';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">Enable/disable USB NCM network (requires reboot)</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">NCM IP Address</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="text" class="form-control" data-field="ncmip" value="' + (espCore.ncmip || '192.168.7.1') + '" title="NCM gateway IP address" pattern="^\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}$">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">USB NCM gateway IP — use a different subnet per picoZ80 (requires reboot)</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">NCM Netmask</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="text" class="form-control" data-field="ncmnetmask" value="' + (espCore.ncmnetmask || '255.255.255.0') + '" title="NCM subnet mask" pattern="^\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}$">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">USB NCM subnet mask (requires reboot)</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">USB Product Name</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="text" class="form-control" data-field="usbproduct" value="' + (espCore.usbproduct || '') + '" maxlength="31" title="USB device product name (shown in OS)">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">NCM interface name — set unique per board (requires reboot). Leave blank for auto.</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">NCM Retries</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="number" class="form-control" data-field="ncmretries" min="0" max="1000" value="' + (espCore.ncmretries || 0) + '" title="Max connection retry cycles (0=forever, 5-1000)">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">0 = retry forever, 5-1000 = max attempts</span>';
        html += '</div>';

        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">NCM Retry Period</label>';
        html += '<div class="col-sm-3">';
        html += '<input type="number" class="form-control" data-field="ncmperiod" min="0" max="120" value="' + (espCore.ncmperiod || 0) + '" title="Delay between retries in seconds (0=increasing backoff, 1-120=fixed)">';
        html += '</div>';
        html += '<span class="help-block col-sm-6" style="font-size:11px;">0 = increasing backoff (1s per retry, max 60s), 1-120 = fixed seconds</span>';
        html += '</div>';

        html += '</form>';
        html += '</div></div></div></div>';

        $('#' + containerId).html(html);
    }

    function collectESP32Core(containerId) {
        var $el = $('#' + containerId);
        return {
            device:      $el.find('[data-field="device"]').val() || 'Z80',
            mode:        parseInt($el.find('[data-field="mode"]').val(), 10) || 0,
            wifi_enable: $el.find('[data-field="wifi_enable"]').is(':checked') ? 1 : 0,
            ncm:         $el.find('[data-field="ncm"]').is(':checked') ? 1 : 0,
            ncmip:       $el.find('[data-field="ncmip"]').val() || '192.168.7.1',
            ncmnetmask:  $el.find('[data-field="ncmnetmask"]').val() || '255.255.255.0',
            usbproduct:  $el.find('[data-field="usbproduct"]').val() || '',
            ncmretries:  parseInt($el.find('[data-field="ncmretries"]').val(), 10) || 0,
            ncmperiod:   parseInt($el.find('[data-field="ncmperiod"]').val(), 10) || 0
        };
    }

    // -----------------------------------------------------------------------
    //  ESP32 WiFi Settings Renderer
    // -----------------------------------------------------------------------

    function renderESP32WiFi(containerId, wifi) {
        var id = uid('esp-wifi');
        var html = '<div class="cfg-section">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-wifi"></i> WiFi Configuration <i class="fa fa-chevron-down"></i></h4>';
        html += '</div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in">';
        html += '<div class="panel-body cfg-core-form">';
        html += '<form class="form-horizontal">';

        var fields = [
            { field: 'ssid',     label: 'SSID',       type: 'text',   help: 'WiFi network name' },
            { field: 'password', label: 'Password',    type: 'text',   help: 'WiFi password' },
            { field: 'ip',       label: 'IP Address',  type: 'text',   help: 'IP address (e.g. 192.168.4.4)' },
            { field: 'netmask',  label: 'Netmask',     type: 'text',   help: 'Network mask (e.g. 255.255.255.0)' },
            { field: 'gateway',  label: 'Gateway',     type: 'text',   help: 'Gateway IP address' }
        ];

        for (var i = 0; i < fields.length; i++) {
            var f = fields[i];
            html += '<div class="form-group">';
            html += '<label class="col-sm-3 control-label">' + f.label + '</label>';
            html += '<div class="col-sm-4">';
            html += '<input type="' + f.type + '" class="form-control" data-field="' + f.field + '" value="' + (wifi[f.field] || '') + '" autocapitalize="none">';
            html += '</div>';
            html += '<span class="help-block col-sm-5" style="font-size:11px;">' + f.help + '</span>';
            html += '</div>';
        }

        // WiFi Mode radio
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">WiFi Mode</label>';
        html += '<div class="col-sm-4">';
        html += '<label class="radio-inline"><input type="radio" name="cfg-wifimode" data-field="wifimode" value="ap"' + (wifi.wifimode === 'ap' ? ' checked' : '') + '> Access Point</label>';
        html += '<label class="radio-inline"><input type="radio" name="cfg-wifimode" data-field="wifimode" value="client"' + (wifi.wifimode === 'client' ? ' checked' : '') + '> Client</label>';
        html += '</div>';
        html += '</div>';

        // DHCP checkbox
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">DHCP</label>';
        html += '<div class="col-sm-4">';
        html += '<label class="radio-inline"><input type="radio" name="cfg-dhcp" data-field="dhcp" value="1"' + (wifi.dhcp ? ' checked' : '') + '> Enabled</label>';
        html += '<label class="radio-inline"><input type="radio" name="cfg-dhcp" data-field="dhcp" value="0"' + (!wifi.dhcp ? ' checked' : '') + '> Disabled</label>';
        html += '</div>';
        html += '</div>';

        // Override
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Override</label>';
        html += '<div class="col-sm-4">';
        html += '<label class="radio-inline"><input type="radio" name="cfg-override" data-field="override" value="1"' + (wifi.override ? ' checked' : '') + '> Yes</label>';
        html += '<label class="radio-inline"><input type="radio" name="cfg-override" data-field="override" value="0"' + (!wifi.override ? ' checked' : '') + '> No</label>';
        html += '</div>';
        html += '</div>';

        // WebFS dir
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">WebFS Directory</label>';
        html += '<div class="col-sm-4">';
        html += '<input type="text" class="form-control" data-field="webfs" value="' + (wifi.webfs || 'webfs') + '">';
        html += '</div>';
        html += '<span class="help-block col-sm-5" style="font-size:11px;">Web filesystem directory on SD card</span>';
        html += '</div>';

        // Persist
        html += '<div class="form-group">';
        html += '<label class="col-sm-3 control-label">Persist</label>';
        html += '<div class="col-sm-4">';
        html += '<label class="radio-inline"><input type="radio" name="cfg-persist" data-field="persist" value="1"' + (wifi.persist ? ' checked' : '') + '> Yes</label>';
        html += '<label class="radio-inline"><input type="radio" name="cfg-persist" data-field="persist" value="0"' + (!wifi.persist ? ' checked' : '') + '> No</label>';
        html += '</div>';
        html += '</div>';

        html += '</form>';
        html += '</div></div></div></div>';

        $('#' + containerId).html(html);
    }

    function collectESP32WiFi(containerId) {
        var $el = $('#' + containerId);
        return {
            ssid:     $el.find('[data-field="ssid"]').val(),
            password: $el.find('[data-field="password"]').val(),
            ip:       $el.find('[data-field="ip"]').val(),
            netmask:  $el.find('[data-field="netmask"]').val(),
            gateway:  $el.find('[data-field="gateway"]').val(),
            wifimode: $el.find('[data-field="wifimode"]:checked').val() || 'ap',
            dhcp:     parseInt($el.find('[data-field="dhcp"]:checked').val(), 10) || 0,
            override: parseInt($el.find('[data-field="override"]:checked').val(), 10) || 0,
            webfs:    $el.find('[data-field="webfs"]').val() || 'webfs',
            persist:  parseInt($el.find('[data-field="persist"]:checked').val(), 10) || 0
        };
    }

    // -----------------------------------------------------------------------
    //  Main Render Function
    // -----------------------------------------------------------------------

    // Render one partition. The core settings, memory map and driver list are common to both CPUs;
    // the rest is CPU-specific and simply is not rendered where it does not apply.
    function renderPartition(prefix, part, title, is6502) {
        if (is6502) {
            // CPU variant and DBE handling - no Z80 equivalent.
            renderCpu6502Section('cfg-' + prefix + '-cpu6502', part);
        } else {
            $('#cfg-' + prefix + '-cpu6502').empty();
        }

        renderCoreSection('cfg-' + prefix + '-core', part.core || {}, title + ' Core Settings', true, coreDefaultsFor(part));
        renderMemorySection('cfg-' + prefix + '-memory', part.memory || []);

        // I/O regions are Z80-only - renderIOSection() empties its own container on a 6502.
        renderIOSection('cfg-' + prefix + '-io', part.io || []);
        renderDriversSection('cfg-' + prefix + '-drivers', part.drivers || []);

        // Devices and interlinks apply to BOTH CPUs. They are how an Open/experimenter persona pulls
        // individual chips into a board of its own design and wires them together, which is exactly
        // what a home-built 6502 board needs - so they are offered regardless of CPU.
        // The editor filters its catalogue by CPU (a Z80 DMA cannot sit on a 6502 bus), decodes a 6502
        // device in memory space (there is no I/O space) and wires interrupts to cpu.IRQ rather than cpu.INT.
        PicoZ80Devices.renderDeviceSection('cfg-' + prefix + '-device', part.device || part.devices || [], !!is6502);
        PicoZ80Devices.renderInterlinkSection('cfg-' + prefix + '-interlink', part.interlink || [], !!is6502);
    }

    function renderConfig(cfg) {
        config = cfg;

        var rp = cfg.rp2350 || {};
        var esp = cfg.esp32 || {};
        var z80 = rp.z80 || [];

        // Detect the host series from the firmware persona string (not the config).
        // This ensures the dropdown shows drivers matching the running firmware,
        // even if the config was loaded from a different build target.
        // Which drivers the dropdown offers. On a 6502 none of the Z80 machine drivers can run, so
        // the list is the 6502 set outright rather than a series match against the persona string.
        if (cpuIs6809()) {
            var series6809 = detect6809Series();
            activeHostSeries = null;
            knownDrivers = series6809 ? drivers6809BySeries[series6809] : drivers6809;
        } else if (cpuIs6502()) {
            var series6502 = detect6502Series();
            activeHostSeries = null;
            knownDrivers = series6502 ? drivers6502BySeries[series6502] : drivers6502;
        } else {
            activeHostSeries = detectHostSeries();
            knownDrivers = activeHostSeries ? driversBySeries[activeHostSeries] : allDrivers;
        }

        // RP2350 Global Core - the same on both CPUs.
        // Its default follows the more demanding partition (a BBC partition lifts it to 330MHz / 1.40V).
        var globalParts = cpuIs6809() ? rp['6809'] : (cpuIs6502() ? rp['6502'] : z80);
        renderCoreSection('cfg-rp2350-core', rp.core || {}, 'RP2350 Global Core Settings', false,
                          coreDefaultsFor($.isArray(globalParts) ? globalParts : [globalParts]));

        // Both CPUs use the same two partition tabs; only what goes inside them differs.
        var is6502   = cpuIs6502();
        var partArr  = is6502 ? (rp['6502'] || []) : z80;

        if (cpuIs6809()) {
            var arr6809 = rp['6809'];
            // A single object (not an array) is "whichever partition is running" to the firmware; it
            // is shown in both tabs and written back as the partitioned array.
            if (arr6809 && !$.isArray(arr6809)) arr6809 = [ {}, arr6809, clone6809(arr6809) ];
            renderPartition6809('p1', (arr6809 || [])[1] || {}, 'Partition 1');
            renderPartition6809('p2', (arr6809 || [])[2] || {}, 'Partition 2');
        } else {
            renderPartition('p1', partArr[1] || {}, 'Partition 1', is6502);
            renderPartition('p2', partArr[2] || {}, 'Partition 2', is6502);
        }

        // ESP32
        renderESP32Core('cfg-esp32-core', esp.core || {});
        renderESP32WiFi('cfg-esp32-wifi', esp.wifi || {});

        // Show content, hide loading
        $('#cfgLoading').hide();
        $('#cfgContent').show();
    }

    // -----------------------------------------------------------------------
    //  Collect All Form Data
    // -----------------------------------------------------------------------

    // One 6502 partition. No "io" - a 6502 has no I/O address space - but devices and interlinks
    // are carried, so an experimenter persona can pull chips into its design.
    function collect6502Partition(prefix) {
        return $.extend(collectCpu6502('cfg-' + prefix + '-cpu6502'), {
            core:      collectCore('cfg-' + prefix + '-core', true),
            memory:    collectMemory('cfg-' + prefix + '-memory'),
            drivers:   collectDrivers('cfg-' + prefix + '-drivers'),
            device:    PicoZ80Devices.collectDevice('cfg-' + prefix + '-device'),
            interlink: PicoZ80Devices.collectInterlink('cfg-' + prefix + '-interlink')
        });
    }

    // One Z80 partition: core, memory, I/O regions, drivers, devices and interlinks.
    function collectZ80Partition(prefix) {
        return {
            core:      collectCore('cfg-' + prefix + '-core', true),
            memory:    collectMemory('cfg-' + prefix + '-memory'),
            io:        collectIO('cfg-' + prefix + '-io'),
            drivers:   collectDrivers('cfg-' + prefix + '-drivers'),
            device:    PicoZ80Devices.collectDevice('cfg-' + prefix + '-device'),
            interlink: PicoZ80Devices.collectInterlink('cfg-' + prefix + '-interlink')
        };
    }

    // The partition as the firmware would read it, whichever CPU - the same object renderPartition()
    // takes, which is what lets one partition be copied over the other.
    function collectPartition(prefix) {
        if (cpuIs6809()) return collect6809Partition(prefix);
        return cpuIs6502() ? collect6502Partition(prefix) : collectZ80Partition(prefix);
    }

    // Copy one partition's whole setup over the other (1 -> 2 or 2 -> 1). Form state only: the
    // source tab is collected exactly as Save would, and the result rendered into the target tab,
    // so the target shows what will be written when Save Configuration is clicked. The usual reason
    // is a debug build in one partition and the release build in the other, both wanting the same
    // machine; without this every driver, ROM and interface has to be set up twice.
    function copyPartition(from, to) {
        var src = 'p' + from, dst = 'p' + to;
        var part;
        try {
            part = JSON.parse(JSON.stringify(collectPartition(src)));   // a detached copy, nothing shared.
        } catch (e) {
            showMsg('Partition ' + from + ' could not be read from the form: ' + e.message, 'alert-danger');
            return;
        }
        if (cpuIs6809()) renderPartition6809(dst, part, 'Partition ' + to);
        else renderPartition(dst, part, 'Partition ' + to, cpuIs6502());
        $('#tabli-partition' + to + ' a').tab('show');
        showMsg('<i class="fa fa-copy"></i> Partition ' + from + ' copied to Partition ' + to +
                ' (' + (part.drivers || []).length + ' driver' + ((part.drivers || []).length === 1 ? '' : 's') +
                ', ' + (part.memory || []).length + ' memory region' + ((part.memory || []).length === 1 ? '' : 's') +
                '). Nothing is written yet - click <b>Save Configuration</b> to keep it, or <b>Reload</b> to discard it.',
                'alert-warning');
    }

    function collectConfig() {
        // pico6809: the "6809" partitioned array. The rest of rp2350 (any key this form does not
        // edit), the bootloader slot [0] and any entry past partition 2 are written back as loaded.
        if (cpuIs6809()) {
            var rpIn  = (config && config.rp2350) || {};
            var rpOut = clone6809(rpIn);
            var arrIn = $.isArray(rpIn['6809']) ? clone6809(rpIn['6809']) : [];
            arrIn[0] = (arrIn[0] !== undefined) ? arrIn[0] : {};
            arrIn[1] = collect6809Partition('p1');
            arrIn[2] = collect6809Partition('p2');
            // The global core the same lossless way as a partition's: an absent key stays absent.
            rpOut.core = collectCore6809('cfg-rp2350-core', rpIn.core);
            rpOut['6809'] = arrIn;
            return {
                rp2350: rpOut,
                esp32: {
                    core: collectESP32Core('cfg-esp32-core'),
                    wifi: collectESP32WiFi('cfg-esp32-wifi')
                }
            };
        }
        // Emit whichever shape the running firmware reads. Both are partitioned arrays; writing a
        // z80[] into a pico6502's config.json would parse cleanly and configure nothing at all,
        // which is exactly the sort of failure that is hard to see.
        if (cpuIs6502()) {
            return {
                rp2350: {
                    core: collectCore('cfg-rp2350-core', false),
                    // [0] is the bootloader slot, unused - kept so the array indices line up with
                    // the partition numbers, as on the Z80 side.
                    '6502': [ {}, collect6502Partition('p1'), collect6502Partition('p2') ]
                },
                esp32: {
                    core: collectESP32Core('cfg-esp32-core'),
                    wifi: collectESP32WiFi('cfg-esp32-wifi')
                }
            };
        }

        var cfg = {
            rp2350: {
                core: collectCore('cfg-rp2350-core', false),
                // z80[0] = Bootloader (currently empty), z80[1] = Partition 1, z80[2] = Partition 2
                z80: [ {}, collectZ80Partition('p1'), collectZ80Partition('p2') ]
            },
            esp32: {
                core: collectESP32Core('cfg-esp32-core'),
                wifi: collectESP32WiFi('cfg-esp32-wifi')
            }
        };
        return cfg;
    }

    // -----------------------------------------------------------------------
    //  Custom JSON Serializer (outputs hex for address/size fields)
    // -----------------------------------------------------------------------

    // Fields that should be serialized as hex.
    var hexFields = {
        addr: 4, size: 4, position: 4, srcaddr: 4, dstaddr: 4, fileofs: 0
    };

    function serializeJSON(obj, indent) {
        indent = indent || 2;
        return JSON.stringify(obj, function(key, value) {
            // No hex formatting needed for non-number values
            if (typeof value !== 'number') return value;
            // Check if this key should be hex-formatted
            if (hexFields.hasOwnProperty(key) && value !== 0 && hexFields[key] > 0) {
                // Return a placeholder that we'll replace after stringification
                return "@@HEX_" + key + "_" + value + "@@";
            }
            return value;
        }, indent);
    }

    function formatConfigJSON(cfg) {
        var json = serializeJSON(cfg);
        // Replace hex placeholders with actual hex values
        json = json.replace(/"@@HEX_(\w+)_(\d+)@@"/g, function(match, key, val) {
            var digits = hexFields[key] || 4;
            var hex = parseInt(val, 10).toString(16).toUpperCase();
            while (hex.length < digits) hex = '0' + hex;
            return '"0x' + hex + '"';
        });
        return json;
    }

    // -----------------------------------------------------------------------
    //  Fetch and Save
    // -----------------------------------------------------------------------

    function fetchConfig() {
        $('#cfgLoading').show();
        $('#cfgContent').hide();
        $('#cfgError').hide();

        $.ajax({
            url: '/data/config',
            type: 'GET',
            dataType: 'text',
            cache: false,
            success: function(text) {
                try {
                    var cfg = parseConfigText(text);
                    renderConfig(cfg);
                } catch (e) {
                    showError('Failed to parse config.json: ' + e.message);
                }
            },
            error: function(jqXHR, textStatus, errorThrown) {
                showError('Failed to load config.json: ' + (errorThrown || textStatus));
            }
        });
    }

    function saveConfig() {
        // Run validation before saving.
        var errors = validateConfig();
        if (errors.length > 0) {
            showMsg('<b>Validation errors:</b><ul><li>' + errors.join('</li><li>') + '</li></ul>', 'alert-danger');
            return;
        }

        // Check for warnings (non-blocking).
        var warnings = [];
        $('[data-field="cpufreq"]').each(function() {
            var v = parseInt($(this).val(), 10);
            if (v > 330) warnings.push('CPU Frequency ' + v + ' MHz exceeds 330 MHz — device may not boot');
        });
        $('[data-field="psramfreq"]').each(function() {
            var v = parseInt($(this).val(), 10);
            if (v > 133) warnings.push('PSRAM Frequency ' + v + ' MHz exceeds 133 MHz — device may not boot');
        });
        function doSave() {
            var cfg = collectConfig();
            var json = JSON.stringify(cfg, null, 2);

            $('#cfgSaveBtn').prop('disabled', true);
            showMsg('Saving configuration...', 'alert-info');

            $.ajax({
                url: '/data/config',
                type: 'POST',
                contentType: 'application/json',
                data: json,
                success: function(response) {
                    var msg = '';
                    if (typeof response === 'string') {
                        msg = response;
                    } else if (response && response.message) {
                        msg = response.message;
                    } else {
                        msg = 'Configuration saved successfully.';
                    }
                    showMsg(msg, 'alert-success');
                    $('#cfgSaveBtn').prop('disabled', false);
                    // Reload the config from the device to reflect the saved state.
                    setTimeout(function() { fetchConfig(); }, 1000);
                },
                error: function(jqXHR, textStatus, errorThrown) {
                    var msg = jqXHR.responseText || 'Failed to save configuration: ' + (errorThrown || textStatus);
                    showMsg(msg, 'alert-danger');
                    $('#cfgSaveBtn').prop('disabled', false);
                }
            });
        }

        if (warnings.length > 0) {
            modalConfirm('Warnings:\n\n' + warnings.join('\n') + '\n\nSave anyway?', function() {
                doSave();
            });
            return;
        }

        doSave();
    }

    // -----------------------------------------------------------------------
    //  UI Helpers
    // -----------------------------------------------------------------------

    function showError(msg) {
        $('#cfgLoading').hide();
        $('#cfgError').html('<i class="fa fa-exclamation-triangle"></i> ' + msg).show();
    }

    function showMsg(msg, alertClass) {
        $('#cfgMsg')
            .removeClass('alert-success alert-danger alert-warning alert-info')
            .addClass(alertClass)
            .html(msg)
            .show();
    }

    // -----------------------------------------------------------------------
    //  Initialization
    // -----------------------------------------------------------------------

    function init() {
        // Bind save button
        $('#cfgSaveBtn').click(function() {
            saveConfig();
        });

        // Bind reload button
        $('#cfgReloadBtn').click(function() {
            fetchConfig();
        });

        // Copy one partition over the other (the strip at the top of each partition tab). The target
        // is replaced outright, so confirm first; nothing reaches the device until Save.
        $('#cfgCopyP1toP2').click(function() {
            modalConfirm('Replace everything in Partition 2 with a copy of Partition 1?\n\nThe change is only in the form until you click Save Configuration.', function() { copyPartition(1, 2); });
        });
        $('#cfgCopyP2toP1').click(function() {
            modalConfirm('Replace everything in Partition 1 with a copy of Partition 2?\n\nThe change is only in the form until you click Save Configuration.', function() { copyPartition(2, 1); });
        });

        // Toggle chevron on main section collapse
        $(document).on('show.bs.collapse', '.cfg-section .panel-collapse', function() {
            $(this).prev('.panel-heading').find('.fa-chevron-right').removeClass('fa-chevron-right').addClass('fa-chevron-down');
        });
        $(document).on('hide.bs.collapse', '.cfg-section .panel-collapse', function() {
            $(this).prev('.panel-heading').find('.fa-chevron-down').removeClass('fa-chevron-down').addClass('fa-chevron-right');
        });

        // Load config
        fetchConfig();
    }

    // -----------------------------------------------------------------------
    //  Public API
    // -----------------------------------------------------------------------

    return {
        init: init,
        fetchConfig: fetchConfig,
        saveConfig: saveConfig,
        collectConfig: collectConfig,
        copyPartition: copyPartition,
        parseConfigText: parseConfigText
    };

})(jQuery);

// Initialize on document ready
$(document).ready(function() {
    ConfigGUI.init();
});
