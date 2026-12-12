# OpenAtmos engineering rules

These rules are mandatory for all C++ DSP and audio-callback code in this repository.

## Real-time callback contract
- `processBlock()` and any function reachable from the audio callback are **zero-allocation, bounded-work, non-blocking** code. Never call `new`, `malloc`, `free`, `std::vector::push_back`/resize, operations that can allocate (including `std::string` construction), mutexes/condition variables, file I/O, or logging there.
- Allocate/configure every buffer, delay line, filter, FFT plan/scratch area, HRTF response, and channel workspace in `prepare()`. Callback code may use only already prepared storage and bounded loops.
- Do not call SOFA/libmysofa loading, filesystem APIs, or exceptions from a callback.
- Parameter changes cross the UI/control-to-DSP boundary using atomics or a correctly implemented SPSC lock-free queue. No shared mutable non-atomic state.
- The engine must run at 44.1, 48, and 96 kHz; all sample-rate-dependent state is configured in `prepare(sampleRate, ...)`.
- Validate dimensions/configuration before processing. Document callback ownership, channel layout, latency, and maximum block size.

## Code review checklist
Every DSP change must preserve these constraints and add/update tests. Avoid hidden allocation in standard-library calls and avoid unbounded loops. Build/test using the documented CMake commands.