# DoitDuck on the ESP32-P4-A (ESPP4-A module, ESP-IDF 6.2), on the CV610 connection board.
#
#   cd firmware/main_board/ESPP4-A
#   idf.py set-target esp32p4 && idf.py build
#   idf.py -p /dev/ttyUSB0 flash monitor
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(COMPILE_DEFINITIONS "CONFIG_SOC_BLUFI_SUPPORTED=1" APPEND)
get_filename_component(DOITDUCK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
project(doitduck)

# The unified storage partition: assets/ (srmodels.bin, the hand models, robots/, sounds/ duck quacks, models/
# excluding .mipk for Hi3516CV610 and kws_*.bin) and data/ (user data); web/ and sounds/say/ are embedded in the app.
idf_build_get_property(python PYTHON)
idf_build_get_property(sdkconfig_path SDKCONFIG)
idf_component_get_property(ESP_SR_DIR espressif__esp-sr COMPONENT_DIR)
set(SRMODELS_BIN "${CMAKE_BINARY_DIR}/srmodels/srmodels.bin")
add_custom_command(
    OUTPUT "${SRMODELS_BIN}"
    COMMAND "${python}" "${ESP_SR_DIR}/model/movemodel.py" -d1 "${sdkconfig_path}" -d2 "${ESP_SR_DIR}" -d3 "${CMAKE_BINARY_DIR}"
    DEPENDS "${sdkconfig_path}"
    COMMENT "Packing ESP-SR models for storage partition"
    VERBATIM)
add_custom_target(doitduck_srmodels DEPENDS "${SRMODELS_BIN}")

# esp-dl's hand detector and gesture classifier, loaded from storage (too big for the app slot).
idf_component_get_property(HAND_DETECT_DIR espressif__hand_detect COMPONENT_DIR)
idf_component_get_property(HAND_GESTURE_DIR espressif__hand_gesture_recognition COMPONENT_DIR)
set(HAND_MODELS "${HAND_DETECT_DIR}/models/p4/espdet_pico_224_224_hand.espdl"
    "${HAND_GESTURE_DIR}/models/p4/mobilenetv2_0_5_128_128_gesture.espdl")
string(REPLACE ";" "|" HAND_MODELS "${HAND_MODELS}")

set(STORAGE_DIR "${CMAKE_BINARY_DIR}/storage")
add_custom_target(doitduck_storage
    COMMAND ${CMAKE_COMMAND} -DROOT=${DOITDUCK_ROOT} -DSTORAGE=${STORAGE_DIR} -DSRMODELS=${SRMODELS_BIN} -DHAND_MODELS=${HAND_MODELS} -P ${CMAKE_CURRENT_LIST_DIR}/assets.cmake
    DEPENDS doitduck_srmodels
    VERBATIM)
littlefs_create_partition_image(storage ${STORAGE_DIR} FLASH_IN_PROJECT)
add_dependencies(littlefs_storage_bin doitduck_storage)
