# DSP core

All methods named `processBlock` are designed for a single audio-thread caller after successful `prepare()`. Control-thread methods (`prepare`, `loadSofa`, and convolver impulse setup) must not race processing. Buffers are planar float32; `Renderer` owns its fixed capacity storage and returns immediately for invalid/oversized blocks. It has no algorithmic latency. The initial HRTF table maps the 12 virtual speakers to two ear filters each; without loading a SOFA, filters are identity impulses.

The FIR engine uses radix-2 FFT overlap-save convolution, with filter transforms and scratch arrays set up off-callback. The room effect is an eight-delay diffuse feedback network; it is intentionally lightweight and is not a measured room impulse response. The limiter is sample-peak (not oversampled true-peak) with immediate attenuation and smoothed release. Those simplifications are explicitly part of this initial scaffold, not claims of full production DSP.
