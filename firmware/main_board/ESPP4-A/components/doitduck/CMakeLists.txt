get_filename_component(DOITDUCK_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../../../doitduck" ABSOLUTE)
set(DOITDUCK_VOICE ON)
set(DOITDUCK_GAMEPAD ON)
set(DOITDUCK_XIAOZHI ON)
set(DOITDUCK_TOF ON)
set(DOITDUCK_GESTURE ON)
include("${DOITDUCK_DIR}/sources.cmake")
list(REMOVE_ITEM DOITDUCK_SOURCES "${DOITDUCK_DIR}/third_party/cjson/cJSON.c")
list(REMOVE_ITEM DOITDUCK_INCLUDE_DIRS "${DOITDUCK_DIR}/third_party/cjson")

idf_component_register(
    SRCS ${DOITDUCK_SOURCES}
    INCLUDE_DIRS ${DOITDUCK_INCLUDE_DIRS}
    REQUIRES doitduck_port espressif__cjson
    LDFRAGMENTS psram.lf)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
