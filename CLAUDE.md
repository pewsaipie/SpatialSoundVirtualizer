# OpenAtmos repository instructions

Read [`AGENTS.md`](AGENTS.md) before editing DSP code. Its real-time rules are mandatory: zero allocations, blocking, I/O, and logging on the audio thread; preallocate all resources in `prepare()`; publish controls through atomics/SPSC queues; support 44.1, 48, and 96 kHz. Keep callbacks bounded and exception-free. Tests must exercise the real-time contract.