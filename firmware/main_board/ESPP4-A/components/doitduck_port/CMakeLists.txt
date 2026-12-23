get_filename_component(DOITDUCK_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../../../doitduck" ABSOLUTE)
get_filename_component(DOITDUCK_ROOT "${DOITDUCK_DIR}/.." ABSOLUTE)
set(VL53L5CX "${DOITDUCK_DIR}/third_party/vl53l5cx")
set(EMBEDDED_ASSETS_C "${CMAKE_CURRENT_BINARY_DIR}/embedded_assets.c")

idf_component_register(
    SRCS osal.c flash.c servo.c storage.c audio.c camera.c ble.c device.c net.c opus.c udp.c gamepad.c hand.cpp
        tof/platform.c "${VL53L5CX}/vl53l5cx_api.c" "${EMBEDDED_ASSETS_C}"
    INCLUDE_DIRS . tof "${VL53L5CX}" "${DOITDUCK_DIR}/inc/port"
    REQUIRES pthread esp_driver_i2c
    PRIV_REQUIRES esp_timer esp_hw_support spi_flash esp_driver_gpio esp_driver_uart esp_driver_i2s esp_driver_jpeg esp_driver_ppa
        esp_http_client esp_wifi mbedtls espressif__esp_audio_codec espressif__esp_websocket_client espressif__mqtt
        joltwallet__littlefs p4_wireless espressif__esp_codec_dev espressif__esp_video gc4023 esp_hid
        espressif__esp-dl espressif__hand_detect espressif__hand_gesture_recognition)

idf_build_get_property(python PYTHON)
file(GLOB_RECURSE EMBED_WEB_FILES CONFIGURE_DEPENDS "${DOITDUCK_ROOT}/web/*")
list(FILTER EMBED_WEB_FILES EXCLUDE REGEX "/jmuxer\\.min\\.js$")
file(GLOB EMBED_ROBOT_FILES CONFIGURE_DEPENDS "${DOITDUCK_ROOT}/robots/*.json")
file(GLOB EMBED_SAY_FILES CONFIGURE_DEPENDS "${DOITDUCK_ROOT}/sounds/say/*.wav")
add_custom_command(
    OUTPUT "${EMBEDDED_ASSETS_C}"
    COMMAND "${python}" "${CMAKE_CURRENT_LIST_DIR}/gen_embedded.py" "${DOITDUCK_ROOT}" "${EMBEDDED_ASSETS_C}"
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/gen_embedded.py" ${EMBED_WEB_FILES} ${EMBED_ROBOT_FILES} ${EMBED_SAY_FILES}
    COMMENT "Generating embedded web and voice prompt assets"
    VERBATIM)
set_source_files_properties("${EMBEDDED_ASSETS_C}" PROPERTIES GENERATED TRUE)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=p4_wireless_hci_open" "-Wl,--wrap=ble_gattc_disc_all_svcs" "-Wl,--wrap=ble_gap_connect"
    "-Wl,--wrap=ble_gattc_exchange_mtu" "-Wl,--wrap=ble_hs_hci_cmd_tx"
    "-Wl,--wrap=esp_flash_write" "-Wl,--wrap=esp_flash_write_encrypted" "-Wl,--wrap=esp_flash_erase_region"
    "-Wl,--wrap=esp_mmu_map" "-Wl,--wrap=esp_mmu_unmap")

idf_component_get_property(ESPDL_DIR espressif__esp-dl COMPONENT_DIR)
include("${ESPDL_DIR}/cmake/compile_register.cmake")
esp_dl_compile_add_yml("${CMAKE_CURRENT_LIST_DIR}/hand_models.compile_req.yml")
# esp-dl builds itself with -O3; its kernels are assembly, so -O2 costs little speed and keeps the app in its slot.
idf_component_get_property(ESPDL_LIB espressif__esp-dl COMPONENT_LIB)
target_compile_options(${ESPDL_LIB} PRIVATE -O2)
