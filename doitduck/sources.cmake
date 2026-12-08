set(DOITDUCK_SOURCES
    src/core/arbiter.c src/core/bus.c src/core/motion.c src/core/policy.c
    src/app/app.c src/app/calib.c src/app/config.c src/app/policies.c src/app/sound.c
    src/api/api.c
    third_party/cjson/cJSON.c)
if(DOITDUCK_GAMEPAD)
    list(APPEND DOITDUCK_SOURCES src/features/gamepad.c)
endif()
if(DOITDUCK_VOICE)
    list(APPEND DOITDUCK_SOURCES src/features/voice.c)
endif()
if(DOITDUCK_XIAOZHI)
    list(APPEND DOITDUCK_SOURCES src/features/xiaozhi/xiaozhi.c src/features/xiaozhi/mcp.c)
endif()
if(DOITDUCK_GESTURE)
    list(APPEND DOITDUCK_SOURCES src/features/gesture.c)
endif()
if(DOITDUCK_TOF)
    list(APPEND DOITDUCK_SOURCES src/features/tof.c)
endif()
list(TRANSFORM DOITDUCK_SOURCES PREPEND "${CMAKE_CURRENT_LIST_DIR}/")

set(DOITDUCK_INCLUDE_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/inc"
    "${CMAKE_CURRENT_LIST_DIR}/inc/port"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/cjson")
