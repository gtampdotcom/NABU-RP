// ---------------------------------------------------------------------------
//  Modal replacements for alert() and confirm().
//  Usage:  modalAlert('Something happened');
//          modalConfirm('Delete this?', function() { /* OK */ });
//          modalConfirm('Delete this?', onOk, onCancel);
// ---------------------------------------------------------------------------
function _createModalOverlay() {
    var ov = document.createElement('div');
    ov.style.cssText = 'position:fixed;top:0;left:0;width:100%;height:100%;' +
        'background:rgba(0,0,0,0.5);z-index:10000;display:flex;align-items:center;justify-content:center;';
    return ov;
}

function _modalBox() {
    return 'background:#2c2c2c;border:1px solid #555;border-radius:8px;padding:20px 30px;' +
           'max-width:450px;width:90%;color:#eee;font-size:14px;text-align:center;';
}

function _modalBtn(bg, border) {
    return 'padding:6px 20px;cursor:pointer;border-radius:4px;margin:0 5px;' +
           'background:' + bg + ';color:#fff;border:1px solid ' + border + ';';
}

function modalAlert(message, onClose) {
    var ov = _createModalOverlay();
    ov.innerHTML = '<div style="' + _modalBox() + '">' +
        '<p style="margin-bottom:15px;white-space:pre-wrap;">' + message + '</p>' +
        '<button id="_maOk" style="' + _modalBtn('#555','#444') + '">OK</button></div>';
    document.body.appendChild(ov);
    document.getElementById('_maOk').onclick = function() {
        document.body.removeChild(ov);
        if (typeof onClose === 'function') onClose();
    };
}

function modalConfirm(message, onOk, onCancel) {
    var ov = _createModalOverlay();
    ov.innerHTML = '<div style="' + _modalBox() + '">' +
        '<p style="margin-bottom:15px;white-space:pre-wrap;">' + message + '</p>' +
        '<button id="_mcOk" style="' + _modalBtn('#c33','#a22') + '">OK</button>' +
        '<button id="_mcNo" style="' + _modalBtn('#555','#444') + '">Cancel</button></div>';
    document.body.appendChild(ov);
    // Scope the button lookup to THIS overlay rather than document.getElementById(): if two confirm
    // modals are ever stacked, the shared element IDs would otherwise collide and getElementById would
    // return the first (hidden) modal's button, leaving the visible modal unresponsive ("hung").
    ov.querySelector('#_mcOk').onclick = function() {
        document.body.removeChild(ov);
        if (typeof onOk === 'function') onOk();
    };
    ov.querySelector('#_mcNo').onclick = function() {
        document.body.removeChild(ov);
        if (typeof onCancel === 'function') onCancel();
    };
}

// modalPrompt('New name:', 'currentName', function(value){ ... }, function(){ /* cancelled */ });
// A styled replacement for window.prompt(): shows a text input pre-filled with defaultValue.
// onOk receives the entered string; Enter confirms, Escape/Cancel aborts.
function modalPrompt(message, defaultValue, onOk, onCancel) {
    var ov = _createModalOverlay();
    ov.innerHTML = '<div style="' + _modalBox() + '">' +
        '<p style="margin-bottom:12px;white-space:pre-wrap;">' + message + '</p>' +
        '<input id="_mpIn" type="text" style="width:100%;box-sizing:border-box;margin-bottom:15px;' +
        'padding:6px 8px;background:#1c1c1c;color:#eee;border:1px solid #555;border-radius:4px;font-size:14px;">' +
        '<div><button id="_mpOk" style="' + _modalBtn('#3a7bd5','#2c5aa0') + '">OK</button>' +
        '<button id="_mpNo" style="' + _modalBtn('#555','#444') + '">Cancel</button></div></div>';
    document.body.appendChild(ov);
    var input = ov.querySelector('#_mpIn');
    input.value = (defaultValue != null ? defaultValue : '');
    input.focus();
    input.select();
    // Scope lookups to THIS overlay (see modalConfirm note on stacked-modal id collisions).
    function done(ok) {
        var val = input.value;
        document.body.removeChild(ov);
        if (ok) { if (typeof onOk === 'function') onOk(val); }
        else    { if (typeof onCancel === 'function') onCancel(); }
    }
    ov.querySelector('#_mpOk').onclick = function() { done(true); };
    ov.querySelector('#_mpNo').onclick = function() { done(false); };
    input.addEventListener('keydown', function(e) {
        if (e.key === 'Enter')  { e.preventDefault(); done(true); }
        else if (e.key === 'Escape') { e.preventDefault(); done(false); }
    });
}

// Show a live clock on the right of the breadcrumb bar, SEEDED FROM THE DEVICE (server) time so it
// indicates the ESP32 clock is set — not the browser's clock. The value comes from the server's
// "datetime" string; the host clock is only used to advance the seconds, never as the source.
function startBreadcrumbClock(serverDateTimeStr) {
    var m = /^(\d+)-(\d+)-(\d+)[ T](\d+):(\d+):(\d+)/.exec(serverDateTimeStr || '');
    if (!m) return;
    var bc = document.querySelector('.breadcrumb');
    if (!bc) return;
    var out = document.getElementById('bc-clock-t');
    if (!out) {
        var li = document.createElement('li');
        li.id = 'bc-clock';
        li.style.cssText = 'float:right;color:#666;';
        li.innerHTML = '<i class="fa fa-clock-o" style="margin-right:6px;"></i><span id="bc-clock-t"></span>';
        bc.appendChild(li);
        out = li.querySelector('#bc-clock-t');
    }
    // Seed from the server's device time; advance by elapsed wall-clock (delta only, not host time).
    var base = new Date(+m[1], +m[2] - 1, +m[3], +m[4], +m[5], +m[6]);
    var baseLocal = Date.now();
    function p(n) { return (n < 10 ? '0' : '') + n; }
    function tick() {
        var t = new Date(base.getTime() + (Date.now() - baseLocal));
        out.textContent = t.getFullYear() + '-' + p(t.getMonth() + 1) + '-' + p(t.getDate()) +
                          ' ' + p(t.getHours()) + ':' + p(t.getMinutes()) + ':' + p(t.getSeconds());
    }
    tick();
    if (window._bcClockTimer) clearInterval(window._bcClockTimer);
    window._bcClockTimer = setInterval(tick, 1000);
}

// Set the device clock from the browser (option A). The ESP32 RTC isn't battery-backed, so it
// starts at the FAT epoch (1980) each boot and file timestamps are wrong until set. The device
// applies this only while its clock is unset, so it never overrides a gateway-NTP sync (option C)
// — whichever arrives first wins. The response carries the device's own current time, which seeds
// the breadcrumb clock above. Fires on every page load (harmless once the clock is set).
(function syncDeviceClock() {
    function handle(text) {
        try {
            var j = JSON.parse(text);
            if (j && j.datetime) startBreadcrumbClock(j.datetime);
        } catch (e) { /* ignore */ }
    }
    try {
        var now = new Date();
        var url = '/data/settime?epoch=' + Math.floor(now.getTime() / 1000) +
                  '&offset=' + now.getTimezoneOffset();
        if (window.fetch) {
            fetch(url).then(function (r) { return r.text(); }).then(handle).catch(function () {});
        } else {
            var x = new XMLHttpRequest();
            x.open('GET', url, true);
            x.onreadystatechange = function () { if (x.readyState === 4 && x.status === 200) handle(x.responseText); };
            x.send();
        }
    } catch (e) { /* best-effort; ignore */ }
})();

// Mark the currently-active RP2350 firmware partition in the Actions menu (green "active" badge next to
// "Activate Partition N"). Global so every page's poller and any inline seed can call it. Robust to the
// value being a string, a number, or absent (N/A -> nothing marked); safe to call repeatedly.
function markActivePartition(part) {
    var active = parseInt(part, 10);
    $(".rp-part-active").each(function() {
        var p = parseInt($(this).attr("data-part"), 10);
        $(this).html((!isNaN(active) && p === active) ? '<span class="label label-success">active</span>' : '');
    });
}

// Header-bar firmware badge: " (v2.95 p2 Sharp,dbgsh)" after "Pico Z80 Dashboard" on every page, so what is running
// is visible without opening Status. version = the RP2350 partition version ("2.95 (date)" from the server-rendered
// seed, or "2.95" from the poll), part = the active partition, persona = the partition description
// ("Z80 CPU (Sharp drivers, dbgsh)" -> "Sharp,dbgsh"). Seeded from the span's data-* attributes at load and
// refreshed by every status poll, so switching partitions updates it within a poll (~3s) of the reboot.
function applyFirmwareBadge(version, part, persona) {
    var $b = $(".hdr-fw");
    if (!$b.length) return;
    var ver = (version || "").toString().split(" ")[0];
    if (!ver || ver === "N/A" || ver.indexOf("%") >= 0) return;    // INF not received yet / token unexpanded: keep the last text.
    var p = parseInt(part, 10);
    var who = "";
    var m = /\(([^)]*)\)/.exec(persona || "");
    if (m) who = m[1].replace(/\s*drivers\s*/g, "").replace(/\s*,\s*/g, ",").trim();
    $b.text(" (v" + ver + (isNaN(p) ? "" : " p" + p) + (who ? " " + who : "") + ")");
}

// Show/hide the Floppy, QD and CMT toolbar dropdowns based on which interfaces the active persona actually
// exposes AND only when VIRTUAL (physical media is swapped in the real drive, so the menu would do nothing).
// Signals come from the RP2350 via the /data/wifistatus INF fields:
//   floppyDrives     > 0  -> a virtual FDC is active   (0 = none/physical/unknown)
//   quickDiskDrives  > 0  -> a virtual QD interface     (0 = none/physical)
//   cmtActive      true    -> a virtual CMT interface    (explicit flag, not queue-derived)
// Fields may be absent on older firmware; treat missing as "unknown" and leave the menu visible so we never
// hide a control the user actually has.
function applyInterfaceVisibility(data) {
    if (!data) return;
    if (typeof data.floppyDrives === 'number')
        $("#navFloppy").toggle(data.floppyDrives > 0);
    if (typeof data.quickDiskDrives === 'number')
        $("#navQD").toggle(data.quickDiskDrives > 0);
    if (typeof data.cmtActive === 'boolean')
        $("#navCMT").toggle(data.cmtActive);

    // Floppy / QD Virtual<->Real deck modes (from INF via /data/wifistatus). Track for the menu toggles
    // and keep the "FDD Unit: <mode>" / "QD Unit: <mode>" labels current on every poll.
    if (typeof data.fddMode === 'number') {
        fddMode = data.fddMode;
        $("#fddModeLabel").text(fddMode === 1 ? 'Real' : 'Virtual');
    }
    if (typeof data.qdMode === 'number') {
        qdMode = data.qdMode;
        $("#qdModeLabel").text(qdMode === 1 ? 'Real' : 'Virtual');
    }
    // Hard Disc menu (pico6502 virtual Winchester card): shown while the RP2350 reports slots, the
    // controller named in the menu header, the "HD Unit: <mode>" label and dashboard rows kept current.
    if (typeof data.hdDrives === 'number') {
        var hasHd = data.hdDrives > 0;
        $("#navHD").toggle(hasHd);
        $(".hd-row").toggle(hasHd);
        if (hasHd) {
            for (var h = 1; h <= 4; h++)
                $(".rp-hd" + h).closest("li").toggle(h <= data.hdDrives);
        }
    }
    // Cartridge menu (pico6809 Dragon DragonDOS slot): shown while the RP2350 reports one, with the ROM in it.
    if (typeof data.cartSlots === 'number') {
        $("#navCart").toggle(data.cartSlots > 0);
        if (data.cartSlots > 0) $(".rp-cart").text(data.cart || "none");
    }
    if (typeof data.hdMode === 'number') {
        hdMode = data.hdMode;
        $("#hdModeLabel").text(hdMode === 1 ? 'Real' : 'Virtual');
    }
    if (typeof data.hdChip === 'number')
        $("#hdChipLabel").text(data.hdChip === 1 ? '(8-bit IDE / CF)' : '(Acorn SCSI)');
    // Virtual printer (BBC-PRN): menu, dashboard row, mode label and the job count.
    if (typeof data.prnMode === 'number') {
        var hasPrn = data.prnMode > 0;
        $("#navPRN").toggle(hasPrn);
        $(".prn-row").toggle(hasPrn);
        prnMode = data.prnMode;
        $("#prnModeLabel").text(prnMode === 2 ? 'Real' : 'Virtual');
        $(".rp-prnmode").text(prnMode === 2 ? 'real (host port)' : 'virtual (spooled to SD)');
        if (typeof data.prnJobs === 'number') $(".rp-prnjobs").text(data.prnJobs);
    }
    // Teletext adapter (BBC-TTX): the menu and the dashboard row while the RP2350 reports channels.
    if (typeof data.ttxChannels === 'number') {
        var hasTtx = data.ttxChannels > 0;
        $("#navTTX").toggle(hasTtx);
        $(".ttx-row").toggle(hasTtx);
    }
    // Virtual Master CMOS/RTC (BBC-Master "cmos": "virtual"): the Master CMOS page link while the RP2350 reports it.
    if (typeof data.cmosMode === 'number')
        $("#navCMOS").toggle(data.cmosMode > 0);
    // RAM discs ("ram:<size>[:<persist>]" floppy / Winchester slots): the menus offer a save while any are mounted.
    if (typeof data.ramDiscs === 'number')
        $(".ram-save").toggle(data.ramDiscs > 0);
    applyHardDiscNames(data);
    // Product name for user-facing text (OTA pages): "pico6502" / "pico6809" when the RP2350 runs the 6502 / 6809 firmware.
    if (typeof data.product === 'string' && data.product) {
        window._rpProduct   = (data.product === 'pico6502') ? 'Pico 6502' : (data.product === 'pico6809') ? 'Pico 6809' : 'Pico Z-80';
        window._rpProductId = data.product;          // raw id ("picoZ80" / "pico6502" / "pico6809") for filenames.
    }
    applyFloppySlots(data);
}

// Floppy-menu rows. Plain rows "Change Floppy Disk n" (name slots 1-4) are hidden beyond the drives the
// active FDC provides (floppyDrives === 0 = unknown/old firmware -> leave all visible). A two-sided FDC
// (floppySides === 2, the BBC 8271) additionally shows a "Side B" row per drive (li.fd-sideb; name slots
// 3/4 carry the B sides) and relabels the plain rows "Drive n - Side A". Hosts that don't report
// floppySides (all picoZ80 machines) keep the plain rows exactly as before.
function applyFloppySlots(data) {
    if (!data) return;
    var nDrives = (typeof data.floppyDrives === 'number' && data.floppyDrives > 0) ? data.floppyDrives : 0;
    var twoSided = (data.floppySides === 2);
    if (nDrives > 0) {
        for (var fd = 1; fd <= 4; fd++)
            $(".rp-floppy" + fd).closest("li").not(".fd-sideb").toggle(fd <= nDrives);
    }
    $(".fd-sideb").each(function () {
        var cls = $(this).find("[class^='rp-floppy']").attr("class") || "";
        var slot = parseInt(cls.replace("rp-floppy", ""), 10);        // 3 or 4 -> drive 0 / 1
        var show = twoSided && (nDrives === 0 || (slot - 2) <= nDrives);
        $(this).css("display", show ? "flex" : "none");
    });
    for (var d = 1; d <= 4; d++) {
        var $t = $(".rp-floppy" + d).closest("li").not(".fd-sideb").find(".fd-title");
        if ($t.length) $t.text(twoSided ? ("Drive " + (d - 1) + " \u00b7 Side A") : ("Change Floppy Disk " + d));
    }
}

// Product name for user-facing text ("Pico Z-80" until the RP2350 reports otherwise via /data/wifistatus).
function rpProductName() {
    return window._rpProduct || 'Pico Z-80';
}

// Hard Disc image names from the status poll (menu rows and dashboard). "none" marks an empty slot.
function applyHardDiscNames(data) {
    if (!data) return;
    for (var h = 1; h <= 4; h++)
        if (data["hd" + h]) $(".rp-hd" + h).text(data["hd" + h]);
    applyTeletextNames(data);
}

// Teletext channel sources and the tuned channel (pico6502 BBC-TTX card): menu rows, the tuned marker and the
// dashboard row. Rides on the same status poll as the hard disc names.
function applyTeletextNames(data) {
    if (!data || typeof data.ttxChannels !== 'number' || data.ttxChannels <= 0) return;
    var sel = (typeof data.ttxChannel === 'number') ? data.ttxChannel : -1;
    for (var c = 0; c < 4; c++) {
        $(".rp-ttx" + (c + 1)).text(data["ttx" + (c + 1)] || "none");
        $(".ttx-mark" + c).text(c === sel ? "\u25B6 " : "");
    }
    $(".rp-ttxsel").text(sel >= 0 ? ("channel " + sel) : "-");
    $(".rp-ttxsrc").text(sel >= 0 ? (data["ttx" + (sel + 1)] || "none") : "-");
}

// Floppy / QD / HD deck modes from the last /data/wifistatus poll (0 = virtual, 1 = real). Read by the toggles.
var fddMode = 0;
var qdMode = 0;
var hdMode = 0;
var prnMode = 1;

// Floppy/QD-menu toggles: flip the unit between the virtual SD-image drives and the physically connected
// hardware. The label updates on the next status poll (~3s) once the RP2350 re-reports via INF.
function fddToggleMode() {
    fetch('/tasks/fddmode?set=' + (fddMode === 1 ? 0 : 1));
}
function qdToggleMode() {
    fetch('/tasks/qdmode?set=' + (qdMode === 1 ? 0 : 1));
}
function hdToggleMode() {
    fetch('/tasks/hdmode?set=' + (hdMode === 1 ? 0 : 1));
}
// Write every mounted RAM disc that has a persist path back to the SD card (RP2350 "RAMS"; the console
// reports each image). Also done automatically before a config apply.
function ramDiscSave() {
    fetch('/tasks/ramsave');
}
// Printer menu: flip between the virtual printer (jobs spooled to the SD card) and the host's own user
// port, and end the job in progress without waiting for the idle time.
function prnToggleMode() {
    fetch('/tasks/prnmode?set=' + (prnMode === 2 ? 0 : 1));
}
function prnFlush() {
    fetch('/tasks/prnflush');
}

// Hard Disc menu "Create Image...": the modal in index.htm. On Create the parameters go to tasks/createhd,
// which writes a formatted, empty ADFS Winchester image (and optionally its .dsc) and, when a drive was
// chosen, mounts it there; the answer is shown in the modal and the status poll brings the new name.
function hdCreateOpen() {
    var $m = $('#hdCreateModal');
    if (!$m.length) { window.location.href = '/index.htm'; return; }
    $('#hdcMsg').hide().removeClass('alert alert-success alert-danger').text('');
    $('#hdcCreate').prop('disabled', false);
    if (!$('#hdcName').val()) $('#hdcName').val('disc' + (Math.floor(Math.random() * 900) + 100) + '.dat');
    if (!$('#hdcTitle').val()) $('#hdcTitle').val($('#hdcName').val().replace(/\.[^.]*$/, '').substring(0, 19));
    $m.modal('show');
}
function hdCreateSubmit() {
    var folder = ($('#hdcFolder').val() || '').trim().replace(/^\/+|\/+$/g, '');
    var name   = ($('#hdcName').val() || '').trim();
    var $msg   = $('#hdcMsg');
    function say(ok, text) { $msg.removeClass('alert-success alert-danger').addClass('alert ' + (ok ? 'alert-success' : 'alert-danger')).text(text).show(); }
    if (!name) { say(false, 'Give the image a file name.'); return; }
    if (!/\.[A-Za-z0-9]+$/.test(name)) name += '.dat';
    var file = folder ? (folder + '/' + name) : name;
    var url = '/tasks/createhd?file=' + encodeURIComponent(file)
            + '&size=' + encodeURIComponent($('#hdcSize').val())
            + '&title=' + encodeURIComponent(($('#hdcTitle').val() || '').trim())
            + '&boot=' + encodeURIComponent($('#hdcBoot').val())
            + '&dsc=' + ($('#hdcDsc').is(':checked') ? 1 : 0)
            + '&slot=' + encodeURIComponent($('#hdcSlot').val())
            + '&overwrite=' + ($('#hdcOverwrite').is(':checked') ? 1 : 0);
    $('#hdcCreate').prop('disabled', true);
    say(true, 'Creating ' + file + ' ...');
    $.getJSON(url).done(function (r) {
        say(!!r.ok, r.msg || (r.ok ? 'Done' : 'Failed'));
        if (r.ok) {
            var slot = parseInt($('#hdcSlot').val(), 10);
            if (slot >= 0) $('.rp-hd' + (slot + 1)).text('/sdcard/' + file);
            setTimeout(function () { $('#hdCreateModal').modal('hide'); }, 1500);
        } else {
            $('#hdcCreate').prop('disabled', false);
        }
    }).fail(function () {
        say(false, 'No answer from the ESP32 - is it online?');
        $('#hdcCreate').prop('disabled', false);
    });
}

$(document).ready(function() {
  $('.side-nav a, .side-nav .dropdown-toggle').on('mousedown touchstart', function() {
    $(this).blur();
  });

  // Header firmware badge: seed from the server-rendered tokens so it is right before the first poll lands.
  var $hb = $(".hdr-fw").first();
  if ($hb.length) applyFirmwareBadge($hb.attr("data-ver"), $hb.attr("data-part"), $hb.attr("data-persona"));

  // Poll /data/wifistatus to keep Action Menu disk names up to date.
  // The index page has its own more comprehensive poller; skip if already running.
  if (typeof window._statusPollActive === 'undefined') {
    window._statusPollActive = true;
    (function pollDiskNames() {
      $.getJSON("/data/wifistatus", function(data) {
        if (data.floppy1) $(".rp-floppy1").text(data.floppy1);
        if (data.floppy2) $(".rp-floppy2").text(data.floppy2);
        if (data.floppy3) $(".rp-floppy3").text(data.floppy3);
        if (data.floppy4) $(".rp-floppy4").text(data.floppy4);
        if (data.qdisk)   $(".rp-qdisk").text(data.qdisk);
        applyHardDiscNames(data);                    // Hard Disc menu rows (pico6502 Winchester card).
        markActivePartition(data.activePartition);   // Actions-menu "active" partition badge.
        applyFirmwareBadge(data.fwVersion, data.activePartition, data.persona);   // Header "(vX.YZ pN ...)" badge.
        applyInterfaceVisibility(data);              // Show Floppy/QD/CMT menus only for active virtual interfaces (+ floppy rows).
      }).always(function() {
        setTimeout(pollDiskNames, 3000);
      });
    })();
  }
});

// Eject (unmount) a floppy drive or the QD from the toolbar Floppy/QD menu. Fires via AJAX so the page and the
// open dropdown stay put (unlike the Change links, which navigate to a file picker); the drive shows empty
// immediately and the RP2350 reports it unmounted on the next status poll (pollDiskNames only overwrites a name
// when non-empty, so this optimistic clear persists). Returns false to stop the <a> navigating to a blank page.
function ejectDisk(type, diskno, side) {
    var url = (type === 'qd') ? 'tasks/ejectqd'
            : (type === 'hd') ? 'tasks/ejecthd?diskno=' + diskno
            : (type === 'ttx') ? 'tasks/ejectttx?diskno=' + diskno
            : (type === 'cart') ? 'tasks/ejectcart'
            :                   'tasks/ejectfloppy?diskno=' + diskno + (side ? '&side=1' : '');
    $.get(url).always(function () {
        if (type === 'qd')      $('.rp-qdisk').text('');
        else if (type === 'hd') $('.rp-hd' + (diskno + 1)).text('none');
        else if (type === 'ttx') $('.rp-ttx' + (diskno + 1)).text('none');
        else if (type === 'cart') $('.rp-cart').text('none');
        else                    $('.rp-floppy' + (diskno + 1)).text('');
    });
    return false;
}
