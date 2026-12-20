var lastStatus = 0;

// Backup the entire SD card as a tar download.
function backupSD() {
    modalConfirm('Download the entire SD card as a tar archive?\n\nThis may take several minutes depending on the SD card size and connection speed.', function() {
        // Create a temporary hidden link to trigger the download.
        var a = document.createElement('a');
        a.href = '/data/backup';
        // Named for the firmware family (picoZ80_backup.tar / pico6502_backup.tar). An empty download
        // attribute leaves the name to the server's Content-Disposition header, which says the same.
        a.download = window._rpProductId ? window._rpProductId + '_backup.tar' : '';
        a.style.display = 'none';
        document.body.appendChild(a);
        a.click();
        document.body.removeChild(a);
    });
}

// Confirm delete with "Don't ask again" checkbox.
// Uses localStorage to persist the preference across sessions.
// To re-enable: localStorage.removeItem('skipDeleteConfirm') in browser console.
var _delPendingForm = null;
function confirmDelete(ev, filename) {
    if (localStorage.getItem('skipDeleteConfirm') === 'true') {
        return true;
    }
    // Show a modal overlay with confirm + checkbox
    var overlay = document.createElement('div');
    overlay.id = 'delConfirmOverlay';
    overlay.style.cssText = 'position:fixed;top:0;left:0;width:100%;height:100%;' +
        'background:rgba(0,0,0,0.5);z-index:10000;display:flex;align-items:center;justify-content:center;';
    overlay.innerHTML =
        '<div style="background:#2c2c2c;border:1px solid #555;border-radius:8px;padding:20px 30px;' +
        'max-width:400px;color:#eee;font-size:14px;text-align:center;">' +
        '<p style="margin-bottom:15px;">Delete <b>"' + filename + '"</b>?</p>' +
        '<label style="display:block;margin-bottom:15px;font-size:12px;cursor:pointer;">' +
        '<input type="checkbox" id="delNoAsk" style="margin-right:6px;">Don\'t ask again</label>' +
        '<button id="delOk" style="margin-right:10px;padding:6px 20px;cursor:pointer;' +
        'background:#c33;color:#fff;border:1px solid #a22;border-radius:4px;">Delete</button>' +
        '<button id="delCancel" style="padding:6px 20px;cursor:pointer;' +
        'background:#555;color:#fff;border:1px solid #444;border-radius:4px;">Cancel</button></div>';
    document.body.appendChild(overlay);
    // Capture the form that triggered this
    _delPendingForm = ev.target.closest('form');
    document.getElementById('delOk').onclick = function() {
        if (document.getElementById('delNoAsk').checked) {
            localStorage.setItem('skipDeleteConfirm', 'true');
        }
        document.body.removeChild(overlay);
        if (_delPendingForm) _delPendingForm.submit();
    };
    document.getElementById('delCancel').onclick = function() {
        document.body.removeChild(overlay);
    };
    return false; // Prevent the default form submit
}

// Method to display a message in a message field. The existing html is saved and replaced
// with the new html. After a timeout period the original html is restored.
//
$origMessage = null;
$origId = null;
$msgTimerId = null;
function showMessage(timeout, id, message)
{
    // Is this a new message whilst one is active?
    if($origMessage !== null)
    {
        // Cancel timer and restore original message.
        clearTimeout($msgTimerId);
        $('#' + $origId).html($origMessage);
    }

    // Store original message and Id so that on timer expiry it can be replaced..
    $origMessage = $('#' + id).html();
    $origId = id;

    // Change HTML and set timer to restore it.
    $('#' + id).html(message);
    $msgTimerId = setTimeout(function(msgFieldId) 
               {
                    $('#' + msgFieldId).html($origMessage);
                    $origMessage = null;
               }, timeout, id);
}

// Clear the file input array.
function clearFileInput(ctrl)
{
    try {
        ctrl.value = null;
    } catch(ex) { }
    if (ctrl.value) {
        ctrl.parentNode.replaceChild(ctrl.cloneNode(true), ctrl);
    }
}

function setpath() {
    var default_path = document.getElementById("newfile").files[0].name;
    document.getElementById("filepath").value = default_path;
}

function uploadFile() {
    var filePath = document.getElementById("filepath").value;
    var upload_path = "/data/upload/" + filePath;
    var fileInput = document.getElementById("newfile").files;

    var MAX_FILE_SIZE = 512*1024*1024;
    var MAX_FILE_SIZE_STR = "512MB";

    if (fileInput.length == 0)
    {
        modalAlert("No file selected!");
    } else if (filePath.length == 0)
    {
        modalAlert("File path on server is not set!");
    } else if (filePath.indexOf(' ') >= 0)
    {
        modalAlert("File path on server cannot have spaces!");
    } else if (filePath[filePath.length-1] == '/')
    {
        modalAlert("File name not specified after path!");
    } else if (fileInput[0].size > MAX_FILE_SIZE)
    {
        modalAlert("File size must be less than "+MAX_FILE_SIZE_STR+"!");
    } else
    {
        document.getElementById("newfile").disabled = true;
        document.getElementById("filepath").disabled = true;
        document.getElementById("upload").disabled = true;
        document.getElementById("mkdir").disabled = true;

        // Show progress bar.
        var progressRow = document.getElementById("uploadProgressRow");
        var progressBar = document.getElementById("uploadProgressBar");
        var progressText = document.getElementById("uploadProgressText");
        if (progressRow) progressRow.style.display = "";
        if (progressBar) { progressBar.style.width = "0%"; progressBar.style.background = "#5cb85c"; }
        if (progressText) progressText.textContent = "Uploading... 0%";

        var file = fileInput[0];
        var fileSize = file.size;
        var xhttp = new XMLHttpRequest();

        // Detect if the file is an archive that the server will unpack.
        var fileName = file.name.toLowerCase();
        var isArchive = fileName.endsWith('.tar') || fileName.endsWith('.gz') ||
                        fileName.endsWith('.tgz') || fileName.endsWith('.tar.gz');

        // Track upload progress.
        xhttp.upload.addEventListener("progress", function(e) {
            if (e.lengthComputable && progressBar && progressText) {
                var pct = Math.round((e.loaded / e.total) * 100);
                progressBar.style.width = pct + "%";
                var loaded = (e.loaded / 1024).toFixed(0);
                var total = (e.total / 1024).toFixed(0);
                if (e.total > 1048576) {
                    loaded = (e.loaded / 1048576).toFixed(1);
                    total = (e.total / 1048576).toFixed(1);
                    progressText.textContent = "Uploading... " + pct + "% (" + loaded + " / " + total + " MB)";
                } else {
                    progressText.textContent = "Uploading... " + pct + "% (" + loaded + " / " + total + " KB)";
                }
            }
        });

        // When upload transfer completes, show "Unpacking..." for archives while
        // waiting for the server to finish processing and send its response.
        xhttp.upload.addEventListener("load", function() {
            if (isArchive && progressBar && progressText) {
                progressBar.style.width = "100%";
                progressBar.style.background = "#f0ad4e";  // amber/orange
                progressText.textContent = "Unpacking archive on device... please wait";
            }
        });

        xhttp.onreadystatechange = function()
        {
            if (xhttp.readyState == 4)
            {
                if (xhttp.status == 200)
                {
                    if (progressBar) { progressBar.style.width = "100%"; progressBar.style.background = "#5cb85c"; }
                    if (progressText) progressText.textContent = isArchive ? "Unpacked successfully!" : "Upload complete!";
                    setTimeout(function() { location.reload(); }, 1000);
                } else if (xhttp.status == 0)
                {
                    if (progressBar) { progressBar.style.width = "100%"; progressBar.style.background = "#d9534f"; }
                    if (progressText) progressText.textContent = "Upload failed — connection lost";
                    // Reload only after the user dismisses the message, so it stays readable.
                    modalAlert("Upload failed — server closed the connection abruptly!", function() { location.reload(); });
                } else
                {
                    if (progressBar) { progressBar.style.width = "100%"; progressBar.style.background = "#d9534f"; }
                    if (progressText) progressText.textContent = "Upload failed — error " + xhttp.status;
                    // Show the server's reason and keep it on screen until the user clicks OK,
                    // THEN reload (an immediate reload here used to wipe the message in ~1s).
                    modalAlert(xhttp.status + " Error!\n" + (xhttp.responseText || "(no details)"), function() { location.reload(); });
                }
            }
        };
        xhttp.open("POST", upload_path+window.location.search, true);
        xhttp.send(file);
    }
}

// Function to handle form submission for file download
function downloadFile(event) {
    event.preventDefault(); // Prevent default form submission

    const form = event.target.closest("form"); // Get the parent form
    const filename = form.querySelector("input[name='name']").value; // Extract filename
    const directory = form.querySelector("input[name='dir']").value; // Extract directory

    // Send AJAX GET request to the server
    const url = `/data/download/?name=${encodeURIComponent(filename)}&dir=${encodeURIComponent(directory)}`;

    fetch(url, {
        method: "GET",
        headers: {
            "Accept": "application/octet-stream"
        }
    })
    .then(response => {
        if (!response.ok) {
            throw new Error("Failed to download file");
        }
        return response.blob(); // Get the file as a blob
    })
    .then(blob => {
        // Create a temporary link to trigger download
        const url = window.URL.createObjectURL(blob);
        const link = document.createElement("a");
        link.href = url;
        link.download = filename; // Set the downloaded file's name
        document.body.appendChild(link);
        link.click();
        document.body.removeChild(link);
        window.URL.revokeObjectURL(url); // Clean up
    })
    .catch(error => {
        console.error("Download failed:", error);
        modalAlert("Failed to download the file.");
    });
}

// Add event listeners to all download forms
document.addEventListener("DOMContentLoaded", () => {
    const downloadForms = document.querySelectorAll("form[action='?cmd=download']");
    downloadForms.forEach(form => {
        form.addEventListener("submit", downloadFile); // Handle form submission
    });
});


function mkdir() {
    // Get the basepath from the hidden field and filepath from the input box
    const basepath = document.getElementById('basepath').value;
    const filepath = document.getElementById('filepath').value;
    
    // Combine basepath and filepath, ensuring no double slashes
    const fullpath = `${basepath.replace(/\/+$/, '')}/${filepath.replace(/^\/+/, '')}`;
    
    // Construct the URL with the full path
    const url = `/data/mkdir?dir=${encodeURIComponent(fullpath)}`;
    
    // Make the GET request using fetch
    fetch(url, {
        method: 'GET',
        headers: {
            'Content-Type': 'application/json'
        }
    })
    .then(response => {
        if (!response.ok) {
            throw new Error('Network response was not ok');
        }
        // Reload the page after successful request
        location.reload();
    })
    .catch(error => {
        console.error('Error:', error);
        modalAlert('Failed to create directory');
    });
}

// Rename a directory. A directory's Name is a click-to-open navigation link (not an editable
// field), so its rename is triggered from the Action column instead. Files still rename via their
// editable Name field. Both paths use the same server-side cmd=ren handler (oldname -> name in dir).
function renameEntry(dir, oldname, id) {
    modalPrompt('Rename directory:', oldname, function(newname) {
        newname = (newname || '').trim();
        if (newname === '' || newname === oldname) return;
        var url = '?cmd=ren'
                + '&dir=' + encodeURIComponent(dir)
                + '&oldname=' + encodeURIComponent(oldname)
                + '&name=' + encodeURIComponent(newname)
                + '&id=' + encodeURIComponent(id);
        window.location = url;
    });
}

// Toggle all file-select checkboxes.
function toggleSelectAll(master) {
    var checkboxes = document.querySelectorAll('.file-select');
    checkboxes.forEach(function(cb) { cb.checked = master.checked; });
    updateDeleteSelectedBtn();
}

// Update the "Delete Selected" and "Download Selected" button visibility and count.
function updateDeleteSelectedBtn() {
    var checked = document.querySelectorAll('.file-select:checked');
    var count = checked.length;
    var delBtn = document.getElementById('deleteSelectedBtn');
    var delCount = document.getElementById('deleteSelectedCount');
    var dlBtn = document.getElementById('downloadSelectedBtn');
    var dlCount = document.getElementById('downloadSelectedCount');
    if (delBtn) delBtn.style.display = count > 0 ? '' : 'none';
    if (delCount) delCount.textContent = count;
    if (dlBtn) dlBtn.style.display = count > 0 ? '' : 'none';
    if (dlCount) dlCount.textContent = count;
}

// Delete all selected files sequentially using the same modal style as single delete.
function deleteSelected() {
    var checked = document.querySelectorAll('.file-select:checked');
    if (checked.length === 0) return;

    var names = [];
    checked.forEach(function(cb) { names.push(cb.getAttribute('data-name')); });

    var dir = checked[0].getAttribute('data-dir');

    // Build file list HTML (max 15 shown, then "and N more...")
    var listHtml = '<div style="text-align:left;max-height:200px;overflow-y:auto;margin:10px 0;' +
        'padding:8px 12px;background:#1a1a1a;border-radius:4px;font-size:12px;line-height:1.6;">';
    var showCount = Math.min(names.length, 15);
    for (var i = 0; i < showCount; i++) {
        listHtml += '<div>' + names[i] + '</div>';
    }
    if (names.length > 15) {
        listHtml += '<div style="color:#999;">...and ' + (names.length - 15) + ' more</div>';
    }
    listHtml += '</div>';

    // Show modal overlay matching the single-delete style.
    var overlay = document.createElement('div');
    overlay.id = 'delConfirmOverlay';
    overlay.style.cssText = 'position:fixed;top:0;left:0;width:100%;height:100%;' +
        'background:rgba(0,0,0,0.5);z-index:10000;display:flex;align-items:center;justify-content:center;';
    overlay.innerHTML =
        '<div style="background:#2c2c2c;border:1px solid #555;border-radius:8px;padding:20px 30px;' +
        'max-width:450px;color:#eee;font-size:14px;text-align:center;">' +
        '<p style="margin-bottom:5px;">Delete <b>' + names.length + ' selected item(s)</b>?</p>' +
        listHtml +
        '<button id="delMultiOk" style="margin-right:10px;padding:6px 20px;cursor:pointer;' +
        'background:#c33;color:#fff;border:1px solid #a22;border-radius:4px;">Delete All</button>' +
        '<button id="delMultiCancel" style="padding:6px 20px;cursor:pointer;' +
        'background:#555;color:#fff;border:1px solid #444;border-radius:4px;">Cancel</button></div>';
    document.body.appendChild(overlay);

    document.getElementById('delMultiOk').onclick = function() {
        // Replace modal content with a prominent progress display.
        var total = names.length;
        overlay.querySelector('div').innerHTML =
            '<p style="margin-bottom:12px;color:#eee;font-size:16px;font-weight:bold;">' +
            '<i class="fa fa-trash" style="color:#c33;margin-right:8px;"></i>Deleting ' + total + ' item(s)...</p>' +
            '<div style="background:#444;border-radius:4px;height:20px;margin:12px 0;overflow:hidden;">' +
            '<div id="delMultiBar" style="background:#c33;height:100%;width:0%;transition:width 0.2s;border-radius:4px;"></div></div>' +
            '<p id="delMultiCount" style="color:#ccc;font-size:13px;margin:8px 0;">0 / ' + total + '</p>' +
            '<p id="delMultiName" style="color:#999;font-size:11px;word-break:break-all;min-height:16px;"></p>';

        var idx = 0;
        var errors = 0;
        function deleteNext() {
            if (idx >= total) {
                // Show completion briefly before reloading.
                var bar = document.getElementById('delMultiBar');
                var count = document.getElementById('delMultiCount');
                var fname = document.getElementById('delMultiName');
                if (bar) bar.style.background = '#5cb85c';
                if (count) count.textContent = 'Complete! Deleted ' + (total - errors) + ' of ' + total + ' item(s).';
                if (count) count.style.color = '#5cb85c';
                if (fname) fname.textContent = errors > 0 ? errors + ' failed' : 'Reloading...';
                setTimeout(function() {
                    document.body.removeChild(overlay);
                    location.reload();
                }, 1200);
                return;
            }
            var pct = Math.round(((idx + 1) / total) * 100);
            var bar = document.getElementById('delMultiBar');
            var count = document.getElementById('delMultiCount');
            var fname = document.getElementById('delMultiName');
            if (bar) bar.style.width = pct + '%';
            if (count) count.textContent = (idx + 1) + ' / ' + total;
            if (fname) fname.textContent = names[idx];

            var name = names[idx++];
            var url = '?cmd=del&name=' + encodeURIComponent(name) + '&dir=' + encodeURIComponent(dir);
            // Use a small timeout to allow the browser to repaint the progress bar.
            setTimeout(function() {
                fetch(url).then(function() { deleteNext(); }).catch(function() { errors++; deleteNext(); });
            }, 50);
        }
        deleteNext();
    };

    document.getElementById('delMultiCancel').onclick = function() {
        document.body.removeChild(overlay);
    };
}

// Download all selected items one at a time with a progress modal.
// Files are downloaded individually; directories are downloaded as tar archives.
function downloadSelected() {
    var checked = document.querySelectorAll('.file-select:checked');
    if (checked.length === 0) return;

    var files = [];
    checked.forEach(function(cb) {
        files.push({
            name: cb.getAttribute('data-name'),
            dir:  cb.getAttribute('data-dir'),
            type: cb.getAttribute('data-type') || 'file'
        });
    });
    var total = files.length;

    // Build confirmation modal with file list (same style as delete).
    var listHtml = '<div style="text-align:left;max-height:200px;overflow-y:auto;margin:10px 0;' +
        'padding:8px 12px;background:#1a1a1a;border-radius:4px;font-size:12px;line-height:1.6;">';
    var showCount = Math.min(total, 15);
    for (var i = 0; i < showCount; i++) {
        var icon = files[i].type === 'directory' ? '<i class="fa fa-folder" style="color:#da4;margin-right:4px;"></i>' : '';
        listHtml += '<div>' + icon + files[i].name + (files[i].type === 'directory' ? ' (.tar)' : '') + '</div>';
    }
    if (total > 15) {
        listHtml += '<div style="color:#999;">...and ' + (total - 15) + ' more</div>';
    }
    listHtml += '</div>';

    var overlay = document.createElement('div');
    overlay.id = 'dlConfirmOverlay';
    overlay.style.cssText = 'position:fixed;top:0;left:0;width:100%;height:100%;' +
        'background:rgba(0,0,0,0.5);z-index:10000;display:flex;align-items:center;justify-content:center;';
    overlay.innerHTML =
        '<div style="background:#2c2c2c;border:1px solid #555;border-radius:8px;padding:20px 30px;' +
        'max-width:450px;color:#eee;font-size:14px;text-align:center;">' +
        '<p style="margin-bottom:5px;">Download <b>' + total + ' selected item(s)</b>?</p>' +
        listHtml +
        '<button id="dlMultiOk" style="margin-right:10px;padding:6px 20px;cursor:pointer;' +
        'background:#39c;color:#fff;border:1px solid #28b;border-radius:4px;">Download All</button>' +
        '<button id="dlMultiCancel" style="padding:6px 20px;cursor:pointer;' +
        'background:#555;color:#fff;border:1px solid #444;border-radius:4px;">Cancel</button></div>';
    document.body.appendChild(overlay);

    document.getElementById('dlMultiOk').onclick = function() {
        // Replace modal content with progress display.
        overlay.querySelector('div').innerHTML =
            '<p style="margin-bottom:12px;color:#eee;font-size:16px;font-weight:bold;">' +
            '<i class="fa fa-download" style="color:#39c;margin-right:8px;"></i>Downloading ' + total + ' item(s)...</p>' +
            '<div style="background:#444;border-radius:4px;height:20px;margin:12px 0;overflow:hidden;">' +
            '<div id="dlMultiBar" style="background:#39c;height:100%;width:0%;transition:width 0.2s;border-radius:4px;"></div></div>' +
            '<p id="dlMultiCount" style="color:#ccc;font-size:13px;margin:8px 0;">0 / ' + total + '</p>' +
            '<p id="dlMultiName" style="color:#999;font-size:11px;word-break:break-all;min-height:16px;"></p>';

        var idx = 0;
        var errors = 0;
        function downloadNext() {
            if (idx >= total) {
                var bar = document.getElementById('dlMultiBar');
                var count = document.getElementById('dlMultiCount');
                var fname = document.getElementById('dlMultiName');
                if (bar) bar.style.background = '#5cb85c';
                if (count) { count.textContent = 'Complete! Downloaded ' + (total - errors) + ' of ' + total + ' item(s).'; count.style.color = '#5cb85c'; }
                if (fname) fname.textContent = errors > 0 ? errors + ' failed' : '';
                // Clear all selections and hide action buttons.
                document.querySelectorAll('.file-select:checked').forEach(function(cb) { cb.checked = false; });
                var selectAll = document.getElementById('selectAll');
                if (selectAll) selectAll.checked = false;
                updateDeleteSelectedBtn();
                setTimeout(function() { document.body.removeChild(overlay); }, 1500);
                return;
            }
            var pct = Math.round(((idx + 1) / total) * 100);
            var bar = document.getElementById('dlMultiBar');
            var count = document.getElementById('dlMultiCount');
            var fname = document.getElementById('dlMultiName');
            if (bar) bar.style.width = pct + '%';
            if (count) count.textContent = (idx + 1) + ' / ' + total;

            var f = files[idx];
            var isDir = f.type === 'directory';
            var displayName = f.name + (isDir ? ' (.tar)' : '');
            if (fname) fname.textContent = displayName;
            idx++;

            // Directories use /data/downloaddir/ (returns tar), files use /data/download/.
            var url = isDir
                ? '/data/downloaddir/?name=' + encodeURIComponent(f.name) + '&dir=' + encodeURIComponent(f.dir)
                : '/data/download/?name=' + encodeURIComponent(f.name) + '&dir=' + encodeURIComponent(f.dir);
            var saveName = isDir ? f.name + '.tar' : f.name;

            setTimeout(function() {
                fetch(url, { method: 'GET', headers: { 'Accept': 'application/octet-stream' } })
                    .then(function(response) {
                        if (!response.ok) throw new Error('HTTP ' + response.status);
                        return response.blob();
                    })
                    .then(function(blob) {
                        var objUrl = window.URL.createObjectURL(blob);
                        var link = document.createElement('a');
                        link.href = objUrl;
                        link.download = saveName;
                        document.body.appendChild(link);
                        link.click();
                        document.body.removeChild(link);
                        window.URL.revokeObjectURL(objUrl);
                        downloadNext();
                    })
                    .catch(function() { errors++; downloadNext(); });
            }, 50);
        }
        downloadNext();
    };

    document.getElementById('dlMultiCancel').onclick = function() {
        document.body.removeChild(overlay);
    };
}

// ---------------------------------------------------------------------------
//  Client-side column sorting for the file manager table.
//  Clicking a column header toggles ascending/descending sort.
//  The first two rows (up-level link + upload controls) are kept at the top;
//  only the file/directory data rows are sorted.
// ---------------------------------------------------------------------------
(function() {
    // Track current sort state.
    var currentCol = -1;
    var ascending = true;

    document.addEventListener('click', function(e) {
        var th = e.target.closest('th[data-sort-col]');
        if (!th) return;

        var col = parseInt(th.getAttribute('data-sort-col'), 10);
        var sortType = th.getAttribute('data-sort-type') || 'text';
        var table = th.closest('table');
        if (!table) return;

        var tbody = table.querySelector('tbody');
        if (!tbody) return;

        // Toggle direction if clicking the same column, otherwise ascending.
        if (col === currentCol) {
            ascending = !ascending;
        } else {
            currentCol = col;
            ascending = true;
        }

        // Collect all rows. The first rows may be [up level] and upload controls —
        // identify data rows by the per-entry select checkbox (present on every file AND
        // directory row; directories render their Name as a link, not a rename form, so we
        // must NOT key off the rename form's oldname input here).
        var allRows = Array.prototype.slice.call(tbody.querySelectorAll('tr'));
        var fixedRows = [];
        var dataRows = [];
        allRows.forEach(function(row) {
            if (row.querySelector('input.file-select')) {
                dataRows.push(row);
            } else {
                fixedRows.push(row);
            }
        });

        // Sort data rows.
        dataRows.sort(function(a, b) {
            var cellA = a.cells[col];
            var cellB = b.cells[col];
            if (!cellA || !cellB) return 0;

            var valA, valB;
            if (sortType === 'num') {
                // Extract numeric value (from size column text content).
                valA = parseFloat(cellA.textContent.replace(/[^0-9.-]/g, '')) || 0;
                valB = parseFloat(cellB.textContent.replace(/[^0-9.-]/g, '')) || 0;
            } else {
                // Text sort: use the input value for column 0 (name), textContent otherwise.
                var inputA = cellA.querySelector('input[name="name"]');
                var inputB = cellB.querySelector('input[name="name"]');
                valA = (inputA ? inputA.value : cellA.textContent).toLowerCase();
                valB = (inputB ? inputB.value : cellB.textContent).toLowerCase();
            }

            if (valA < valB) return ascending ? -1 : 1;
            if (valA > valB) return ascending ? 1 : -1;
            return 0;
        });

        // Re-append rows: fixed rows first, then sorted data rows.
        fixedRows.forEach(function(row) { tbody.appendChild(row); });
        dataRows.forEach(function(row) { tbody.appendChild(row); });

        // Update sort indicator icons.
        table.querySelectorAll('th[data-sort-col] .fa').forEach(function(icon) {
            icon.className = 'fa fa-sort';
            icon.style.color = '#999';
        });
        var icon = th.querySelector('.fa');
        if (icon) {
            icon.className = ascending ? 'fa fa-sort-asc' : 'fa fa-sort-desc';
            icon.style.color = '#333';
        }
    });
})();
