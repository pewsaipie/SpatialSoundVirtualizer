add_library(openatmos_dsp STATIC
  src/fft.cpp
  src/convolution.cpp
  src/upmixer.cpp
  src/room.cpp
  src/limiter.cpp
  src/renderer.cpp)
target_include_directories(openatmos_dsp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(openatmos_dsp PUBLIC cxx_std_17)
target_compile_options(openatmos_dsp PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic;-Wconversion;-Wshadow>)
if(TARGET mysofa-static)
  target_link_libraries(openatmos_dsp PRIVATE mysofa-static)
  # libmysofa generates mysofa_export.h in its binary src directory, but its
  # CMake target does not publish that generated-header include path.
  target_include_directories(openatmos_dsp PRIVATE "${libmysofa_BINARY_DIR}/src")
  target_compile_definitions(openatmos_dsp PRIVATE OPENATMOS_HAS_MYSOFA=1)
endif()
