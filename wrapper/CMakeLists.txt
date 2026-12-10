cmake_minimum_required(VERSION 3.24)
project(hp3_revived C)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "The game is 32-bit: configure with -A Win32")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# The port's DLL: System\d3d8.dll, imported by System\hppoa.exe and System\D3DDrv.dll.
add_library(d3d8 SHARED src/main.c src/registry.c src/display.c src/config.c src/engine.c src/d3d8to9.c src/dinput8.c src/test.c
            src/frames.c src/watchdog.c src/log.c src/d3d8.def)
set_target_properties(d3d8 PROPERTIES OUTPUT_NAME d3d8 RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
                      ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
target_compile_definitions(d3d8 PRIVATE WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0A00)
target_compile_options(d3d8 PRIVATE /W3 /utf-8)
target_link_libraries(d3d8 PRIVATE psapi winmm user32 gdi32 ole32 shlwapi d3d9 dxguid)
target_link_options(d3d8 PRIVATE /MAP)
