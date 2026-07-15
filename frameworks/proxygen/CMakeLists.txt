cmake_minimum_required(VERSION 3.13)
project(httparena_proxygen LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Selects which server to build: "classic" (proxygen::HTTPServer, H1+H2) or
# "coro" (proxygen::coro::HTTPServer, H1+H2+H2c+H3). Set via -DSERVER_TARGET.
set(SERVER_TARGET "classic" CACHE STRING "classic or coro")

find_package(proxygen CONFIG REQUIRED)

if(SERVER_TARGET STREQUAL "coro")
  add_executable(server src/coro_server.cpp)
  # The coro server API is folded into the core proxygen library.
  target_link_libraries(server PRIVATE proxygen::proxygen)
else()
  add_executable(server src/classic_server.cpp)
  # proxygenhqserver provides the HQServer (HTTP/3) sample used for baseline-h3.
  target_link_libraries(server PRIVATE
    proxygen::proxygenhttpserver
    proxygen::proxygenhqserver)
endif()
