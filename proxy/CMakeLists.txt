cmake_minimum_required(VERSION 3.20)
project(queryshield_proxy VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_library(HIREDIS_LIBRARY NAMES hiredis REQUIRED)
find_path(HIREDIS_INCLUDE_DIR NAMES hiredis/hiredis.h REQUIRED)

add_executable(queryshield_proxy
    src/main.cpp
    src/wire_protocol.cpp
    src/guardrail.cpp
    src/fingerprinter.cpp
    src/redis_client.cpp
    src/proxy_server.cpp
)

target_include_directories(queryshield_proxy PRIVATE include ${HIREDIS_INCLUDE_DIR})
target_link_libraries(queryshield_proxy PRIVATE OpenSSL::Crypto Threads::Threads ${HIREDIS_LIBRARY})

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(queryshield_proxy PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS queryshield_proxy RUNTIME DESTINATION bin)