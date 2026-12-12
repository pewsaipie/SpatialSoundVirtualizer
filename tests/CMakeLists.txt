add_executable(openatmos-tests test_dsp.cpp)
target_link_libraries(openatmos-tests PRIVATE openatmos_dsp)
add_test(NAME openatmos-tests COMMAND openatmos-tests)
