// -----------------------------------------------------------------------------
// cmt.js — Virtual cassette (CMT) tape-queue dropdown + Virtual/Real deck toggle.
//
// Talks to the RP2350 (via the ESP32 webserver) over these endpoints:
//   GET /cmt/queue            -> "<active>|<count>|<mode>|<file0>|..."  (empty string if no CMT interface active;
//                                mode = 0 virtual / 1 real, drives the CMT-menu "CMT Deck" toggle label)
//   GET /cmt/add?file=<path>  -> append a tape to the queue
//   GET /cmt/del?idx=<n>      -> remove tape n
//   GET /cmt/seek?idx=<n>     -> make tape n the next one the machine will LOAD
//   GET /cmt/mode?set=<0|1>   -> switch the deck (0 = virtual, 1 = real passthrough to the physical deck)
//
// The queue string is the RP2350's live state (cached on the ESP32 from the INF status payload). "active" is the
// index of the tape the NEXT motor-on / LOAD will play (▶). Mutations are relayed to the RP2350 and applied on Core 1.
// -----------------------------------------------------------------------------

// Deck mode from the last /cmt/queue fetch (0 = virtual, 1 = real). Read by the CMT-menu toggle.
var cmtMode = 0;

// Tape file format of the machine currently running, inferred from what is already queued. The Sharp MZ
// personas use MZF records; the Sharp X1 uses sampled .tap bitstreams. Only the Add-Tape prompt needs to
// know, so rather than plumb the persona name through the INF payload it is taken from the queue itself.
var cmtTapeKind = { ext: 'mzf', dir: 'mzf/', example: 'mzf/Common/game.mzf' };

// Reflect the current deck mode in the CMT-menu "CMT Deck: <mode>" label.
function cmtModeRender() {
  var lbl = document.getElementById('cmtModeLabel');
  if (lbl) lbl.textContent = (cmtMode === 1) ? 'Real' : 'Virtual';
}

// CMT-menu toggle: flip the deck between the virtual tape queue and the physically connected deck.
function cmtToggleMode() {
  cmtCmd('/cmt/mode?set=' + (cmtMode === 1 ? 0 : 1));
}

// Render the "<active>|<count>|<mode>|<file0>|..." string into the dropdown list (and sync the deck-mode label).
function cmtRender(text) {
  text = (text || '').trim();
  var parts = (text === '') ? [] : text.split('|');

  // Field 2 is the deck mode (0 = virtual, 1 = real) on current firmware; older firmware omitted it and files
  // started at index 2. Detect by the single-digit field so a stale webfs/firmware pairing still renders.
  // Parsed BEFORE the queue-list check so the deck-mode label updates on any page that carries it, even one
  // without the tape-queue dropdown.
  var haveMode = (parts.length > 2 && (parts[2] === '0' || parts[2] === '1'));
  cmtMode = haveMode ? parseInt(parts[2], 10) : 0;
  cmtModeRender();

  var list = document.getElementById('cmtQueueList');
  if (!list) return;

  if (text === '') {
    list.innerHTML = '<a href="#" style="color:#999;" onclick="return false;">No cassette (CMT) interface active</a>';
    return;
  }

  var active = parseInt(parts[0], 10);
  var files  = parts.slice(haveMode ? 3 : 2);

  // Adopt the queued tapes' format for the Add-Tape prompt (X1 = .tap, BBC = .uef, Apple I ACI =
  // .wav/.aif/.bin under cmt/apple1/, everything else = .mzf).
  for (var f = 0; f < files.length; f++) {
    if (/\.tap$/i.test(files[f])) {
      cmtTapeKind = { ext: 'tap', dir: 'CMT/X1/', example: 'CMT/X1/game.tap' };
      break;
    }
    if (/\.uef(\.gz)?$/i.test(files[f])) {
      cmtTapeKind = { ext: 'uef', dir: 'cmt/', example: 'cmt/ELITE.uef' };
      break;
    }
    if (/(\.wav|\.aiff?|\.bin)$/i.test(files[f]) || /^cmt\/apple1\//i.test(files[f])) {
      cmtTapeKind = { ext: 'wav/.aif/.bin', dir: 'cmt/apple1/', example: 'cmt/apple1/BASIC.wav' };
      break;
    }
  }

  if (!files.length) {
    list.innerHTML = '<a href="#" style="color:#999;" onclick="return false;">Queue empty &mdash; add a tape below</a>';
    return;
  }

  var html = '';
  for (var i = 0; i < files.length; i++) {
    var full     = files[i];
    var name     = full.replace(/^.*\//, '');            // basename for display
    var isActive = (i === active);
    html += '<div style="display:flex;align-items:center;padding:3px 1em;' + (isActive ? 'background:#eef7ff;' : '') + '">';
    html += '<span style="width:16px;color:#c00;text-align:center;">' + (isActive ? '&#9654;' : '') + '</span>';
    html += '<span style="flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;" title="' + full + '">'
          +   (i + 1) + '. ' + name + '</span>';
    html += '<a href="#" title="Make this the next tape to load" onclick="cmtSeek(' + i + ');return false;" '
          +   'style="padding:0 7px;text-decoration:none;">&#9650;</a>';
    html += '<a href="#" title="Remove this tape" onclick="cmtDel(' + i + ');return false;" '
          +   'style="padding:0 5px;color:#c00;text-decoration:none;">&times;</a>';
    html += '</div>';
  }
  list.innerHTML = html;
}

// Fetch the live queue and render it.
function cmtRefresh() {
  fetch('/cmt/queue')
    .then(function (r) { return r.ok ? r.text() : ''; })
    .then(cmtRender)
    .catch(function () { cmtRender(''); });
  return true;  // let the Bootstrap dropdown-toggle still open the menu.
}

// Issue a mutation, then refresh after the RP2350 has had a poll cycle to apply it and re-report via INF.
function cmtCmd(url) {
  fetch(url)
    .then(function () { setTimeout(cmtRefresh, 600); })
    .catch(function (err) {
      if (typeof modalAlert === 'function') modalAlert('CMT error: ' + err);
      else                                  alert('CMT error: ' + err);
    });
}

function cmtSeek(idx) { cmtCmd('/cmt/seek?idx=' + idx); }
function cmtDel(idx)  { cmtCmd('/cmt/del?idx=' + idx); }

function cmtAddTape() {
  var path = prompt('Tape file to add - .' + cmtTapeKind.ext + ' (SD path, e.g. ' + cmtTapeKind.example + '):',
                    cmtTapeKind.dir);
  if (path && path.trim() !== '') {
    cmtCmd('/cmt/add?file=' + encodeURIComponent(path.trim()));
  }
}

// Populate the dropdown once at page load so it isn't empty on first open.
document.addEventListener('DOMContentLoaded', cmtRefresh);

// Also refresh when returning to this page from the Add-Tape file picker via history.back() (the picker
// returns without a full reload, so DOMContentLoaded does NOT fire again - pageshow does, incl. bfcache).
window.addEventListener('pageshow', cmtRefresh);
