# Spike 1: Wii memory on PS5

Standalone console test. Reserve a fixed range (sceKernelReserveVirtualRange), map the same direct memory at two
addresses (guarded + unchecked views), and trigger and catch a protection fault. Pass = all three work and are
logged. Fallback if not: WiiCompiled checked Memory:: access path. See docs/ARCHITECTURE.md.
