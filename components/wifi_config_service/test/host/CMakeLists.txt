cmake_minimum_required(VERSION 3.16)
project(d2b_http_adapter_host_test C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(IDF_PATH "$ENV{IDF_PATH}" CACHE PATH "ESP-IDF v5.5.4 source (read-only)")
if(NOT EXISTS "${IDF_PATH}/components/esp_http_server/src/httpd_ws.c")
    message(FATAL_ERROR "Set IDF_PATH to ESP-IDF v5.5.4; its real WebSocket implementation is required")
endif()
# Copy only to resolve the private header against our syscall/RTOS shim.
# No edits, extraction, or replacement of the SDK's WebSocket functions.
configure_file("${IDF_PATH}/components/esp_http_server/src/httpd_ws.c" "httpd_ws.c" COPYONLY)
file(SHA256 "${CMAKE_CURRENT_BINARY_DIR}/httpd_ws.c" IDF_WS_SHA256)
message(STATUS "ESP-IDF httpd_ws.c SHA256=${IDF_WS_SHA256}")
set(D2B_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../d2b_stream)
set(SYNTH_ROOT ${D2B_ROOT}/../d2b_synthetic_source)
add_executable(d2b_http_adapter_test test_adapter.cpp "${CMAKE_CURRENT_BINARY_DIR}/httpd_ws.c"
    ${D2B_ROOT}/protocol.cpp ${D2B_ROOT}/control_session.cpp
    ${D2B_ROOT}/pcm_session.cpp ${D2B_ROOT}/transport_lifecycle.cpp
    ${SYNTH_ROOT}/synthetic_source.cpp)
target_include_directories(d2b_http_adapter_test PRIVATE stubs ../../include
    ${D2B_ROOT}/include ${SYNTH_ROOT}/include)
target_compile_definitions(d2b_http_adapter_test PRIVATE CONFIG_STACKCHAN_D2B_SYNTHETIC_SOURCE=1)
target_compile_options(d2b_http_adapter_test PRIVATE -Wall -Wextra -ffunction-sections -fdata-sections)
target_link_options(d2b_http_adapter_test PRIVATE -Wl,--gc-sections)
target_link_libraries(d2b_http_adapter_test PRIVATE pthread)
enable_testing()
add_test(NAME d2b_http_adapter COMMAND d2b_http_adapter_test)
set_tests_properties(d2b_http_adapter PROPERTIES TIMEOUT 15)
