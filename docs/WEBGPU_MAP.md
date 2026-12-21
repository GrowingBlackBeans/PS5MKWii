# Option A: aurora's WebGPU calls, mapped to Vulkan (15 Dec 2026)

Option A puts a small WebGPU-subset layer on Vulkan (RADV) under aurora, so aurora's own code stays unchanged. This
file says how big that layer is and what is hard about it. The call-by-call table is `ps5/webgpu/map.tsv`.

## How the list was made
The compiler did the counting, not a text search. `scripts/aurora_webgpu_calls.sh` compiles, unmodified, every
renderer source WiiCompiled builds into aurora. That is 77 files from aurora's own cmake lists (Wii build, GX on,
RmlUi off) plus Dear ImGui's WebGPU backend. They compile against Dawn's `webgpu_cpp.h` from aurora's Dawn commit.
That header is a thin inline wrapper over Dawn's C functions, so the C functions an object file leaves undefined are
exactly the calls its code makes. Code behind a switch that is off is not counted. For example, the GPU profiler's
timer queries exist only in Tracy builds, so they drop out.

The script then checks `build/webgpu/calls.tsv` against `ps5/webgpu/map.tsv`, and **fails if any call has no row**.
When the aurora pin moves, it shows at once what new WebGPU use the layer has to cover. CI runs it after the shader
chain.

## The numbers (aurora 4613fc6; unchanged at 759809b, 21 Dec)
- **103 distinct calls from 24 files.** 68 do real work; the other 35 are reference counting (`AddRef`/`Release`) and
  freeing returned arrays (`FreeMembers`).
- **71 map rows:** 53 small (one or two Vulkan calls), 16 medium (our own bookkeeping), 2 large (a subsystem).
- **By area (calls):** lifetime 36, recording 26, setup 11, resources 10, sync 8, pipelines 6, presentation 6.
- **Dawn-only extras:** one. `dawn::native::DawnInstanceDescriptor` carries Dawn toggles and the log callback. We
  take it and ignore the toggles. `wgpuDeviceTick` is Dawn's too; it does the same as `ProcessEvents`.
- **ImGui's debug overlay** adds three calls nothing else uses: `SetVertexBuffer`, `QueueWriteTexture`,
  `BufferDestroy`. If the overlay is left out of the PS5 build, they go.

## Most of it is one-to-one
Recording is the bulk of the calls, and it is almost word-for-word Vulkan: set pipeline, bind groups, viewport,
scissor, draw, dispatch, copies. Formats map straight across: RGBA8, BGRA8, R8, RG8, R32F, R16Sint, RGB10A2,
Depth32F, Depth24Plus, Stencil8 and BC1-7. ASTC and ETC2 appear only for PC texture packs, and AMD GPUs have neither.
We report them as missing and aurora already falls back.

## The parts that need real design
1. **Shader modules (L).** WGSL goes to SPIR-V through Tint on the console. Spike 2 part C runs exactly this path. We
   still need a disk cache keyed on the WGSL hash and a warm-up list.
2. **Render pipelines (L).** We translate WebGPU's blend (including dual-source), depth/stencil, cull and topology
   state. Then we choose dynamic rendering or cached render passes, and save a `VkPipelineCache` to disk. The 64-byte
   per-draw immediates become push constants (proved in Spike 2 part B).
3. **Three threads call the device.** Aurora asks Dawn for `ImplicitDeviceSynchronization`, because the game thread,
   the GX worker and the render worker all create objects and submit. Our layer needs the same: one device lock
   around anything that touches shared state, and per-thread command pools.
4. **Object lifetime.** Every object is reference counted. When the count reaches zero, the Vulkan object can only be
   destroyed after the GPU has finished every submit that used it. So each object remembers its last fence value,
   and `ProcessEvents` destroys what is due.
5. **The async model.** `MapAsync` (callback may fire on any thread), `OnSubmittedWorkDone`, `WaitAny` with
   timeouts, and `ProcessEvents` all map onto one Vulkan timeline semaphore that counts submits. This is how GX copies
   and the EFB come back to the game, so it is on the critical path for correctness.
6. **Bind groups per frame.** `CreateBindGroup` is called often. We allocate descriptor sets from per-frame pools that
   reset when the frame's fence passes, or use push descriptors if RADV on the PS5 has them.
7. **Implicit barriers.** WebGPU tracks image layouts and hazards for the caller; Vulkan doesn't. The layer records
   each texture's current layout and inserts barriers at pass begin, copies and compute dispatches.
8. **Presentation.** The surface is VK_KHR_display, as in Spike 2 part A. Aurora prefers Mailbox, then Immediate,
   then Fifo. We decide what the PS5's frame pacing wants once Spike 2's frame times are in.
9. **Clip space.** WebGPU's clip space points y up and Vulkan's points down. Flip with a negative viewport height,
   as Dawn's own Vulkan backend does.

## What this means for the plan
Option A looks like a contained job: about 70 entry points, most of them thin, around a core of fences, lifetime,
barriers and pipeline translation. Nothing found here argues for option B. The console numbers from Spike 2
(pipeline build and Tint compile times) are still what decides whether shader caching is enough.

## Not yet checked
- Whether RADV on the PS5 exposes dynamic rendering, push descriptors, timeline semaphores and debug utils. Spike 2
  can log these. Each one has a fallback in the table.
- What descriptor contents aurora passes (exact blend and depth combinations). That needs a capture from a running
  game, so it waits for the disc.
