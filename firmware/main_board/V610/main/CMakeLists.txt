set(SRCS main.c board.c tasks.c services/system.c)
set(REQUIRES doitduck)
if(DOITDUCK_WEB)
    list(APPEND SRCS services/web.c)
endif()
if(DOITDUCK_VOICE)
    list(APPEND SRCS services/voice.c)
endif()
if(DOITDUCK_GESTURE)
    list(APPEND SRCS services/gesture.c)
endif()
if(DOITDUCK_WIFI)
    list(APPEND SRCS services/wifi.c)
endif()
if(DOITDUCK_BLUFI)
    list(APPEND SRCS services/blufi.c)
    list(APPEND REQUIRES blufi)
endif()
if(DOITDUCK_TOF)
    list(APPEND SRCS services/tof.c)
endif()

hifw_component_register(
    SRCS ${SRCS}
    INCLUDE_DIRS .
    REQUIRES ${REQUIRES}
    COMPILE_OPTIONS ${DOITDUCK_CFLAGS} ${DOITDUCK_CONFIG_FLAGS})
