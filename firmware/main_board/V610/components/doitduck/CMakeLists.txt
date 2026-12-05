include("${DOITDUCK_COMPONENT}/sources.cmake")

hifw_component_register(
    SRCS ${DOITDUCK_SOURCES}
    INCLUDE_DIRS ${DOITDUCK_INCLUDE_DIRS}
    REQUIRES doitduck_port
    LINK_LIBRARIES m
    COMPILE_OPTIONS ${DOITDUCK_CFLAGS})
