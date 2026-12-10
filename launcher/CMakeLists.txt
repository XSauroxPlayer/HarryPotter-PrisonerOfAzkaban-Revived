cmake_minimum_required(VERSION 3.24)
project(hp3_launcher C RC)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# HarryPotterAzkaban.exe: asks the language and the display mode, then starts System\hppoa.exe from the game folder.
# The icon is the game's (Help\hppoa.ico, copied to build\ by build.bat).
add_executable(launcher WIN32 launcher.c launcher.rc launcher.manifest)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/build/hppoa.ico)
  target_compile_definitions(launcher PRIVATE HP3_ICON)
endif()
set_target_properties(launcher PROPERTIES OUTPUT_NAME HarryPotterAzkaban)
target_compile_definitions(launcher PRIVATE UNICODE _UNICODE)
target_compile_options(launcher PRIVATE /W3 /utf-8)
target_link_libraries(launcher PRIVATE shell32 user32)
