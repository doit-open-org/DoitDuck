# The unified storage partition's factory files, staged into STORAGE/assets (see CMakeLists.txt).
# web/, robots/ and sounds/say/ are embedded directly in the app firmware so OTA updates them.
file(REMOVE_RECURSE ${STORAGE})
file(MAKE_DIRECTORY ${STORAGE}/assets ${STORAGE}/data)
file(COPY ${ROOT}/sounds DESTINATION ${STORAGE}/assets PATTERN "say" EXCLUDE)
file(COPY ${ROOT}/models DESTINATION ${STORAGE}/assets PATTERN "*.mipk" EXCLUDE PATTERN "kws_*.bin" EXCLUDE)
file(COPY ${SRMODELS} DESTINATION ${STORAGE}/assets/models)
string(REPLACE "|" ";" HAND_MODELS "${HAND_MODELS}")
file(COPY ${HAND_MODELS} DESTINATION ${STORAGE}/assets/models)
