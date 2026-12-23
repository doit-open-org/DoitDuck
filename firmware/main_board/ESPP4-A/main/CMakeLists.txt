set(IDF_BLUFI "$ENV{IDF_PATH}/examples/bluetooth/blufi/main")
set(BLUFI_SRCS "${IDF_BLUFI}/blufi_init.c" "${IDF_BLUFI}/blufi_security.c")
idf_component_register(
    SRCS main.c services/voice.c services/web.c services/system.c services/wifi.c services/tof.c services/gesture.c ${BLUFI_SRCS}
    PRIV_INCLUDE_DIRS . "${IDF_BLUFI}"
    PRIV_REQUIRES doitduck p4_wireless esp_timer esp_hw_support esp_driver_gpio esp_http_server
        esp_wifi esp_netif esp_event lwip nvs_flash bt mbedtls bootloader_support esp_app_format esp_partition app_update
        joltwallet__littlefs espressif__esp-sr)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
set_source_files_properties(${BLUFI_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-error")
