cmake_minimum_required(VERSION 3.21)
project(LumaCut VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
if(MSVC)
    add_compile_options(/utf-8 /permissive- /W4)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Multimedia MultimediaWidgets Concurrent)
add_library(luma_core STATIC
    src/Types.h src/Types.cpp
    src/MediaReader.h src/MediaReader.cpp
    src/Exporter.h src/Exporter.cpp)
target_include_directories(luma_core PUBLIC src)
target_link_libraries(luma_core PUBLIC Qt6::Gui)

add_library(luma_ui STATIC
    src/Editor.h src/Editor.cpp src/Workspace.cpp
    src/Style.h src/Style.cpp
    src/Timeline.h src/Timeline.cpp
    src/Preview.h src/Preview.cpp)
target_link_libraries(luma_ui PUBLIC luma_core Qt6::Widgets Qt6::Multimedia
    Qt6::MultimediaWidgets Qt6::Concurrent)

qt_add_executable(LumaCut WIN32 src/main.cpp)
target_link_libraries(LumaCut PRIVATE luma_ui)

include(CTest)
if(BUILD_TESTING)
    foreach(name model export preview editor)
        add_executable(test_${name} tests/${name}_test.cpp)
        if(name STREQUAL "model" OR name STREQUAL "export")
            target_link_libraries(test_${name} PRIVATE luma_core)
        else()
            target_link_libraries(test_${name} PRIVATE luma_ui)
        endif()
        add_test(NAME ${name} COMMAND test_${name})
        set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
            ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
    endforeach()
endif()
