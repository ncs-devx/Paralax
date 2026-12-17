cmake_minimum_required(VERSION 3.21)
project(Paralax LANGUAGES C CXX RC)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(VTERM vendor/libvterm)
add_library(vterm STATIC
    ${VTERM}/src/encoding.c ${VTERM}/src/keyboard.c ${VTERM}/src/mouse.c
    ${VTERM}/src/parser.c ${VTERM}/src/pen.c ${VTERM}/src/screen.c
    ${VTERM}/src/state.c ${VTERM}/src/unicode.c ${VTERM}/src/vterm.c)
target_include_directories(vterm PUBLIC ${VTERM}/include)

add_executable(Paralax WIN32 src/main.cpp src/terminal.cpp src/mailbox.cpp src/codexlog.cpp src/pets.cpp src/clipimage.cpp src/MiTerminal.rc)
# O único executável fica na raiz do projeto.
set_target_properties(Paralax PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR})
target_include_directories(Paralax PRIVATE src vendor/picojson assets)
target_compile_definitions(Paralax PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(Paralax PRIVATE vterm user32 usp10 gdi32 shell32 ole32 uuid dwmapi comctl32 gdiplus shlwapi winmm advapi32)
if(MSVC)
    target_compile_options(Paralax PRIVATE /utf-8)
endif()
if(MINGW)
    target_link_options(Paralax PRIVATE -municode -static)
endif()
