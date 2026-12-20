// demo-mode.js — Redact sensitive network information for screen recording.
// Include this script on any page to mask SSID, password, and IP addresses.
//
// Usage: add <script src="js/demo-mode.js"></script> before </body> in any
//        page you want to record. Remove the tag when done.

(function() {
    'use strict';

    var REDACTED = '\u2022\u2022\u2022\u2022\u2022\u2022\u2022\u2022';  // ••••••••
    var DEMO_IP  = 'x.x.x.x';
    var DEMO_GW  = 'x.x.x.x';
    var DEMO_NM  = '255.255.255.0';

    // Patterns to match sensitive template-substituted values.
    // Each entry: { selector, test, replacement }
    // selector: CSS selector to find elements
    // test:     optional regex — only redact if content matches
    // replace:  replacement text (or function)
    function redactPage() {
        // --- SSID fields (displayed values) ---
        document.querySelectorAll('td').forEach(function(td) {
            var text = td.textContent.trim();
            // Find cells labelled "SSID:" and redact the NEXT sibling td
            if (text === 'SSID:') {
                var next = td.nextElementSibling;
                if (next && next.tagName === 'TD') {
                    next.innerHTML = '<span style="color: blue;">' + REDACTED + '</span>';
                }
            }
            // Find cells labelled "Password:" and redact the next sibling td
            if (text === 'Password:') {
                var next = td.nextElementSibling;
                if (next && next.tagName === 'TD') {
                    next.innerHTML = '<span style="color: blue;">' + REDACTED + '</span>';
                }
            }
            // Redact IP addresses in status displays
            if (/^IP\b/.test(text)) {
                var next = td.nextElementSibling;
                if (next && next.tagName === 'TD') {
                    next.querySelectorAll('span').forEach(function(sp) {
                        if (/^\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}$/.test(sp.textContent.trim())) {
                            sp.textContent = DEMO_IP;
                        }
                    });
                }
            }
            if (text === 'GATEWAY:') {
                var next = td.nextElementSibling;
                if (next && next.tagName === 'TD') {
                    next.querySelectorAll('span').forEach(function(sp) {
                        if (/^\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}$/.test(sp.textContent.trim())) {
                            sp.textContent = DEMO_GW;
                        }
                    });
                }
            }
        });

        // --- Input fields (WiFi Manager form + Config GUI data-field inputs) ---
        document.querySelectorAll('input, select').forEach(function(inp) {
            var name  = (inp.name || '').toLowerCase();
            var id    = (inp.id || '').toLowerCase();
            var field = (inp.getAttribute('data-field') || '').toLowerCase();
            if (name.indexOf('ssid') !== -1 || id.indexOf('ssid') !== -1 || field === 'ssid') {
                inp.value = REDACTED;
            }
            if (name.indexOf('pwd') !== -1 || id.indexOf('pwd') !== -1 ||
                name.indexOf('password') !== -1 || id.indexOf('password') !== -1 ||
                field === 'password') {
                inp.value = REDACTED;
                if (inp.tagName === 'INPUT') inp.type = 'password';
            }
            // Redact IP/netmask/gateway input fields
            if ((name.indexOf('ip') !== -1 || id.indexOf('ip') !== -1) &&
                /^\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}$/.test(inp.value)) {
                inp.value = DEMO_IP;
            }
        });

        // --- Live-updated spans (AJAX polling updates these) ---
        document.querySelectorAll('.wifi-ip-live').forEach(function(el) { el.textContent = DEMO_IP; });
        document.querySelectorAll('.wifi-gw-live').forEach(function(el) { el.textContent = DEMO_GW; });
    }

    // Intercept the AJAX polling that updates live values.
    var origFetch = window.fetch;
    window.fetch = function() {
        return origFetch.apply(this, arguments).then(function(response) {
            // After any fetch completes, re-redact in case live values were updated.
            setTimeout(redactPage, 100);
            return response;
        });
    };

    // Also intercept jQuery $.getJSON if present (used by common.js polling).
    if (window.jQuery) {
        var origGetJSON = jQuery.getJSON;
        jQuery.getJSON = function() {
            return origGetJSON.apply(this, arguments).always(function() {
                setTimeout(redactPage, 100);
            });
        };
    }

    // Initial redaction after DOM is ready.
    if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', redactPage);
    } else {
        redactPage();
    }

    // Re-redact periodically to catch any delayed AJAX updates.
    setInterval(redactPage, 2000);

    console.log('Demo mode active — sensitive network info redacted.');
})();
