function rebootRP2350() {
  fetch('/reboot/rp2350')
    .then(response => {
      if (response.ok) {
	void(0);
      } else {
        modalAlert('Reboot failed: ' + response.status);
      }
    })
    .catch(err => {
      modalAlert('Error: ' + err);
    });
}

function rebootHost() {
  fetch('/reboot/host')
    .then(response => {
      if (response.ok) {
	void(0);
      } else {
        modalAlert('Reboot failed: ' + response.status);
      }
    })
    .catch(err => {
      modalAlert('Error: ' + err);
    });
}

function rebootRP2350Boot() {
  fetch('/reboot/rp2350boot')
    .then(response => {
      if (response.ok) {
        modalAlert('RP2350 entered UF2 boot mode via bootloader. Connect USB and drag-drop a UF2 file to flash.');
      } else {
        modalAlert('UF2 boot mode failed: ' + response.status);
      }
    })
    .catch(err => {
      modalAlert('Error: ' + err);
    });
}

function rebootRP2350BootApp() {
  fetch('/reboot/rp2350uf2')
    .then(response => {
      if (response.ok) {
        modalAlert('RP2350 entered UF2 boot mode via app. Connect USB and drag-drop a UF2 file to flash.');
      } else {
        modalAlert('UF2 boot mode (app) failed: ' + response.status);
      }
    })
    .catch(err => {
      modalAlert('Error: ' + err);
    });
}

function rebootIPL() {
  fetch('/reboot/ipl')
    .then(response => {
      if (response.ok) {
	void(0);
      } else {
        modalAlert('IPL Reset failed: ' + response.status);
      }
    })
    .catch(err => {
      modalAlert('Error: ' + err);
    });
}

function reloadConfig() {
  fetch('/tasks/reloadcfg')
    .then(response => {
      if (response.ok) {
	void(0);
      } else {
        modalAlert('Reload failed: ' + response.status);
      }
    })
    .catch(err => {
      modalAlert('Error: ' + err);
    });
}

// Switch the active RP2350 firmware partition (1 or 2). The RP2350 makes the chosen partition
// active and reboots into it. Mirrors the POST used on the RP2350 Firmware page (/data/rp2350,
// activepartition=N) so partition switching is available without going through a firmware upload.
function activatePartition(partition) {
  modalConfirm('Activate firmware Partition ' + partition + '?\n\nThe RP2350 will make this partition active and reboot into it.', function() {
    fetch('/data/rp2350', {
      method: 'POST',
      headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
      body: 'activepartition=' + encodeURIComponent(partition)
    })
      .then(response => {
        if (response.ok) {
          modalAlert('Partition ' + partition + ' activated - the RP2350 is rebooting.');
        } else {
          modalAlert('Activate Partition ' + partition + ' failed: ' + response.status);
        }
      })
      .catch(() => {
        // A successful activation reboots the RP2350, which can drop the connection before the
        // response arrives - treat a network error here as "reboot in progress", not a failure.
        modalAlert('Partition ' + partition + ' activation requested - the RP2350 is rebooting.');
      });
  });
}
