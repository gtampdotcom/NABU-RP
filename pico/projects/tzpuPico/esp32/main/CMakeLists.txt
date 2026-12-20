set(COMPONENT_SRCS tzpuPico.cpp NVS.cpp WiFi.cpp untar.c CommandProcessor.cpp FSPI.cpp SDCard.cpp esp_efuse_custom_table.c IO.cpp cJSON.c)
set(COMPONENT_ADD_INCLUDEDIRS "." "include")
#set(COMPONENT_EMBED_FILES upload_script.html)

register_component(vfs)

#cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL _my_hook())
#function(_my_hook)
#  message("HELLO THERE THIS IS ME")
#endfunction(_my_hook)

