cmake_minimum_required(VERSION 3.16)
project(minitg_client LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(minitg-client
    src/main.cpp
    src/api_client.cpp
    src/http_client.cpp
    src/json.cpp
)
target_include_directories(minitg-client PRIVATE src)

# Опция: использовать libcurl вместо системного вызова curl.
option(MINITG_USE_LIBCURL "Link against libcurl instead of shelling out to curl" OFF)
if(MINITG_USE_LIBCURL)
    find_package(CURL REQUIRED)
    target_compile_definitions(minitg-client PRIVATE MINITG_HAVE_CURL)
    target_link_libraries(minitg-client PRIVATE CURL::libcurl)
endif()

if(WIN32)
    # windows.h используется в http_client.cpp; ничего дополнительно линковать не нужно.
endif()
