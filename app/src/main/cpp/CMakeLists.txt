cmake_minimum_required(VERSION 3.22)
project(spatialaudio LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Google Oboe, consumed through Gradle Prefab (buildFeatures.prefab = true).
find_package(oboe REQUIRED CONFIG)

# KissFFT (vendored, see NOTICE): only the real-FFT pair is needed.
add_library(kissfft STATIC kiss_fft.c kiss_fftr.c)
target_include_directories(kissfft PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# KissFFT runs via HrtfBank in the audio callback; without this it
# compiles at the CMake Debug default (-O0) and risks callback overruns.
target_compile_options(kissfft PRIVATE -O2)

add_library(spatialaudio SHARED
    SpatialFlacEngine.cpp
    HrtfBank.cpp
)
target_include_directories(spatialaudio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(spatialaudio PRIVATE oboe::oboe kissfft android log mediandk)
target_compile_options(spatialaudio PRIVATE -O2 -Wall)
