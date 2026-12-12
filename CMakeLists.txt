cmake_minimum_required(VERSION 3.20)
project(OpenAtmos VERSION 0.1.0 LANGUAGES C CXX)

option(OPENATMOS_FETCH_MYSOFA "Fetch libmysofa for SOFA HRTF loading" ON)
option(OPENATMOS_BUILD_TESTS "Build DSP tests" ON)
option(OPENATMOS_BUILD_CLI "Build WAV command-line renderer" ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
if(OPENATMOS_FETCH_MYSOFA)
  find_package(ZLIB REQUIRED)
  set(BUILD_TESTS OFF CACHE BOOL "Disable libmysofa tests" FORCE)
  set(BUILD_STATIC_LIBS ON CACHE BOOL "Build static libmysofa" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build static dependencies" FORCE)
  FetchContent_Declare(libmysofa
    GIT_REPOSITORY https://github.com/hoene/libmysofa.git
    GIT_TAG v1.3.5
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(libmysofa)
endif()

add_subdirectory(dsp-core)
if(OPENATMOS_BUILD_CLI)
  add_subdirectory(desktop-cli)
endif()
if(OPENATMOS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
