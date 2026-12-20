// Master CMOS page (cmos.htm): the pico's virtual Master CMOS/RTC (BBC-Master "cmos": "virtual").
// Data: GET /cmos/get -> {mode, clockSrc, epoch, learned, regs:"<128 hex>"} (the RP2350 INF payload cached by the ESP32).
// Writes: GET /cmos/write?hex=<100 hex> (the 50 settings bytes), /cmos/action?do=..., /cmos/clock?epoch=<n>.
// Byte/bit allocation: the Master 128 MOS set (BeebWiki "CMOS configuration RAM allocation", J.G.Harston):
//   0 station, 1-2 FS station/net, 3-4 PS station/net, 5 FILE (b0-3) / LANG (b4-7), 6-7 ROMs inserted (bit = ROM),
//   8 EDIT (b0-2 mode, b3 TAB, b4 overwrite, b5 returns), 9 telecoms, 10 MODE (b0-2) / shadow (b3) / TV interlace (b4) /
//   TV position (b5-7, -4..3), 11 FDRIVE (b0-2) / SHCAPS b3 / NOCAPS b4 / CAPS b5 / NODIR b6 / FLOPPY b7, 12 DELAY,
//   13 REPEAT, 14 IGNORE char, 15 TUBE b0 / NOIGNORE b1 / BAUD (b2-4) / PRINT (b5-7), 16 shadow(MER) b0 / LOUD b1 /
//   INTUBE b2 / NOSCROLL b3 / BOOT b4 / DATA (b5-7), 17 ANFS, 18 joystick, 19 COUNTRY, 20-29 reserved, 30-45 ROM 0-15, 46-49 user.
var cmosRegs = [], cmosBase = null, cmosTick = null, cmosBusy = false;

function cmosVal(id) { return parseInt($('#' + id).val(), 10) || 0; }
function cmosSetSel(id, v) { $('#' + id).val(String(v)); if ($('#' + id).val() === null) $('#' + id).val(String(v & 0)); }
function cmosByte(n) { return cmosRegs[14 + n] & 0xFF; }
function cmosPut(n, v) { cmosRegs[14 + n] = v & 0xFF; }

function cmosFill(id, n, labels) {
    var o = '';
    for (var i = 0; i < n; i++) o += '<option value="' + i + '">' + i + (labels && labels[i] ? ' - ' + labels[i] : '') + '</option>';
    $('#' + id).html(o);
}

function cmosInitControls() {
    cmosFill('f-mode', 8);
    var tv = ''; for (var p = -4; p <= 3; p++) tv += '<option value="' + (p & 7) + '">' + p + '</option>'; $('#f-tvpos').html(tv);
    cmosFill('f-fdrive', 8, ['6 ms / 80 track', '', '', '', '', '', '', '']);
    cmosFill('f-print', 8, ['sink', 'parallel', 'serial (RS423)', 'user port', 'Econet', '', '', '']);
    cmosFill('f-baud', 8, ['19200 (BAUD 8)', '75', '150', '300', '1200', '2400', '4800', '9600']);
    cmosFill('f-data', 8, ['7 bits even 2 stop', '7 bits odd 2 stop', '7 bits even 1 stop', '7 bits odd 1 stop', '8 bits none 2 stop', '8 bits none 1 stop', '8 bits even 1 stop', '8 bits odd 1 stop']);
    cmosFill('f-lang', 16); cmosFill('f-file', 16);
    cmosFill('f-editmode', 8);
    var r = ''; for (var i = 0; i < 16; i++) r += '<label class="checkbox-inline" style="width:3.4em;margin-left:0;"><input type="checkbox" id="f-rom' + i + '"> ' + i + '</label>'; $('#f-roms').html(r);
    var raw = '';
    for (var b = 0; b < 50; b++) raw += (b % 10 === 0 ? '<span style="color:#888;display:inline-block;width:2.2em;">' + b + '</span>' : '') + '<input type="text" class="cmos-raw" data-b="' + b + '" maxlength="2" style="width:2.4em;text-align:center;margin-right:3px;" title="CMOS byte ' + b + ' (register ' + (14 + b) + ')">' + (b % 10 === 9 ? '<br>' : '');
    $('#cmosRaw').html(raw);
    $('#cmosRaw').on('change', '.cmos-raw', function () {
        var v = parseInt($(this).val(), 16); if (isNaN(v)) v = 0;
        cmosPut(parseInt($(this).attr('data-b'), 10), v);
        cmosRender();
    });
    $('.cmos-form, .form-horizontal').on('change', 'select, input', function () { if (!$(this).hasClass('cmos-raw')) { cmosCollect(); cmosRenderRaw(); } });
}

function cmosRenderRaw() {
    $('.cmos-raw').each(function () { $(this).val(('0' + cmosByte(parseInt($(this).attr('data-b'), 10)).toString(16).toUpperCase()).slice(-2)); });
}

// Fields from the bytes.
function cmosRender() {
    var b5 = cmosByte(5), b8 = cmosByte(8), b10 = cmosByte(10), b11 = cmosByte(11), b15 = cmosByte(15), b16 = cmosByte(16);
    $('#f-station').val(cmosByte(0)); $('#f-fs').val(cmosByte(1)); $('#f-fsnet').val(cmosByte(2)); $('#f-ps').val(cmosByte(3)); $('#f-psnet').val(cmosByte(4));
    $('#f-file').val(b5 & 15); $('#f-lang').val(b5 >> 4);
    for (var i = 0; i < 16; i++) $('#f-rom' + i).prop('checked', ((i < 8 ? cmosByte(6) >> i : cmosByte(7) >> (i - 8)) & 1) === 1);
    $('#f-editmode').val(b8 & 7); $('#f-edittab').prop('checked', (b8 & 8) !== 0); $('#f-editover').prop('checked', (b8 & 16) !== 0); $('#f-editret').prop('checked', (b8 & 32) !== 0);
    $('#f-mode').val(b10 & 7); $('#f-shadow').prop('checked', (b10 & 8) !== 0); $('#f-tvint').val((b10 >> 4) & 1); $('#f-tvpos').val((b10 >> 5) & 7);
    $('#f-fdrive').val(b11 & 7); $('#f-caps').val((b11 & 16) ? 'nocaps' : (b11 & 8) ? 'shcaps' : 'caps'); $('#f-dir').val((b11 >> 6) & 1); $('#f-hard').val((b11 >> 7) & 1);
    $('#f-delay').val(cmosByte(12)); $('#f-repeat').val(cmosByte(13)); $('#f-ignore').val(cmosByte(14));
    $('#f-tube').val(b15 & 1); $('#f-noignore').val((b15 >> 1) & 1); $('#f-baud').val((b15 >> 2) & 7); $('#f-print').val((b15 >> 5) & 7);
    $('#f-mershadow').prop('checked', (b16 & 1) !== 0); $('#f-loud').val((b16 >> 1) & 1); $('#f-intube').val((b16 >> 2) & 1); $('#f-scroll').val((b16 >> 3) & 1); $('#f-boot').val((b16 >> 4) & 1); $('#f-data').val((b16 >> 5) & 7);
    $('#f-country').val(cmosByte(19));
    cmosRenderRaw();
}

// Bytes from the fields (only the decoded ones; the rest stay as the raw grid has them).
function cmosCollect() {
    cmosPut(0, cmosVal('f-station')); cmosPut(1, cmosVal('f-fs')); cmosPut(2, cmosVal('f-fsnet')); cmosPut(3, cmosVal('f-ps')); cmosPut(4, cmosVal('f-psnet'));
    cmosPut(5, (cmosVal('f-lang') << 4) | (cmosVal('f-file') & 15));
    var r6 = 0, r7 = 0;
    for (var i = 0; i < 16; i++) if ($('#f-rom' + i).is(':checked')) { if (i < 8) r6 |= 1 << i; else r7 |= 1 << (i - 8); }
    cmosPut(6, r6); cmosPut(7, r7);
    cmosPut(8, (cmosByte(8) & 0xC0) | (cmosVal('f-editmode') & 7) | ($('#f-edittab').is(':checked') ? 8 : 0) | ($('#f-editover').is(':checked') ? 16 : 0) | ($('#f-editret').is(':checked') ? 32 : 0));
    cmosPut(10, (cmosVal('f-mode') & 7) | ($('#f-shadow').is(':checked') ? 8 : 0) | ((cmosVal('f-tvint') & 1) << 4) | ((cmosVal('f-tvpos') & 7) << 5));
    var caps = $('#f-caps').val();
    cmosPut(11, (cmosVal('f-fdrive') & 7) | (caps === 'shcaps' ? 8 : 0) | (caps === 'nocaps' ? 16 : 0) | ((cmosVal('f-dir') & 1) << 6) | ((cmosVal('f-hard') & 1) << 7));
    cmosPut(12, cmosVal('f-delay')); cmosPut(13, cmosVal('f-repeat')); cmosPut(14, cmosVal('f-ignore'));
    cmosPut(15, (cmosVal('f-tube') & 1) | ((cmosVal('f-noignore') & 1) << 1) | ((cmosVal('f-baud') & 7) << 2) | ((cmosVal('f-print') & 7) << 5));
    cmosPut(16, ($('#f-mershadow').is(':checked') ? 1 : 0) | ((cmosVal('f-loud') & 1) << 1) | ((cmosVal('f-intube') & 1) << 2) | ((cmosVal('f-scroll') & 1) << 3) | ((cmosVal('f-boot') & 1) << 4) | ((cmosVal('f-data') & 7) << 5));
    cmosPut(19, cmosVal('f-country'));
}

function cmosFmt(epoch) {
    var d = new Date(epoch * 1000), p = function (n) { return (n < 10 ? '0' : '') + n; };
    var dow = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
    return dow[d.getUTCDay()] + ' ' + p(d.getUTCDate()) + '/' + p(d.getUTCMonth() + 1) + '/' + d.getUTCFullYear() + ' ' + p(d.getUTCHours()) + ':' + p(d.getUTCMinutes()) + ':' + p(d.getUTCSeconds());
}

function cmosShowClock() {
    if (!cmosBase) return;
    $('#cmosClock').text(cmosFmt(cmosBase.epoch + Math.floor((Date.now() - cmosBase.at) / 1000)));
}

function cmosSrcText(src) {
    return src === 1 ? 'the ESP32 (network time, re-synced every 15 min)' : src === 2 ? 'set by hand (*TIME= or this page) - held until the next boot' : 'free-running from the saved registers (no network time yet)';
}

function cmosLoad(keepEdits) {
    return fetch('/cmos/get', { cache: 'no-store' }).then(function (r) { return r.json(); }).then(function (d) {
        var has = d.mode > 0;
        $('#cmosNone').toggle(!has); $('#cmosPage').toggle(has);
        if (!has) return;
        cmosBase = { epoch: d.epoch, at: Date.now(), src: d.clockSrc };
        cmosShowClock();
        $('#cmosClockSrc').text(cmosSrcText(d.clockSrc));
        $('#cmosModeText').text(d.mode === 1 ? 'Virtual CMOS on a Model B host (no chip to copy).' : d.mode === 3 ? 'Learning: settings bytes are being copied from the host\'s chip as the MOS reads them (' + d.learned + ' so far).' : 'Virtual CMOS in place of the host\'s HD146818.');
        $('#cmosChipBtns').toggle(d.mode >= 2);
        if (!keepEdits) {
            cmosRegs = [];
            for (var i = 0; i < 64; i++) cmosRegs.push(parseInt(d.regs.substr(2 * i, 2), 16));
            cmosRender();
        }
        return d;
    }).catch(function () { $('#cmosMsg').text('No answer from the ESP32.'); });
}

// After a clock change: re-read and say what the clock is now and where it came from.
function cmosClockReport(what, before) {
    cmosLoad(true).then(function (d) {
        if (!d) return;
        var now = cmosFmt(d.epoch), same = before && d.epoch === before.epoch && d.clockSrc === before.clockSrc;
        if (what === 'sync' && d.clockSrc !== 1)
            cmosMsg('The ESP32 has no network time yet (it gets one from any browser visit or the gateway\'s SNTP) - the clock is unchanged: ' + now + '.');
        else
            cmosMsg((what === 'sync' ? 'Clock re-synced from the ESP32: ' : 'Clock set: ') + now + ', source ' + cmosSrcText(d.clockSrc) + '.' + (same && what !== 'sync' ? ' (no change reported yet - try again)' : ''));
    });
}

function cmosMsg(t) { $('#cmosMsg').text(t); }

function cmosSave() {
    cmosCollect();
    var hex = '';
    for (var i = 0; i < 50; i++) hex += ('0' + cmosByte(i).toString(16).toUpperCase()).slice(-2);
    cmosMsg('Saving...');
    fetch('/cmos/write?hex=' + hex, { cache: 'no-store' }).then(function (r) {
        cmosMsg(r.ok ? 'Saved. The MOS reads the CMOS at reset: use Reset the Master (or CTRL-BREAK).' : 'Save failed.');
        setTimeout(function () { cmosLoad(false); }, 1500);
    });
}

function cmosAction(what) {
    if (what === 'reset' && !confirm('Reset the Master now? Anything running is lost.')) return;
    var before = cmosBase ? { epoch: cmosBase.epoch + Math.floor((Date.now() - cmosBase.at) / 1000), clockSrc: cmosBase.src } : null;
    cmosMsg(what === 'reset' ? 'Resetting the Master...' : 'Working...');
    fetch('/cmos/action?do=' + what, { cache: 'no-store' }).then(function (r) {
        if (!r.ok) { cmosMsg('Request failed.'); return; }
        if (what === 'reset') cmosMsg('Reset sent.');
        else if (what === 'sync') setTimeout(function () { cmosClockReport('sync', before); }, 1500);
        else setTimeout(function () { cmosLoad(false); cmosMsg('Done.'); }, 1500);
    });
}

function cmosDefaults() {
    if (!confirm('Load the Master 128 factory settings into the virtual CMOS (as R power-on does)? Save is not needed; reset the Master afterwards.')) return;
    cmosAction('defaults');
}

function cmosChip(dir) {
    var q = dir === 'import' ? 'Copy the 50 settings bytes from the Master\'s own chip into the virtual CMOS? The page values and the saved copy are replaced; reset the Master afterwards so the MOS reads them.'
                             : 'Write the virtual CMOS settings into the Master\'s own HD146818? Its battery then keeps a copy (unsaved edits on this page are not included - Save first).';
    if (!confirm(q)) return;
    cmosAction(dir);
}

function cmosClockBrowser() {
    var now = new Date();
    var local = Math.floor(now.getTime() / 1000) - now.getTimezoneOffset() * 60;   // local wall time as the Master keeps it.
    cmosMsg('Setting the clock...');
    fetch('/cmos/clock?epoch=' + local, { cache: 'no-store' }).then(function (r) {
        if (!r.ok) { cmosMsg('Request failed.'); return; }
        setTimeout(function () { cmosClockReport('set', null); }, 1500);
    });
}

$(document).ready(function () {
    cmosInitControls();
    cmosLoad(false);
    cmosTick = setInterval(cmosShowClock, 1000);
    setInterval(function () { cmosLoad(true); }, 30000);   // clock / mode refresh; edits are kept.
});
