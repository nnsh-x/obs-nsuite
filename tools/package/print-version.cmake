# Prints the plugin version from buildspec.json, for package.bat:
#   cmake -P tools/package/print-version.cmake
file(READ "${CMAKE_CURRENT_LIST_DIR}/../../buildspec.json" buildspec)
string(JSON version GET "${buildspec}" version)
execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "${version}")
