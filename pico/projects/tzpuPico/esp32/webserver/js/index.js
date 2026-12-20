function showIPConfig() 
{
    if(document.getElementById("wifiCfg0checked"))
    {
        document.getElementById("wifiCfg0checked").style.display = 'compact';
        document.getElementById("wifiCfg").style.display = 'none';

        if(document.getElementById("wifiCfg3checked"))
        {
          document.getElementById("wifiCfg3checked").style.display = 'compact';
          document.getElementById("wifiCfg3").style.display = 'none';
        } else
        {
          document.getElementById("wifiCfg3checked").style.display = 'none';
          document.getElementById("wifiCfg3").style.display = 'compact';
        }

        if(document.getElementById("wifiCfg1checked"))
        {
          document.getElementById("wifiCfg1checked").style.display = 'compact';
        } else
        {
          document.getElementById("wifiCfg1").style.display = 'none';
        }
    } else
    {
      document.getElementById("wifiCfg0").style.display = 'none';
      document.getElementById("wifiCfgchecked").style.display = 'compact';
    }
}

// Method to enable the correct side-bar menu for the underlying host interface.
function enableIfConfig()
{
//    // Create menu dynamically according to modules present.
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

function reloadConfig() {
  fetch('/tasks/reloadcfg')
    .then(response => {
      if (response.ok) {
        // Optional: show a quick message (non-blocking)
        modalAlert('RP2350 config reloaded successfully');
        // or better: add a <div id="status"> somewhere and do:
        // document.getElementById('status').innerText = 'Reloaded OK';
      } else {
        modalAlert('Reload failed: ' + response.status);
      }
    })
    .catch(err => {
      modalAlert('Error: ' + err);
    });
}

// On document load, setup the items viewable on the page according to set values.
document.addEventListener("DOMContentLoaded", function setPageDefaults()
{
    showIPConfig();
    enableIfConfig();
});

$(document).ready(function() {
  $('.dropdown-btn').on('click', function(e) {
    e.preventDefault(); // prevent page jump if it's a #

    var $this = $(this);
    var $submenu = $this.next('.submenu');

    // Close all other open menus
    $('.submenu').not($submenu).slideUp(200);
    $('.dropdown-btn').not($this).removeClass('open');

    // Toggle current one
    $this.toggleClass('open');
    $submenu.slideToggle(20);
  });

  // Optional: if you want to keep submenu open when clicking a link inside
  $('.submenu a').on('click', function() {
    // You can add active class logic here if needed
    $('.components li').removeClass('active');
    $(this).closest('li').addClass('active').closest('li').addClass('active');
  });
});
