cmake_minimum_required(VERSION 3.15)
project(CaptureViewer CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Укажите путь к распакованной папке SDL2-devel, если не используете vcpkg
set(SDL2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SDL2")

include_directories("${SDL2_DIR}/include")
link_directories("${SDL2_DIR}/lib/x64")

add_executable(CaptureViewer WIN32 main.cpp)

target_link_libraries(CaptureViewer PRIVATE 
    SDL2
    SDL2main
    mf
    mfplat
    mfreadwrite
    mfuuid
    ole32
)

# Автоматическое копирование SDL2.dll рядом с .exe после сборки
add_custom_command(TARGET CaptureViewer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${SDL2_DIR}/lib/x64/SDL2.dll"
    $<TARGET_FILE_DIR:CaptureViewer>
)
