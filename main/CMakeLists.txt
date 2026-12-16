# Our ESP32 layer plus upstream Basilisk II's portable core, compiled as one component.
set(B2 ${CMAKE_CURRENT_LIST_DIR}/../third_party/macemu/BasiliskII/src)
set(GEN ${CMAKE_BINARY_DIR}/gencpu)

execute_process(
    COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/../tools/gen_cpu.sh ${B2}/uae_cpu ${GEN}
    RESULT_VARIABLE gen_result)
if(gen_result)
    message(FATAL_ERROR "generating the 68k interpreter failed")
endif()

# The setup screen's Charcoal, Geneva, Trash and Apple logo, taken from Mac OS 8.1 itself
# at build time so none of Apple's files are kept here (downloads the disk once)
set(OS8 ${CMAKE_BINARY_DIR}/setup_os8)
idf_build_get_property(python PYTHON)
# run it again when the script changes, not only when CMake is next configured
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/../tools/gen_setup_os8.py)
execute_process(
    COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/../tools/gen_setup_os8.py ${OS8}
    RESULT_VARIABLE os8_result)
if(os8_result)
    message(FATAL_ERROR "taking the setup screen's fonts from Mac OS 8.1 failed")
endif()

set(OURS
    main_esp32.cpp
    timer_esp32.cpp
    sys_esp32.cpp
    prefs_esp32.cpp
    xpram_esp32.cpp
    video_esp32.cpp
    user_strings_esp32.cpp
    control.cpp
    audio_esp32.cpp
    board_audio.c
    net.c
    board_controls.c
    controls_logic.c
    board_i2c.c
    board_card.c
    board_lcd.c
    setup.c
    setup_web.c
    setup_screen.c
    settings.c
    downloads.c
    update.c
    usb_input.c
    ether_esp32.cpp
    serial_esp32.cpp
    mac_link.c
    web_screen.c
    disks.c
    disks_web.c
    web_auth.c
    clip_esp32.cpp
    slirp_port/stubs.c)

set(CORE
    ${B2}/main.cpp ${B2}/prefs.cpp ${B2}/prefs_items.cpp ${B2}/rom_patches.cpp
    ${B2}/slot_rom.cpp ${B2}/rsrc_patches.cpp ${B2}/emul_op.cpp ${B2}/macos_util.cpp
    ${B2}/xpram.cpp ${B2}/timer.cpp ${B2}/adb.cpp ${B2}/serial.cpp ${B2}/ether.cpp
    ${B2}/sony.cpp ${B2}/disk.cpp ${B2}/cdrom.cpp ${B2}/scsi.cpp ${B2}/video.cpp
    ${B2}/audio.cpp ${B2}/user_strings.cpp
    ${B2}/dummy/scsi_dummy.cpp
    ${B2}/uae_cpu/basilisk_glue.cpp ${B2}/uae_cpu/memory.cpp ${B2}/uae_cpu/newcpu.cpp
    ${B2}/uae_cpu/readcpu.cpp ${B2}/uae_cpu/fpu/fpu_ieee.cpp
    ${GEN}/cpustbl.cpp ${GEN}/cpudefs.cpp ${GEN}/cpuemu.cpp)

# Basilisk II's slirp: the Mac's TCP/IP, carried over the board's own sockets
file(GLOB SLIRP ${B2}/slirp/*.c)
# Both slirp and lwIP are BSD's TCP/IP underneath: rename slirp's copies of the names they share
set(SLIRP_RENAMES "-Dip_input=slirp_ip_input;-Dicmp_input=slirp_icmp_input;-Dtcp_connect=slirp_tcp_connect;-Dtcp_init=slirp_tcp_init;-Dtcp_close=slirp_tcp_close;-Dtcp_input=slirp_tcp_input;-Dtcp_output=slirp_tcp_output;-Dudp_input=slirp_udp_input;-Dudp_init=slirp_udp_init")

idf_component_register(
    SRCS ${OURS} ${CORE} ${SLIRP}
    INCLUDE_DIRS . ${B2}/include ${B2}/uae_cpu ${GEN} ${B2}/slirp
    PRIV_INCLUDE_DIRS ${OS8}
    EMBED_TXTFILES web_style.css web_settings.js web_screen.js web_screen.css web_disks.js
    EMBED_FILES favicon.png  # the web pages' icon, a compact Mac drawn for this project
    REQUIRES esp_lcd esp_driver_ledc esp_driver_gpio esp_driver_sdmmc esp_driver_uart esp_driver_usb_serial_jtag
             esp_driver_i2s esp_driver_i2c
             sdmmc fatfs vfs esp_timer esp_mm esp_psram
             esp_wifi esp_netif esp_event nvs_flash
             esp_http_server esp_http_client esp-tls mbedtls esp_rom
             esp_https_ota app_update json usb vfs)

# Upstream code: quiet, fast, and no type-punning assumptions
set_source_files_properties(${CORE} PROPERTIES COMPILE_OPTIONS "-w;-O2;-fno-strict-aliasing")
set_source_files_properties(${SLIRP} PROPERTIES COMPILE_OPTIONS "-w;-O2;-fno-strict-aliasing;-I${CMAKE_CURRENT_LIST_DIR}/slirp_port;-I${B2}/slirp;${SLIRP_RENAMES}")
set_source_files_properties(${B2}/uae_cpu/memory.cpp PROPERTIES COMPILE_OPTIONS
    "-w;-O2;-fno-strict-aliasing;-include;${CMAKE_CURRENT_LIST_DIR}/psram_tables.h")
target_compile_definitions(${COMPONENT_LIB} PRIVATE FPU_IEEE=1 EMULATED_68K=1)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-variable -Wno-missing-field-initializers)
