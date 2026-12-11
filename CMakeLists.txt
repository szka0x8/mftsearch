cmake_minimum_required(VERSION 3.20)
project(mftsearch LANGUAGES C RC)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(mftsearch WIN32 main.c index.c bar.c tray.c menu.c ui.c mftsearch.rc)
target_compile_definitions(mftsearch PRIVATE UNICODE _UNICODE)
target_link_libraries(mftsearch PRIVATE comctl32 shell32 ole32 dwmapi)
target_link_options(mftsearch PRIVATE "/MANIFESTUAC:level='requireAdministrator'")
