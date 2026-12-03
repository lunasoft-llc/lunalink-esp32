# ESP-IDF component. The host build (host/CMakeLists.txt) compiles the same core sources directly.
file(GLOB LL_CORE "src/*.c")
file(GLOB LL_MPACK "third_party/mpack/*.c")
file(GLOB LL_LZ4 "third_party/lz4/*.c")
file(GLOB LL_PORT "port/esp/*.c" "port/vfs/*.c")
idf_component_register(
  SRCS ${LL_CORE} ${LL_MPACK} ${LL_LZ4} ${LL_PORT}
  INCLUDE_DIRS "include" "port/esp/include" "port/vfs/include"
  PRIV_INCLUDE_DIRS "third_party/mpack" "third_party/lz4"
  REQUIRES nvs_flash lwip esp_timer
  PRIV_REQUIRES esp-tls mbedtls littlefs)
target_compile_definitions(${COMPONENT_LIB} PRIVATE MPACK_EXTENSIONS=0 MPACK_STDIO=0)
# Vendored third-party code: keep its warnings visible but never fatal.
set_source_files_properties(${LL_MPACK} ${LL_LZ4} PROPERTIES COMPILE_OPTIONS "-Wno-error")
