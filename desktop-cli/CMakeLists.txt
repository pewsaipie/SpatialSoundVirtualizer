add_executable(openatmos-render src/main.cpp)
target_link_libraries(openatmos-render PRIVATE openatmos_dsp)
target_compile_options(openatmos-render PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>)
