# ESP-IDF component. The host build (host/CMakeLists.txt) compiles the same core sources directly.
file(GLOB LL_SOURCES "src/*.c" "third_party/mpack/*.c" "port/esp/*.c")
idf_component_register(
  SRCS ${LL_SOURCES}
  INCLUDE_DIRS "include" "third_party/mpack"
  REQUIRES nvs_flash lwip esp-tls)
target_compile_definitions(${COMPONENT_LIB} PUBLIC MPACK_EXTENSIONS=0 MPACK_STDIO=0)
