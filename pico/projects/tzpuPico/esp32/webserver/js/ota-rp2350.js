var lastStatus = 0;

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

function setRp2350Partition(value) {
    const radios = document.getElementsByName("rp2350Partition");
    for (const radio of radios) {
        radio.checked = (radio.value === value);
    }
}
// RP2350 Firmware handlers.
document.getElementById('rp2350FirmwareUpload').onchange = function rp2350GetFirmwareFileName(e)
{
    var default_path = document.getElementById("rp2350FirmwareUpload").files[0].name;

    // Override the partition based on the selected filename.
    const filename = default_path.toLowerCase();
    if (filename.includes("0x10020000")) {
        setRp2350Partition("1");
    } else if (filename.includes("0x10520000")) {
        setRp2350Partition("2");
    }

    // Put the name of the file into the table cell.
    document.getElementById('rp2350FirmwareName').innerHTML = "<b>&#61;&gt;</b>" + default_path;
    document.getElementById('rp2350FirmwareUpgrade').value = default_path;

    // Disable select and enable upgrade/cancel.
    document.getElementById('rp2350FirmwareUploadLabel').style.display = 'none';
    document.getElementById('rp2350FirmwareUpgrade').disabled = false;
    document.getElementById('rp2350FirmwareUpgrade').style.display = 'block';
    document.getElementById('rp2350FirmwareCancel').disabled = false;
    document.getElementById('rp2350FirmwareCancel').style.display = 'block';
    document.getElementById('rp2350FirmwareMsg').innerHTML = "Press <b>Upgrade</b> to upload and flash the RP2350 firmware into the " + rpProductName() + " RP2350 MCU or <b>Cancel</b> to cancel and re-select file.";
}
document.getElementById('rp2350FirmwareCancel').onclick = function rp2350CancelFirmwareUpload(e)
{
    var default_path = document.getElementById("rp2350FirmwareUpload").files[0].name;

    // Reset the selected filename.
    document.getElementById('rp2350FirmwareName').innerHTML = "";
    document.getElementById('rp2350FirmwareUpgrade').value = [];
    clearFileInput(document.getElementById('rp2350FirmwareUpload'));

    // Enable select and disable upgrade/cancel.
    document.getElementById('rp2350FirmwareUploadLabel').style.display = 'block';
    document.getElementById('rp2350FirmwareUpgrade').disabled = true;
    document.getElementById('rp2350FirmwareUpgrade').style.display = 'none';
    document.getElementById('rp2350FirmwareCancel').disabled = true;
    document.getElementById('rp2350FirmwareCancel').style.display = 'none';
    document.getElementById('rp2350FirmwareMsg').innerHTML = "Select an RP2350 firmware image file with which to upgrade the " + rpProductName() + " RP2350 MCU.";
}

// Firmware upgrade handler.
function rp2350FirmwareUpdateProgress(e)
{
    if (e.lengthComputable)
    {
        var percentage = Math.round((e.loaded/e.total)*100);
        document.getElementById('rp2350FirmwareProgressBar').style.width = percentage + '%';
    }
    else 
    {
        document.getElementById('rp2350FirmwareProgressBar').innerHTML = "Unable to compute progress information since the total size is unknown";
    }
}
document.getElementById('rp2350FirmwareUpgrade').onclick = function rp2350FirmwareUpload()
{
    var fileInput = document.getElementById("rp2350FirmwareUpload").files;
    var partition = document.querySelector('input[name="rp2350Partition"]:checked')?.value || '1';
    var clearCfg = document.getElementById("clearConfig").checked ? "1" : "0";
    var clearHdr = document.getElementById("clearFlashHeader").checked ? "1" : "0";

    // Override the partition based on the filename — the binary's load address
    // is authoritative, so update the partition before building the URL.
    if (fileInput.length > 0) {
        var filename = fileInput[0].name.toLowerCase();
        if (filename.includes("0x10020000")) {
            partition = "1";
            setRp2350Partition("1");
        } else if (filename.includes("0x10520000")) {
            partition = "2";
            setRp2350Partition("2");
        }
    }

    // Build URL with parameters (after any filename-based partition override).
    var url = "/ota/rp2350firmware?partition=" + encodeURIComponent(partition)
            + "&clearcfg=" + clearCfg
            + "&clearhdr=" + clearHdr;

    // Reset the last status. Used to track state change.
    lastStatus = 0;

    // Client side checks, no point initiating a firmware update if the file isnt valid!
    if (fileInput.length == 0)
    {
        alert("No file selected!");
    } else if (fileInput[0].size > 16384*1024)
    {
        alert("File size must be less than 16.0MB!");
    } else 
    {
        document.getElementById("rp2350FirmwareUpload").disabled = true;
        document.getElementById("rp2350FirmwareUploadLabel").style.display = 'none';
        document.getElementById("rp2350FirmwareUpgrade").disabled = true;
        document.getElementById("rp2350PartitionRadio").disabled = true;
        document.getElementById("rp2350FirmwareUpgrade").style.display = 'none';
        document.getElementById("rp2350FirmwareCancel").style.display = 'none';
        document.getElementById("rp2350FirmwareProgress").style.display = 'block';
        document.getElementById("rp2350PartitionRadio").style.display = 'none';

        var xhttp;
        if(window.XMLHttpRequest)
        {
            xhttp = new XMLHttpRequest();
        } else
         {
            xhttp = new ActiveXObject("Microsoft.XMLHTTP");
        }

        // Install listeners to 
        xhttp.upload.addEventListener("progress", rp2350FirmwareUpdateProgress, false);
        xhttp.onreadystatechange = function() 
        {
            if (xhttp.readyState == 4) 
            {
                lastStatus = xhttp.status;
                if (xhttp.status == 200) 
                {
                    document.getElementById('rp2350FirmwareMsg').innerHTML = "<p style=\"color:green;\">Transfer complete, firmware successfully flashed onto the " + rpProductName() + " RP2350 MCU. The MCU was automatically rebooted.</p>";
                    document.getElementById("rp2350FirmwareProgress").style.display = 'none';
                    document.getElementById('rp2350FirmwareName').style.display = 'none';
                } else if (xhttp.status == 500) 
                {
                    document.getElementById('rp2350FirmwareMsg').innerHTML = "<p style=\"color:red;\">Error: " + xhttp.responseText + " - Please reset MCU and retry.</p>";
                }
                else if (xhttp.status == 0) 
                {
                    document.getElementById('rp2350FirmwareMsg').innerHTML = "<p style=\"color:red;\">Error: Server closed the connection abrubtly, flash status unknown! - Please reset MCU and retry.</p>";
                } else 
                {
                    document.getElementById('rp2350FirmwareMsg').innerHTML = "<p style=\"color:red;\">Error: " + xhttp.responseText + " - Press Reboot</p>";
                }
            }
        };
        document.getElementById('rp2350FirmwareMsg').innerHTML = "<p style=\"color:orange;\">Uploading and flashing the new firmware, please wait...</p>";
        xhttp.open("POST", url, true);
        xhttp.send(fileInput[0]);
    }
}

document.getElementById('rp2350ActivePartitionSelect').onclick = function rp2350ActivePartitionSelect(e)
{
    var partition = document.querySelector('input[name="rp2350ActivePartition"]:checked')?.value || '1';
    const url    = "/data/rp2350"
    const params = "activepartition=" + encodeURIComponent(partition);

    var xhttp;
    if(window.XMLHttpRequest)
    {
        xhttp = new XMLHttpRequest();
    } else
     {
        xhttp = new ActiveXObject("Microsoft.XMLHTTP");
    }

    // Install listeners to 
    xhttp.upload.addEventListener("progress", rp2350FirmwareUpdateProgress, false);
    xhttp.onreadystatechange = function() 
    {
        if (xhttp.readyState == 4) 
        {
            lastStatus = xhttp.status;
            if (xhttp.status == 200) 
            {
                document.getElementById('rp2350ActivePartitionMsg').innerHTML = "Partition " + partition + " activated.";
            } else if (xhttp.status == 500) 
            {
                document.getElementById('rp2350ActivePartitionMsg').innerHTML = "<p style=\"color:red;\">Error: " + xhttp.responseText + " - Please reboot RP2350 MCU and retry.</p>";
            }
            else if (xhttp.status == 0) 
            {
                document.getElementById('rp2350ActivePartitionMsg').innerHTML = "<p style=\"color:red;\">Error: Server closed the connection abrubtly, active partition status unknown! - Please reboot RP2350 MCU and retry.</p>";
            } else 
            {
                document.getElementById('rp2350FirmwareMsg').innerHTML = "<p style=\"color:red;\">Error: " + xhttp.responseText + " - Press RP2350 Reboot</p>";
            }
        }
    };
    document.getElementById('rp2350ActivePartitionMsg').innerHTML = "<p style=\"color:orange;\">Requesting Partition " + partition + " is made active, please wait....</p>";
    xhttp.open("POST", url, true);
    xhttp.send(params);
}

// Method to enable the correct side-bar menu for the underlying host interface.
function enableIfConfig()
{
//    // Create active sidebar according to enabled components.
//    if(activeInterface === "KeyInterface ")
//    {
//        document.getElementById("keyMapAvailable").style.display = 'none';
//    }
//    // Mouse interface active?
//    else if(activeInterface === "Mouse ")
//    {
//        document.getElementById("keyMapAvailable").style.display = 'none';
//        document.getElementById("mouseCfgAvailable").style.display = 'compact';
//    } else
//    {
//        document.getElementById("keyMapAvailable").style.display = 'compact';
//
//        // Secondary interface available?
//        if(secondaryInterface == "Mouse ")
//        {
//            document.getElementById("mouseCfgAvailable").style.display = 'compact';
//        } else
//        {
//            document.getElementById("mouseCfgAvailable").style.display = 'none';
//        }
//    }
}

// On document load, setup the items viewable on the page according to set values.
document.addEventListener("DOMContentLoaded", function setPageDefaults()
{
    enableIfConfig();
});
