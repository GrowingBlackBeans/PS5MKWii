# Spike 2: direct Vulkan on PS5

Standalone console test on RADV-on-PS5: a triangle presented over VideoOut, then one aurora GX shader taken
WGSL -> SPIR-V -> pipeline. Also decides how Vulkan attaches to aurora (option A, a WebGPU-subset layer, or option B,
an aurora rewrite). See docs/ARCHITECTURE.md.
