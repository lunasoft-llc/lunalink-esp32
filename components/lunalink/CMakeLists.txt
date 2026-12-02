# ESP-IDF component. The host build (host/CMakeLists.txt) compiles the same core sources directly.
file(GLOB LL_CORE "src/*.c")
file(GLOB LL_MPACK "third_party/mpack/*.c")
file(GLOB LL_PORT "port/esp/*.c")
idf_component_register(
  SRCS ${LL_CORE} ${LL_MPACK} ${LL_PORT}
  INCLUDE_DIRS "include" "port/esp/include"
  PRIV_INCLUDE_DIRS "third_party/mpack"
  REQUIRES nvs_flash lwip esp_timer)
target_compile_definitions(${COMPONENT_LIB} PRIVATE MPACK_EXTENSIONS=0 MPACK_STDIO=0)
# Vendored third-party code: keep its warnings visible but never fatal.
set_source_files_properties(${LL_MPACK} PROPERTIES COMPILE_OPTIONS "-Wno-error")
