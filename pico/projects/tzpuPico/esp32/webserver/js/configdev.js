/*---------------------------------------------------------------------------------------------------
 * Name:            configdev.js
 * Created:         Aug 2026
 * Author(s):       Philip Smart
 * Description:     Device and Interlink sections of the picoZ80 configuration GUI.
 *
 *                  Two rules shape everything here:
 *                    - adding a device must always leave a complete, valid configuration, so every
 *                      input is tied off, the interrupt line is chained and a free address is chosen;
 *                    - nothing is typed that can be picked, so signal names, operators and constants
 *                      are all dropdowns. "!" and the dev.pin syntax are file level details.
 *
 *                  The device and pin catalogue comes from devicecat.js which is generated from the
 *                  firmware's own tables by tools/gen_devicecat.py - the GUI holds no hardware
 *                  knowledge of its own.
 *
 * Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
 * Licensed under the GNU General Public License v3.
 *--------------------------------------------------------------------------------------------------*/

var PicoZ80Devices = (function () {
    'use strict';

    var CAT = (typeof PICOZ80_DEVICE_CATALOGUE !== 'undefined')
            ? PICOZ80_DEVICE_CATALOGUE : { devices: [], cpu: [] };

    // Operators, described by what they do rather than by their name.
    var OPS = [
        ['BUF',  'Follows the input'],
        ['AND',  'When both are on (AND)'],
        ['OR',   'When either is on (OR)'],
        ['NAND', 'When not both are on (NAND)'],
        ['NOR',  'When neither is on (NOR)'],
        ['XOR',  'When exactly one is on (XOR)'],
        ['XNOR', 'When both or neither (XNOR)']
    ];

    function esc(s) {
        return String(s === undefined || s === null ? '' : s)
            .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
    }

    function hex(v, digits) {
        var s = (v >>> 0).toString(16).toUpperCase();
        while (s.length < (digits || 2)) s = '0' + s;
        return '0x' + s;
    }

    function findType(name) {
        for (var i = 0; i < CAT.devices.length; i++)
            if (CAT.devices[i].name === name) return CAT.devices[i];
        return null;
    }

    // -----------------------------------------------------------------------------------------------
    //  Device table
    // -----------------------------------------------------------------------------------------------

    // isM6502: true for a 6502 board, the string '6809' for a 6809 board (memory mapped like the 6502,
    // with its own cpu.* pins), false/undefined for a Z80.
    // exclude: device types this partition's persona cannot take (the 6809 Dragon persona's DRAGONFDC is the
    // WD2797 already), left out of the Add list.
    function renderDeviceSection(containerId, deviceArr, isM6502, exclude) {
        var id = containerId + '-panel';
        var prefix = prefixOf(containerId);
        setCpu(prefix, isM6502);
        excludeTypes[prefix] = exclude || [];
        var html = '<div class="cfg-section cfg-devpanel">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-microchip"></i> Devices ';
        html += '<i class="fa fa-chevron-down"></i></h4></div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in"><div class="panel-body">';

        html += '<p class="text-muted" style="font-size:12px;">Chips you can add to any machine. ';
        html += 'Adding one wires it up for you - every input is connected and its interrupt line is ';
        html += 'joined to the CPU, so what you get always works.';
        if (is6809(prefix)) {
            html += ' On a 6809 a chip is decoded in memory (there is no I/O space); its interrupt output ';
            html += 'pulls the CPU\'s IRQ line (or FIRQ / NMI, rewired under Connections), which your code ';
            html += 'services by polling the chip - the Z80 parts\' vectored interrupt mode is not available.';
        } else if (isM6502) {
            html += ' On a 6502 a chip is decoded in memory (there is no I/O space); its interrupt output ';
            html += 'pulls the CPU\'s IRQ line, which your code services by polling the chip - the Z80 ';
            html += 'parts\' vectored interrupt mode needs an acknowledge cycle a 6502 does not have.';
        }
        html += '</p>';

        html += '<div class="table-responsive">';
        html += '<table class="table table-condensed table-bordered cfg-table" data-section="device">';
        html += '<thead><tr>';
        html += '<th class="cfg-enable-col" title="Enable this device">En</th>';
        html += '<th title="Which chip">Device</th>';
        html += '<th title="Name used to refer to this chip when wiring it">Name</th>';
        html += '<th title="Which address space the chip is decoded in">Space</th>';
        html += '<th title="First address the chip responds to">Address</th>';
        html += '<th title="How many addresses the chip uses">Size</th>';
        html += '<th class="cfg-adv" title="Assert bus acknowledge while this chip has the bus">BusAck</th>';
        html += '<th class="cfg-adv" title="Most bytes moved before letting the CPU back in">Max burst</th>';
        html += '<th></th></tr></thead><tbody>';

        if (deviceArr) {
            for (var i = 0; i < deviceArr.length; i++)
                html += renderDeviceRow(deviceArr[i], prefix);
        }

        html += '</tbody></table></div>';
        html += '<div class="btn-group">';
        html += '<button type="button" class="btn btn-success btn-xs dropdown-toggle" data-toggle="dropdown">';
        html += '<i class="fa fa-plus"></i> Add Device <span class="caret"></span></button>';
        html += '<ul class="dropdown-menu" role="menu">';
        for (var d = 0; d < CAT.devices.length; d++) {
            if (!typeFits(CAT.devices[d], prefix)) continue;      // not available on this CPU's bus.
            html += '<li><a href="#" data-action="add-device" data-devtype="' + esc(CAT.devices[d].name) + '">';
            html += '<strong>' + esc(CAT.devices[d].title) + '</strong><br>';
            html += '<small class="text-muted">' + esc(CAT.devices[d].blurb) + '</small></a></li>';
        }
        if (CAT.devices.length === 0)
            html += '<li><a href="#" class="text-muted">This firmware has no devices built in</a></li>';
        html += '</ul></div>';
        html += ' <button type="button" class="btn btn-default btn-xs" data-action="toggle-advanced">';
        html += '<i class="fa fa-cog"></i> Advanced</button>';

        html += '</div></div></div></div>';
        $('#' + containerId).html(html);
        $('#' + containerId).find('.cfg-adv').hide();
        bindDeviceEvents(containerId);
    }

    function renderDeviceRow(dev, prefix) {
        var type = findType(dev.name) || { name: dev.name, title: dev.name, size: 1, space: 'IO' };
        var rowIs6502 = is6502(prefix);
        var chk  = (dev.enable === undefined || dev.enable === 1) ? ' checked' : '';
        var html = '<tr data-devtype="' + esc(dev.name) + '">';

        html += '<td class="cfg-enable-col"><input type="checkbox" data-field="enable"' + chk + '></td>';
        html += '<td><span class="cfg-devname" title="' + esc(type.blurb || '') + '">' +
                esc(type.title || dev.name) + '</span></td>';
        html += '<td><input type="text" class="form-control input-sm" data-field="id" value="' +
                esc(dev.id || '') + '" data-prev="' + esc(dev.id || '') +
                '" style="width:80px;font-size:11px;"></td>';
        html += '<td><select data-field="type" style="width:70px;font-size:11px;"' + (rowIs6502 ? ' disabled' : '') + '>';
        if (!rowIs6502)
            html += '<option value="IO"' + (dev.type !== 'MEMORY' ? ' selected' : '') + '>I/O</option>';
        html += '<option value="MEMORY"' + (rowIs6502 || dev.type === 'MEMORY' ? ' selected' : '') + '>Memory</option>';
        html += '</select></td>';
        html += '<td><input type="text" class="form-control input-sm cfg-hex" data-field="addr" value="' +
                hex(dev.addr || 0, 4) + '" style="width:80px;font-size:11px;"></td>';
        html += '<td><input type="text" class="form-control input-sm" data-field="size" value="' +
                (dev.size || type.size || 1) + '" style="width:55px;font-size:11px;"></td>';
        html += '<td class="cfg-adv"><input type="checkbox" data-field="busack"' +
                (dev.busack === 0 ? '' : ' checked') + '></td>';
        html += '<td class="cfg-adv"><input type="text" class="form-control input-sm" data-field="maxburst" value="' +
                (dev.maxburst === undefined ? 4096 : dev.maxburst) + '" style="width:70px;font-size:11px;"></td>';
        html += '<td style="white-space:nowrap;">';
        if (type.fields && type.fields.length)
            html += '<button type="button" class="btn btn-default btn-xs" data-action="toggle-settings" ' +
                    'title="Settings for this chip"><i class="fa fa-sliders"></i></button> ';
        html += '<button type="button" class="btn btn-danger btn-xs" data-action="remove-device" ' +
                'title="Remove this device"><i class="fa fa-times"></i></button></td>';
        html += '</tr>';
        if (type.fields && type.fields.length)
            html += renderSettingsRow(dev, type);
        return html;
    }

    // -----------------------------------------------------------------------------------------------
    //  Per-device settings: the keys the chip's firmware Init reads from the device object (station
    //  numbers, disc images, clock rates...). Declared in the catalogue, so the GUI knows nothing of
    //  the chips themselves. Stored on the row as data-field="set-<key>".
    // -----------------------------------------------------------------------------------------------
    var FDC_KINDS = [['auto', 'by extension'], ['ssd', 'DFS single sided (.ssd)'], ['dsd', 'DFS double sided, interleaved (.dsd)'],
                     ['mmb', 'disc in an MMB bundle (file:n)'], ['adf', 'ADFS S/M/L side after side (.adf)'],
                     ['adl', 'ADFS L interleaved (.adl)'], ['dds', 'DDFS single sided'], ['ddd', 'DDFS double sided']];
    var FDC_SLOTS = ['Drive 0, side A', 'Drive 0, side B', 'Drive 1, side A', 'Drive 1, side B'];

    function renderSettingsRow(dev, type) {
        var html = '<tr class="cfg-devsettings" data-settings-for="' + esc(dev.id || '') + '" style="display:none;background:#f9f9f9;">';
        html += '<td></td><td colspan="8"><div style="display:flex;flex-wrap:wrap;gap:8px 18px;font-size:11px;">';
        for (var i = 0; i < type.fields.length; i++) {
            var f = type.fields[i];
            var val = (dev[f.key] !== undefined) ? dev[f.key] : f.default;
            if (f.type === 'drives') {
                // The catalogue may name the slots and image kinds (the 6809 WD2797); the Acorn
                // controllers take the BBC lists.
                var drives = Array.isArray(dev.drives) ? dev.drives : [];
                var slots = f.slots || FDC_SLOTS, kinds = f.kinds || FDC_KINDS;
                for (var d = 0; d < slots.length; d++) {
                    var slot = drives[d] || {};
                    html += '<label style="display:flex;align-items:center;gap:4px;">' + esc(slots[d]) +
                            ' <input type="text" data-field="set-drives-' + d + '-file" value="' + esc(slot.file || '') +
                            '" placeholder="dsk/..." style="width:170px;font-size:11px;">';
                    html += '<select data-field="set-drives-' + d + '-type" style="font-size:11px;">';
                    for (var k = 0; k < kinds.length; k++)
                        html += '<option value="' + kinds[k][0] + '"' + ((slot.type || 'auto') === kinds[k][0] ? ' selected' : '') + '>' +
                                esc(kinds[k][1]) + '</option>';
                    html += '</select></label>';
                }
                continue;
            }
            html += '<label style="display:flex;align-items:center;gap:4px;">' + esc(f.label) + ' ';
            if (f.type === 'enum') {
                html += '<select data-field="set-' + esc(f.key) + '" data-numeric="' + (typeof f.values[0][0] === 'number' ? '1' : '0') + '" style="font-size:11px;">';
                for (var v = 0; v < f.values.length; v++)
                    html += '<option value="' + esc(String(f.values[v][0])) + '"' + (String(val) === String(f.values[v][0]) ? ' selected' : '') + '>' +
                            esc(f.values[v][1]) + '</option>';
                html += '</select>';
            } else {
                html += '<input type="text" data-field="set-' + esc(f.key) + '" data-numeric="' + (f.type === 'number' ? '1' : '0') +
                        '" value="' + esc(val === undefined || val === null ? '' : String(val)) + '" style="width:' +
                        (f.type === 'number' ? '70' : '150') + 'px;font-size:11px;">';
            }
            html += '</label>';
        }
        html += '</div></td></tr>';
        return html;
    }

    // Read a row's settings back into the device object (only keys the user set or that differ from the
    // catalogue default are written, so a config stays as small as the firmware's defaults allow).
    function collectSettings($row, o) {
        var type = findType(o.name);
        if (!type || !type.fields) return;
        var $s = $row.next('tr.cfg-devsettings');
        if (!$s.length) return;
        for (var i = 0; i < type.fields.length; i++) {
            var f = type.fields[i];
            if (f.type === 'drives') {
                var drives = [];
                for (var d = 0; d < (f.slots || FDC_SLOTS).length; d++) {
                    var file = ($s.find('[data-field="set-drives-' + d + '-file"]').val() || '').trim();
                    var kind = $s.find('[data-field="set-drives-' + d + '-type"]').val() || 'auto';
                    drives.push(file ? { file: file, type: kind } : { enable: 0, file: '' });
                }
                while (drives.length && drives[drives.length - 1].enable === 0) drives.pop();
                if (drives.length) o.drives = drives;
                continue;
            }
            var $f = $s.find('[data-field="set-' + f.key + '"]');
            if (!$f.length) continue;
            var raw = ($f.val() || '').trim();
            if (raw === '') continue;
            var val = ($f.data('numeric') === 1 || $f.data('numeric') === '1') ? Number(raw) : raw;
            if (f.default !== undefined && String(val) === String(f.default)) continue;
            o[f.key] = val;
        }
    }

    function bindDeviceEvents(containerId) {
        var $c = $('#' + containerId);

        $c.off('click.cfgset');
        $c.on('click.cfgset', '[data-action="toggle-settings"]', function () {
            $(this).closest('tr').next('tr.cfg-devsettings').toggle();
        });

        $c.off('click.cfgdev').on('click.cfgdev', '[data-action="add-device"]', function (e) {
            e.preventDefault();
            addDevice($(this).data('devtype'), prefixOfEl(this));
            return false;
        });

        $c.on('click.cfgdev', '[data-action="remove-device"]', function () {
            var prefix = prefixOfEl(this);
            var $row   = $(this).closest('tr');
            var id     = $row.find('[data-field="id"]').val();
            removeDevice(id, prefix);
            $row.remove();
        });

        $c.on('click.cfgdev', '[data-action="toggle-advanced"]', function () {
            $('.cfg-adv').toggle();
        });

        // Any address change re-checks for clashes.
        $c.on('change.cfgdev', '[data-field="addr"],[data-field="size"],[data-field="type"]', function () {
            validateDevices(prefixOfEl(this));
        });

        // Renaming a device has to carry its wires with it.  Adding a device ties off all of its inputs
        // and chains its interrupt, and every one of those links names the device by its id - so without
        // this a rename silently orphans them and they reappear as "(missing)" destinations.
        $c.on('change.cfgdev', '[data-field="id"]', function () {
            var prefix = prefixOfEl(this);
            var $inp   = $(this);
            var oldId  = $inp.data('prev') || '';
            var newId  = ($inp.val() || '').trim();

            if (newId === oldId)
                return;

            // An id has to be unique and usable in a "dev.PIN" reference.
            if (newId === '' || /[.\s]/.test(newId) || idTaken(newId, this, prefix)) {
                $inp.val(oldId);
                return;
            }

            renameDevice(oldId, newId, prefix);
            $inp.data('prev', newId);
            renderInterlinkRows(prefix);
            validateDevices(prefix);
        });
    }

    // A free address for a new device: start at the chip's usual address and step until nothing else
    // in the memory, I/O or device tables is using the range.
    function suggestAddress(type, prefix) {
        var want = typeAddr(type, prefix);
        var size = type.size || 1;
        var used = [];

        $devRows(prefix).each(function () {
            var a = parseInt($(this).find('[data-field="addr"]').val(), 16);
            var s = parseInt($(this).find('[data-field="size"]').val(), 10) || 1;
            if (!isNaN(a)) used.push([a, a + s - 1]);
        });

        for (var tries = 0; tries < 4096; tries++) {
            var base = (want + tries) & 0xFFFF;
            var ok = true;
            for (var i = 0; i < used.length; i++) {
                if (base + size - 1 >= used[i][0] && base <= used[i][1]) { ok = false; break; }
            }
            if (ok) return base;
        }
        return want;
    }

    function uniqueId(stem, prefix) {
        var n = 0, id, taken;
        do {
            id = stem + n;
            taken = false;
            $devRows(prefix).each(function () {
                if ($(this).find('[data-field="id"]').val() === id) taken = true;
            });
            n++;
        } while (taken && n < 32);
        return id;
    }

    // -----------------------------------------------------------------------------------------------
    //  Adding a device: this is where the "always leaves something that works" rule is enforced.
    // -----------------------------------------------------------------------------------------------

    function addDevice(devType, prefix) {
        var type = findType(devType);
        if (!type) return;

        var stem = devType.replace(/^Z80/, '').toLowerCase().substring(0, 3);
        var dev = {
            name:   devType,
            id:     uniqueId(stem, prefix),
            enable: 1,
            type:   is6502(prefix) ? 'MEMORY' : (type.space || 'IO'),
            addr:   suggestAddress(type, prefix),
            size:   type.size || 1,
            busack: 1,
            maxburst: 4096
        };

        $('#' + prefix + '-device table[data-section="device"] tbody').append(renderDeviceRow(dev, prefix));
        autoWire(dev, type, prefix);
        renderInterlinkRows(prefix);
        validateDevices(prefix);
    }

    // Tie every input off, chain the interrupt, and connect the obvious things.
    function autoWire(dev, type, prefix) {
        var links = getInterlink(prefix);

        function alreadyDriven(ref) {
            for (var i = 0; i < links.length; i++) if (links[i].dst === ref) return true;
            return false;
        }

        for (var p = 0; p < type.pins.length; p++) {
            var pin = type.pins[p];
            var ref = dev.id + '.' + pin.name;

            if (pin.dir !== 'in' || alreadyDriven(ref)) continue;

            if (pin.name === 'BAI') {
                links.push({ dst: ref, src: [is6502(prefix) ? '1' : 'cpu.BUSACK'], name: 'bus acknowledge' });
            } else if (pin.name === 'IEI' && is6502(prefix)) {
                links.push({ dst: ref, src: ['1'], name: 'no interrupt chain on a ' + (is6809(prefix) ? '6809' : '6502') });
            } else if (pin.name === 'IEI') {
                // Append to the end of the interrupt priority chain.
                var last = lastIeo(links, prefix, dev.id);
                links.push({ dst: ref, src: [last || '1'], name: 'interrupt priority' });
            } else {
                links.push({ dst: ref, src: [pin.idle ? '1' : '0'] });
            }
        }

        // 6502 board chips from the Acorn engines: the floppy controllers' INTRQ/DRQ (active high) reach
        // /NMI through a NOR, exactly the BBC's gate; the Econet ADLC's open-drain IRQ goes to /NMI as on
        // the BBC. Both are what the Acorn ROMs expect.
        // The 6809 WD2797 starts the DragonDOS way: INTRQ through the same NOR to /NMI (DRQ is left for the
        // board - polled, or to /FIRQ or /HALT as its design has it).
        if (is6502(prefix) && (type.name === 'WD1770' || type.name === 'I8271' || type.name === 'MC6854' || type.name === 'WD2797')) {
            var nmi = null;
            for (var n = 0; n < links.length; n++) if (links[n].dst === 'cpu.NMI') nmi = links[n];
            if (type.name === 'MC6854') {
                if (!nmi) links.push({ dst: 'cpu.NMI', op: 'AND', src: [dev.id + '.IRQ'], name: 'NMI sources' });
                else if (nmi.src.indexOf(dev.id + '.IRQ') < 0) { nmi.src.push(dev.id + '.IRQ'); nmi.op = 'AND'; }
            } else {
                var outs = (type.name === 'WD1770') ? [dev.id + '.INTRQ', dev.id + '.DRQ']
                         : (type.name === 'WD2797') ? [dev.id + '.INTRQ'] : [dev.id + '.INT'];
                if (!nmi) links.push({ dst: 'cpu.NMI', op: 'NOR', src: outs, name: 'floppy controller to NMI' });
                else { nmi.op = 'NOR'; for (var q = 0; q < outs.length; q++) if (nmi.src.indexOf(outs[q]) < 0) nmi.src.push(outs[q]); }
            }
            setInterlink(prefix, links);
            return;
        }

        // Join this chip's interrupt output to the CPU, wire-ANDed with any others (open drain).
        // Most chips call the pin INT; the 68B50 ACIA calls its interrupt IRQ, so accept either.
        var intRef = null;
        for (var q = 0; q < type.pins.length; q++)
            if ((type.pins[q].name === 'INT' || type.pins[q].name === 'IRQ') && type.pins[q].dir === 'out')
                intRef = dev.id + '.' + type.pins[q].name;

        if (intRef) {
            var cpuInt = null;
            var cpuIntName = cpuIntRef(prefix);
            for (var i = 0; i < links.length; i++) if (links[i].dst === cpuIntName) cpuInt = links[i];
            if (!cpuInt) {
                links.push({ dst: cpuIntName, op: 'AND', src: [intRef], name: 'interrupt sources' });
            } else if (cpuInt.src.indexOf(intRef) < 0) {
                cpuInt.src.push(intRef);
                cpuInt.op = 'AND';
            }
        }

        setInterlink(prefix, links);
    }

    // The IEO of the device currently last in the interrupt chain, so a new device can be appended.
    // The IEO to chain a new device's IEI onto - never its OWN, which would make it its own predecessor
    // and drop it out of the daisy chain (the firmware places a device only once whoever is above it has
    // been placed, so a self-loop is never placed at all).
    function lastIeo(links, prefix, exceptId) {
        var candidates = [];
        $devRows(prefix).each(function () {
            var id   = $(this).find('[data-field="id"]').val();
            var type = findType($(this).data('devtype'));
            if (!type || (exceptId !== undefined && id === exceptId)) return;
            for (var p = 0; p < type.pins.length; p++)
                if (type.pins[p].name === 'IEO') candidates.push(id + '.IEO');
        });

        // Pick the IEO which nothing else already consumes.
        for (var c = candidates.length - 1; c >= 0; c--) {
            var used = false;
            for (var i = 0; i < links.length; i++)
                if (links[i].src && links[i].src.indexOf(candidates[c]) >= 0) used = true;
            if (!used) return candidates[c];
        }
        return null;
    }

    // Removing a device takes its wires with it and repairs anything it was driving.
    // Rewrite every interlink reference to a renamed device, on both sides of the wire and through the
    // "!" inversion prefix.  Mirrors removeDevice() below, which drops those same references.
    function renameDevice(oldId, newId, prefix) {
        var links = getInterlink(prefix);

        for (var i = 0; i < links.length; i++) {
            var l = links[i];

            if (l.dst && l.dst.indexOf(oldId + '.') === 0)
                l.dst = newId + l.dst.substring(oldId.length);

            if (l.src) {
                for (var s = 0; s < l.src.length; s++) {
                    var neg  = (l.src[s].charAt(0) === '!');
                    var term = neg ? l.src[s].substring(1) : l.src[s];
                    if (term.indexOf(oldId + '.') === 0)
                        l.src[s] = (neg ? '!' : '') + newId + term.substring(oldId.length);
                }
            }
        }
    }

    // Is this id already used by another device row?
    function idTaken(id, exceptEl, prefix) {
        var taken = false;
        $devRows(prefix).each(function () {
            var $i = $(this).find('[data-field="id"]');
            if ($i.get(0) !== exceptEl && $i.val() === id) taken = true;
        });
        return taken;
    }

    function removeDevice(id, prefix) {
        var links = getInterlink(prefix);
        var kept  = [];

        for (var i = 0; i < links.length; i++) {
            var l = links[i];
            if (l.dst && l.dst.indexOf(id + '.') === 0) continue;          // Its own inputs.

            if (l.src) {
                var src = [];
                for (var s = 0; s < l.src.length; s++) {
                    var term = l.src[s].replace(/^!/, '');
                    if (term.indexOf(id + '.') !== 0) src.push(l.src[s]);
                }
                if (src.length === 0) {
                    // Nothing left driving this input - fall back to a safe constant.
                    l.src = ['0'];
                    delete l.op;
                } else {
                    l.src = src;
                    if (src.length < 2) delete l.op;
                }
            }
            kept.push(l);
        }
        setInterlink(prefix, kept);
        renderInterlinkRows(prefix);
    }

    // -----------------------------------------------------------------------------------------------
    //  Interlink
    // -----------------------------------------------------------------------------------------------

    // Which CPU each partition's board has, keyed by the container prefix. A 6502 has no I/O space, no
    // bus-request handshake and no interrupt acknowledge cycle: devices decode in memory, Z80-bus-only
    // chips (the DMA) are not offered, the cpu.* pins are the 6502's, and interrupts join cpu.IRQ.
    // A 6809 board follows the 6502 rules (is6502() is true for it - memory decode, no BUSACK, no
    // interrupt chain) with its own cpu.* pins. The firmware builds only the DEV_BUS_ANY devices on a
    // 6809 (the Z80-bus and Acorn-engine chips are #ifdef'd to their CPUs), so only a device whose
    // bus list names both z80 and 6502 is offered there.
    var cpu6502 = {};
    var cpu6809 = {};
    function setCpu(prefix, kind) {
        cpu6502[prefix] = !!kind;
        cpu6809[prefix] = (kind === '6809');
    }
    function is6502(prefix) { return !!cpu6502[prefix]; }
    function is6809(prefix) { return !!cpu6809[prefix]; }
    function cpuPins(prefix) {
        if (is6809(prefix)) return CAT.cpu6809 || [];
        return is6502(prefix) ? (CAT.cpu6502 || []) : (CAT.cpu || []);
    }
    function cpuIntRef(prefix) { return is6502(prefix) ? 'cpu.IRQ' : 'cpu.INT'; }
    var excludeTypes = {};
    function typeFits(type, prefix) {
        if ((excludeTypes[prefix] || []).indexOf(type.name) >= 0) return false;
        var bus = type.bus || ['z80', '6502'];
        if (is6809(prefix)) return bus.indexOf('6809') >= 0 || (bus.indexOf('z80') >= 0 && bus.indexOf('6502') >= 0);
        return bus.indexOf(is6502(prefix) ? '6502' : 'z80') >= 0;
    }
    function typeAddr(type, prefix) {
        if (is6502(prefix) && type.addr6502 !== undefined) return type.addr6502;
        return type.addr || 0;
    }

    // One interlink model per partition, keyed by the container prefix ("cfg-p1", "cfg-p2").
    var models = {};

    function prefixOf(containerId) {
        return String(containerId).replace(/-(device|interlink)$/, '');
    }

    // Work out which partition an event came from by walking up to the section container.
    function prefixOfEl(el) {
        var $c = $(el).closest('[id$="-device"],[id$="-interlink"]');
        return $c.length ? prefixOf($c.attr('id')) : 'cfg-p1';
    }

    function getInterlink(prefix) {
        if (!models[prefix]) models[prefix] = [];
        return models[prefix];
    }
    function setInterlink(prefix, l) { models[prefix] = l; }

    function $devRows(prefix) { return $('#' + prefix + '-device table[data-section="device"] tbody tr').not('.cfg-devsettings'); }
    function $ilBody(prefix)  { return $('#' + prefix + '-interlink table[data-section="interlink"] tbody'); }

    // Every pin currently available, as {ref, label, dir}.
    function allPins(prefix) {
        var out = [];
        $devRows(prefix).each(function () {
            var id   = $(this).find('[data-field="id"]').val();
            var type = findType($(this).data('devtype'));
            if (!type) return;
            for (var p = 0; p < type.pins.length; p++) {
                out.push({
                    ref:   id + '.' + type.pins[p].name,
                    label: type.pins[p].label,
                    owner: type.title || type.name,
                    dir:   type.pins[p].dir
                });
            }
        });
        var cp = cpuPins(prefix);
        for (var c = 0; c < cp.length; c++) {
            out.push({ ref: 'cpu.' + cp[c].name, label: cp[c].label, owner: 'CPU', dir: cp[c].dir });
        }
        // Pins published by interface cards (the FDCs, the CMT, ...).  These are not devices you add or
        // remove here - the card is enabled with its driver - but its wires are real and are exactly what
        // a device often needs to see, e.g. an FDC's DRQ driving a DMA's RDY.  They are always offered,
        // since whether the card is present is a driver question this panel cannot answer.
        var cards = CAT.cards || [];
        for (var k = 0; k < cards.length; k++) {
            for (var q = 0; q < cards[k].pins.length; q++) {
                out.push({
                    ref:   cards[k].id + '.' + cards[k].pins[q].name,
                    label: cards[k].pins[q].label,
                    owner: cards[k].title + ' card',
                    dir:   cards[k].pins[q].dir,
                    card:  true
                });
            }
        }
        return out;
    }

    function renderInterlinkSection(containerId, linkArr, isM6502) {
        if (isM6502 !== undefined) setCpu(prefixOf(containerId), isM6502);
        var id = containerId + '-panel';
        var html = '<div class="cfg-section cfg-devpanel">';
        html += '<div class="panel panel-info">';
        html += '<div class="panel-heading" data-toggle="collapse" data-target="#' + id + '">';
        html += '<h4 class="panel-title"><i class="fa fa-random"></i> Connections ';
        html += '<i class="fa fa-chevron-down"></i></h4></div>';
        html += '<div id="' + id + '" class="panel-collapse collapse in"><div class="panel-body">';

        html += '<p class="text-muted" style="font-size:12px;">How the chips are wired to each other ';
        html += 'and to the CPU. An input can be connected to one thing only. Use <em>Always on</em> or ';
        html += '<em>Always off</em> for anything a design does not use.</p>';

        html += '<div class="table-responsive">';
        html += '<table class="table table-condensed table-bordered cfg-table" data-section="interlink">';
        html += '<thead><tr>';
        html += '<th class="cfg-enable-col">En</th>';
        html += '<th title="What is connected">Source</th>';
        html += '<th title="How several sources combine">Combine</th>';
        html += '<th title="What it is connected to">Destination</th>';
        html += '<th title="Optional label">Note</th>';
        html += '<th></th></tr></thead><tbody id="' + containerId + '-rows"></tbody></table></div>';

        html += '<button type="button" class="btn btn-success btn-xs" data-action="add-link">';
        html += '<i class="fa fa-plus"></i> Add Connection</button>';
        html += ' <span class="cfg-link-warn text-warning" style="font-size:11px;margin-left:8px;"></span>';

        html += '</div></div></div></div>';
        $('#' + containerId).html(html);

        setInterlink(prefixOf(containerId), (linkArr || []).slice());
        renderInterlinkRows(prefixOf(containerId));
        bindInterlinkEvents(containerId);
    }

    // Option text for a pin picker.  "dma0.RDY - Transfer request from the peripheral": the reference
    // first, because that is what the user is looking for and what the config file and the docs use, then
    // the plain-English description.  The chip's title goes in the tooltip rather than the text, where it
    // pushed the useful part off the end of a 250px select.
    function pinOptionText(pin) {
        return pin.ref + ' — ' + pin.label;
    }

    function renderInterlinkRows(prefix) {
        var $body = $ilBody(prefix);
        if ($body.length === 0) return;

        var model = getInterlink(prefix);
        var pins  = allPins(prefix);
        var html  = '';

        for (var i = 0; i < model.length; i++) {
            var l   = model[i];
            var src = l.src || [];
            html += '<tr data-idx="' + i + '">';
            html += '<td class="cfg-enable-col"><input type="checkbox" data-field="enable"' +
                    (l.enable === 0 ? '' : ' checked') + '></td>';

            // Sources.
            html += '<td>';
            for (var s = 0; s < src.length; s++) {
                var inv  = src[s].charAt(0) === '!';
                var term = inv ? src[s].substring(1) : src[s];
                html += '<div style="margin-bottom:2px;white-space:nowrap;">';
                html += '<select data-field="src" data-si="' + s + '" style="width:250px;font-size:11px;">';
                html += '<option value="0"' + (term === '0' ? ' selected' : '') + '>Always off (0)</option>';
                html += '<option value="1"' + (term === '1' ? ' selected' : '') + '>Always on (1)</option>';
                for (var p = 0; p < pins.length; p++) {
                    if (pins[p].dir === 'in') continue;                 // Only outputs can be a source.
                    html += '<option value="' + esc(pins[p].ref) + '" title="' + esc(pins[p].owner || '') + '"' +
                            (term === pins[p].ref ? ' selected' : '') + '>' + esc(pinOptionText(pins[p])) +
                            '</option>';
                }
                if (term !== '0' && term !== '1' && !pinExists(pins, term))
                    html += '<option value="' + esc(term) + '" selected>' + esc(term) + ' (missing)</option>';
                html += '</select> ';
                html += '<label style="font-weight:normal;font-size:11px;"><input type="checkbox" ' +
                        'data-field="invert" data-si="' + s + '"' + (inv ? ' checked' : '') + '> invert</label>';
                if (src.length > 1)
                    html += ' <a href="#" data-action="del-src" data-si="' + s + '" title="Remove"><i class="fa fa-minus-circle"></i></a>';
                html += '</div>';
            }
            html += '<a href="#" data-action="add-src" style="font-size:11px;"><i class="fa fa-plus"></i> another input</a>';
            html += '</td>';

            // Operator - only meaningful with two or more sources.
            html += '<td>';
            if (src.length > 1) {
                html += '<select data-field="op" style="width:190px;font-size:11px;">';
                for (var o = 0; o < OPS.length; o++) {
                    if (OPS[o][0] === 'BUF') continue;
                    html += '<option value="' + OPS[o][0] + '"' +
                            ((l.op || 'OR') === OPS[o][0] ? ' selected' : '') + '>' + esc(OPS[o][1]) + '</option>';
                }
                html += '</select>';
            } else {
                html += '<span class="text-muted" style="font-size:11px;">direct</span>';
            }
            html += '</td>';

            // Destination - inputs only, and one driver per input.
            html += '<td><select data-field="dst" style="width:250px;font-size:11px;">';
            for (var q = 0; q < pins.length; q++) {
                if (pins[q].dir === 'out') continue;                    // Only inputs can be driven.
                var clash = drivenElsewhere(pins[q].ref, i, prefix);
                html += '<option value="' + esc(pins[q].ref) + '" title="' + esc(pins[q].owner || '') + '"' +
                        (l.dst === pins[q].ref ? ' selected' : '') + (clash ? ' disabled' : '') + '>' +
                        esc(pinOptionText(pins[q])) + (clash ? ' (already connected)' : '') + '</option>';
            }
            if (l.dst && !pinExists(pins, l.dst))
                html += '<option value="' + esc(l.dst) + '" selected>' + esc(l.dst) + ' (missing)</option>';
            html += '</select></td>';

            html += '<td><input type="text" class="form-control input-sm" data-field="name" value="' +
                    esc(l.name || '') + '" style="width:120px;font-size:11px;"></td>';
            html += '<td><button type="button" class="btn btn-danger btn-xs" data-action="remove-link">' +
                    '<i class="fa fa-times"></i></button></td>';
            html += '</tr>';
        }
        $body.html(html);
        checkUnconnected(prefix);
    }

    function pinExists(pins, ref) {
        for (var i = 0; i < pins.length; i++) if (pins[i].ref === ref) return true;
        return false;
    }

    function drivenElsewhere(ref, exceptIdx, prefix) {
        var model = getInterlink(prefix);
        for (var i = 0; i < model.length; i++)
            if (i !== exceptIdx && model[i].dst === ref) return true;
        return false;
    }

    // Warn about inputs nothing drives - they read their idle level, which is rarely intended.
    function checkUnconnected(prefix) {
        var pins  = allPins(prefix);
        var model = getInterlink(prefix);
        var missing = [];

        for (var i = 0; i < pins.length; i++) {
            if (pins[i].dir !== 'in' || pins[i].ref.indexOf('cpu.') === 0) continue;
            var driven = false;
            for (var l = 0; l < model.length; l++)
                if (model[l].dst === pins[i].ref) driven = true;
            if (!driven) missing.push(pins[i].ref);
        }

        var $w = $('#' + prefix + '-interlink .cfg-link-warn');
        if (missing.length) {
            $w.html('<i class="fa fa-exclamation-triangle"></i> Not connected: ' +
                    esc(missing.join(', ')) + ' — each will read its resting level.');
        } else {
            $w.html('');
        }
    }

    function bindInterlinkEvents(containerId) {
        var $c = $('#' + containerId);

        $c.off('click.cfgil change.cfgil');

        $c.on('click.cfgil', '[data-action="add-link"]', function () {
            var prefix = prefixOfEl(this);
            getInterlink(prefix).push({ enable: 1, dst: '', src: ['0'] });
            renderInterlinkRows(prefix);
        });

        $c.on('click.cfgil', '[data-action="remove-link"]', function () {
            var prefix = prefixOfEl(this);
            var idx    = parseInt($(this).closest('tr').data('idx'), 10);
            getInterlink(prefix).splice(idx, 1);
            renderInterlinkRows(prefix);
        });

        $c.on('click.cfgil', '[data-action="add-src"]', function (e) {
            e.preventDefault();
            var prefix = prefixOfEl(this);
            var model  = getInterlink(prefix);
            var idx    = parseInt($(this).closest('tr').data('idx'), 10);
            harvestRow(idx, prefix);
            model[idx].src.push('0');
            if (model[idx].src.length > 1 && !model[idx].op)
                model[idx].op = 'OR';
            renderInterlinkRows(prefix);
            return false;
        });

        $c.on('click.cfgil', '[data-action="del-src"]', function (e) {
            e.preventDefault();
            var prefix = prefixOfEl(this);
            var model  = getInterlink(prefix);
            var $tr    = $(this).closest('tr');
            var idx    = parseInt($tr.data('idx'), 10);
            var si     = parseInt($(this).data('si'), 10);
            harvestRow(idx, prefix);
            model[idx].src.splice(si, 1);
            if (model[idx].src.length < 2) delete model[idx].op;
            renderInterlinkRows(prefix);
            return false;
        });

        $c.on('change.cfgil', 'select,input', function () {
            var prefix = prefixOfEl(this);
            var idx    = parseInt($(this).closest('tr').data('idx'), 10);
            if (!isNaN(idx)) harvestRow(idx, prefix);
            renderInterlinkRows(prefix);
        });
    }

    // Read one row's widgets back into the model.
    function harvestRow(idx, prefix) {
        var $tr = $ilBody(prefix).find('tr[data-idx="' + idx + '"]');
        var l   = getInterlink(prefix)[idx];
        if (!$tr.length || !l) return;

        l.enable = $tr.find('[data-field="enable"]').is(':checked') ? 1 : 0;
        l.dst    = $tr.find('[data-field="dst"]').val() || '';
        l.name   = $tr.find('[data-field="name"]').val() || '';

        var src = [];
        $tr.find('[data-field="src"]').each(function () {
            var si  = $(this).data('si');
            var inv = $tr.find('[data-field="invert"][data-si="' + si + '"]').is(':checked');
            src.push((inv ? '!' : '') + $(this).val());
        });
        l.src = src;

        if (src.length > 1) l.op = $tr.find('[data-field="op"]').val() || 'OR';
        else delete l.op;
    }

    // -----------------------------------------------------------------------------------------------
    //  Validation and collection
    // -----------------------------------------------------------------------------------------------

    function validateDevices(prefix) {
        var seen = [];
        var ok = true;

        $devRows(prefix).each(function () {
            var $r = $(this);
            var a  = parseInt($r.find('[data-field="addr"]').val(), 16);
            var s  = parseInt($r.find('[data-field="size"]').val(), 10) || 1;
            var bad = false;

            if (isNaN(a) || a < 0 || a > 0xFFFF) bad = true;
            for (var i = 0; i < seen.length; i++)
                if (a + s - 1 >= seen[i][0] && a <= seen[i][1]) bad = true;

            seen.push([a, a + s - 1]);
            $r.find('[data-field="addr"]').css('background', bad ? '#f2dede' : '');
            if (bad) ok = false;
        });
        return ok;
    }

    function collectDevice(containerId) {
        var out = [];
        $devRows(prefixOf(containerId)).each(function () {
            var $r = $(this);
            var o  = {
                name:   $r.data('devtype'),
                id:     $r.find('[data-field="id"]').val(),
                enable: $r.find('[data-field="enable"]').is(':checked') ? 1 : 0,
                type:   $r.find('[data-field="type"]').val(),
                addr:   parseInt($r.find('[data-field="addr"]').val(), 16) || 0,
                size:   parseInt($r.find('[data-field="size"]').val(), 10) || 1
            };
            if ($r.find('[data-field="busack"]').length)
                o.busack = $r.find('[data-field="busack"]').is(':checked') ? 1 : 0;
            var mb = parseInt($r.find('[data-field="maxburst"]').val(), 10);
            if (!isNaN(mb)) o.maxburst = mb;
            collectSettings($r, o);
            out.push(o);
        });
        return out;
    }

    function collectInterlink(containerId) {
        var prefix = prefixOf(containerId);
        var model  = getInterlink(prefix);

        for (var i = 0; i < model.length; i++) harvestRow(i, prefix);

        var out = [];
        for (var l = 0; l < model.length; l++) {
            var n = model[l];
            if (!n.dst || !n.src || n.src.length === 0) continue;
            var o = { dst: n.dst, src: n.src.slice() };
            if (n.enable === 0) o.enable = 0;
            if (n.op && n.src.length > 1) o.op = n.op;
            if (n.name) o.name = n.name;
            out.push(o);
        }
        return out;
    }

    return {
        renderDeviceSection:    renderDeviceSection,
        renderInterlinkSection: renderInterlinkSection,
        collectDevice:          collectDevice,
        collectInterlink:       collectInterlink,
        catalogue:              CAT
    };
})();
