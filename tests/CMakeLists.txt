add_executable(openatmos-tests test_dsp.cpp)
target_link_libraries(openatmos-tests PRIVATE openatmos_dsp)
add_test(NAME openatmos-tests COMMAND openatmos-tests)

# Android engine DSP core (platform-free headers + KissFFT), host-tested.
find_package(Threads REQUIRED)
add_executable(spatial-engine-tests test_engine_core.cpp
  ../app/src/main/cpp/HrtfBank.cpp
  ../app/src/main/cpp/kiss_fft.c
  ../app/src/main/cpp/kiss_fftr.c)
target_include_directories(spatial-engine-tests PRIVATE ../app/src/main/cpp)
target_link_libraries(spatial-engine-tests PRIVATE Threads::Threads m)
add_test(NAME spatial-engine-tests COMMAND spatial-engine-tests)
