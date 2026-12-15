cmake_minimum_required(VERSION 3.16)
project(ai_http_cpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_QT_CLIENT "Build the Qt desktop client" ON)
option(BUILD_SERVER "Build the HTTP server and server tools" ON)

# 子目录负责各自的目标，产物仍放在构建根目录，兼容已有启动命令。
if(NOT DEFINED CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
if(NOT DEFINED CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()

if(BUILD_SERVER)
    find_package(Threads REQUIRED)
    find_package(Boost 1.75 REQUIRED)
    include(CTest)

    add_subdirectory(HttpServer)
    add_subdirectory(AIApps/ChatServer)
    if(BUILD_TESTING)
        add_subdirectory(tests)
    endif()
endif()

if(BUILD_QT_CLIENT)
    add_subdirectory(AIApps/ChatClient)
endif()
