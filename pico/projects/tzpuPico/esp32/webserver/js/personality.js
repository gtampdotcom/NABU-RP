$(document).ready(function() {

    $("#selectPersonaBtn").click(function() {

        // Get selected values
        var p1 = $('input[name="partition1"]:checked').val();
        var p2 = $('input[name="partition2"]:checked').val();

        // Basic validation
        if (!p1 || !p2) {
            $("#personaMsg")
                .removeClass("alert-success alert-danger")
                .addClass("alert-warning")
                .text("Please select a persona for both partitions.")
                .show();
            return;
        }

        // Prepare data
        var data = {
            partition1: p1,
            partition2: p2
        };

        // Disable button during request
        $("#selectPersonaBtn").prop("disabled", true);

        $.ajax({
            url: "/data/persona",
            type: "POST",
            data: data,
            // dataType: "json",   ← comment this out during debugging

            success: function(response, textStatus, jqXHR) {
                console.log("Raw success response:", response);  // keep for debugging
            
                var msg = "";
                var alertClass = "alert-success";
            
                // Handle plain string (your current case) or object
                if (typeof response === 'string') {
                    msg = response;  // ← this is your <font>...</font> string
                } else if (typeof response === 'object' && response !== null) {
                    if (response.message) {
                        msg = response.message;
                    } else if (response.error) {
                        msg = response.error;
                        alertClass = "alert-danger";
                    } else {
                        msg = "Update completed.";
                    }
                } else {
                    msg = "Update completed (unexpected format).";
                }
            
                $("#personaMsg")
                    .removeClass("alert-success alert-danger alert-warning")
                    .addClass(alertClass)
                    .html(msg)          // ← changed from .text() to .html()
                    .show();
            
                $("#selectPersonaBtn").prop("disabled", false);
            },
            
            error: function(jqXHR, textStatus, errorThrown) {
                console.log("AJAX error:", textStatus, errorThrown);
                console.log("Response text:", jqXHR.responseText);
            
                var msg = jqXHR.responseText || "Failed to update personalities.";
            
                $("#personaMsg")
                    .removeClass("alert-success alert-warning")
                    .addClass("alert-danger")
                    .html(msg)          // ← changed here too
                    .show();
            
                $("#selectPersonaBtn").prop("disabled", false);
            }
        });
    });
});
