# Spike 1b: Wii memory on the PS5's own route (PPSA98636)

Spike 1 (`spikes/mem`) showed on 16 Dec 2026 (firmware 13.60) that WiiCompiled's POSIX route cannot reserve its
4 GiB guest space: plain `mmap` gets ENOMEM, because anonymous mappings count against the app's small "flexible
memory" budget. This spike tries the route PS5NS2's emulator uses on the console:

1. reserve address space only: FreeBSD's `MAP_GUARD` and Sony's `sceKernelReserveVirtualRange`, at WiiCompiled's
   base `0x1000_0000_0000` (and two lower ones), alongside plain `mmap` for comparison;
2. take direct memory (`sceKernelAllocateDirectMemory`) for MEM1 (32 MiB) and MEM2 (256 MiB);
3. map each twice with `sceKernelMapDirectMemory`: a guest view at a fixed place inside the reservation and a host
   view anywhere, and check they show the same bytes;
4. make a guest page read-only, then 5. catch a write to it and resume, as WiiCompiled's fault handler does.

It also logs the memory budgets and the largest plain `mmap` the budget allows, to confirm Spike 1's cause.
Pass = lines 1 (one route at a base), 2, 3, 4 and 5 all pass. Results: the screen, and `/app0/spike-mem-ps5.txt`.
If it passes, the route becomes a PS5 branch in WiiCompiled's `guest_flat_memory.cpp`, as a patch.
