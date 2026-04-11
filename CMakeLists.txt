cmake_minimum_required(VERSION 3.16)
project(cme_feed_handler CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Build type defaults ────────────────────────────────────────────────────────
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Aggressive optimisation for Release – mirrors typical HFT build flags
set(CMAKE_CXX_FLAGS_RELEASE  "-O3 -march=native -DNDEBUG -fno-omit-frame-pointer")

# Address + UB sanitisers for Debug; Thread sanitiser available via -DTSAN=ON
set(CMAKE_CXX_FLAGS_DEBUG    "-O0 -g3 -fsanitize=address,undefined -fno-sanitize-recover=all")

option(TSAN "Enable ThreadSanitiser (Debug build only)" OFF)
if(TSAN AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(CMAKE_CXX_FLAGS_DEBUG "-O1 -g3 -fsanitize=thread -fno-sanitize-recover=all")
    message(STATUS "ThreadSanitiser enabled")
endif()

# ── Target ────────────────────────────────────────────────────────────────────
add_executable(cme_feed_handler
    src/main.cpp
    src/multicast_receiver.cpp
    src/feed_simulator.cpp
)

target_include_directories(cme_feed_handler PRIVATE src)

target_compile_options(cme_feed_handler PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
)

find_package(Threads REQUIRED)
target_link_libraries(cme_feed_handler PRIVATE Threads::Threads)

# ── Install target (optional) ─────────────────────────────────────────────────
install(TARGETS cme_feed_handler RUNTIME DESTINATION bin)

# ── Summary ───────────────────────────────────────────────────────────────────
message(STATUS "Build type  : ${CMAKE_BUILD_TYPE}")
message(STATUS "Compiler    : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
