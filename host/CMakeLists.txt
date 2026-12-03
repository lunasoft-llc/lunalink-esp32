cmake_minimum_required(VERSION 3.16)
project(lunalink_host C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Werror)

set(ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
set(CORE ${ROOT}/components/lunalink)
set(DEMO ${CORE}/examples/demo/main)

# Portable LunaLink core, built exactly as it is on the device.
file(GLOB CORE_SOURCES ${CORE}/src/*.c)
file(GLOB MPACK_SOURCES ${CORE}/third_party/mpack/*.c)
set(LZ4_SOURCES ${CORE}/third_party/lz4/lz4.c)
add_library(lunalink STATIC ${CORE_SOURCES} ${MPACK_SOURCES} ${LZ4_SOURCES})
target_include_directories(lunalink PUBLIC ${CORE}/include ${CORE}/third_party/mpack ${CORE}/third_party/lz4)
target_compile_definitions(lunalink PUBLIC MPACK_EXTENSIONS=0 MPACK_STDIO=0)
set_source_files_properties(${MPACK_SOURCES} ${LZ4_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error")

# Segment files for the durable outbox (also used on ESP-IDF over LittleFS).
add_library(ll_vfs STATIC ${CORE}/port/vfs/ll_vfs_segio.c)
target_include_directories(ll_vfs PUBLIC ${CORE}/port/vfs/include)
target_link_libraries(ll_vfs PUBLIC lunalink)

# Flash backed sequence and command stores of the STM32 port (plain C over callbacks, tested on a RAM flash model).
add_library(ll_flash_store STATIC ${CORE}/port/stm32/ll_flash_store.c)
target_include_directories(ll_flash_store PUBLIC ${CORE}/port/stm32/include)
target_link_libraries(ll_flash_store PUBLIC lunalink)

# TLS 1.3 transport over OpenSSL (the host counterpart of port/esp/ll_esp_tls.c).
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
add_library(ll_host_tls STATIC ${CMAKE_CURRENT_LIST_DIR}/port/ll_host_tls.c)
target_include_directories(ll_host_tls PUBLIC ${CMAKE_CURRENT_LIST_DIR}/port)
target_link_libraries(ll_host_tls PUBLIC lunalink OpenSSL::SSL OpenSSL::Crypto)

add_library(unity STATIC ${ROOT}/third_party/unity/unity.c)
target_include_directories(unity PUBLIC ${ROOT}/third_party/unity)
target_compile_definitions(unity PUBLIC UNITY_INCLUDE_DOUBLE)

enable_testing()
file(GLOB TEST_SOURCES ${CMAKE_CURRENT_LIST_DIR}/tests/test_*.c)
foreach(test_source ${TEST_SOURCES})
  get_filename_component(test_name ${test_source} NAME_WE)
  add_executable(${test_name} ${test_source})
  target_link_libraries(${test_name} lunalink ll_vfs unity m)
  if(test_name STREQUAL "test_flash_store")
    target_link_libraries(${test_name} ll_flash_store)
  endif()
  if(test_name STREQUAL "test_tls")
    target_link_libraries(${test_name} ll_host_tls Threads::Threads)
  endif()
  if(test_name STREQUAL "test_demo_tags")
    target_sources(${test_name} PRIVATE ${DEMO}/demo_tags.c)
    target_include_directories(${test_name} PRIVATE ${DEMO})
  endif()
  add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# The demo node on a PC (POSIX sockets, file-backed stores), used by interop/run-interop.ps1.
add_executable(demo_host
  ${CMAKE_CURRENT_LIST_DIR}/demo_host.c
  ${CMAKE_CURRENT_LIST_DIR}/port/ll_host_socket.c
  ${CMAKE_CURRENT_LIST_DIR}/port/ll_host_store.c
  ${DEMO}/demo_tags.c)
target_include_directories(demo_host PRIVATE ${CMAKE_CURRENT_LIST_DIR}/port ${DEMO})
target_link_libraries(demo_host lunalink ll_vfs ll_host_tls)
