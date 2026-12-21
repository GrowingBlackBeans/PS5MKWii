// Check of PS5MKWii's WebGPU layer (ps5/webgpu) on the build machine: Mesa's software Vulkan with Khronos's validation
// layer, synchronization validation on (scripts/webgpu_layer_check.sh). It drives the layer through Dawn's C++ API, as
// aurora does: aurora's startup sequence, then what the core promises. One line per check; exit 1 on any failure.
#include <webgpu/webgpu_cpp.h>
#include <dawn/native/DawnNative.h>

#include "ps5_webgpu.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <map>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
int g_failed = 0;
std::map<std::string, std::vector<std::byte>> g_cache; // the application's shader cache, as aurora keeps one on disk
std::atomic<int> g_errors{0};
std::atomic<int> g_lost_destroyed{0};

void check(bool ok, const char *what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++g_failed;
}

wgpu::Instance g_instance;

template <typename Future> bool wait(Future future, uint64_t ns = 5'000'000'000ull)
{
    return g_instance.WaitAny(future, ns) == wgpu::WaitStatus::Success;
}

std::vector<uint32_t> pattern(size_t words, uint32_t seed)
{
    std::vector<uint32_t> v(words);
    for (size_t i = 0; i < words; ++i)
        v[i] = seed * 2654435761u + static_cast<uint32_t>(i);
    return v;
}

// Copies `source` into a fresh MapRead buffer, waits, and returns its words.
std::vector<uint32_t> read_back(const wgpu::Device &device, const wgpu::Queue &queue, const wgpu::Buffer &source,
                                size_t bytes)
{
    wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst, .size = bytes};
    wgpu::Buffer readback = device.CreateBuffer(&d);
    wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
    encoder.CopyBufferToBuffer(source, 0, readback, 0, bytes);
    wgpu::CommandBuffer commands = encoder.Finish();
    queue.Submit(1, &commands);
    bool mapped = false;
    const auto future = readback.MapAsync(wgpu::MapMode::Read, 0, bytes, wgpu::CallbackMode::WaitAnyOnly,
                                          [&](wgpu::MapAsyncStatus status, wgpu::StringView) {
                                              mapped = status == wgpu::MapAsyncStatus::Success;
                                          });
    std::vector<uint32_t> out;
    if (wait(future) && mapped)
    {
        const auto *p = static_cast<const uint32_t *>(readback.GetConstMappedRange(0, bytes));
        if (p != nullptr)
            out.assign(p, p + bytes / 4);
        readback.Unmap();
    }
    return out;
}
// A texture region read back through CopyTextureToBuffer (rows of `bytes_per_row`, a multiple of 256). `rows` counts
// rows of blocks: the height for ordinary formats, a quarter of it for 4x4 block formats.
std::vector<uint8_t> read_texture(const wgpu::Device &device, const wgpu::Queue &queue, const wgpu::Texture &texture,
                                  uint32_t mip, uint32_t width, uint32_t height, uint32_t bytes_per_row, uint32_t rows = 0)
{
    if (rows == 0)
        rows = height;
    const size_t bytes = size_t{bytes_per_row} * rows;
    wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst, .size = bytes};
    wgpu::Buffer readback = device.CreateBuffer(&d);
    wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
    const wgpu::TexelCopyTextureInfo src{.texture = texture, .mipLevel = mip};
    const wgpu::TexelCopyBufferInfo dst{.layout = {.bytesPerRow = bytes_per_row, .rowsPerImage = rows}, .buffer = readback};
    const wgpu::Extent3D size{width, height, 1};
    encoder.CopyTextureToBuffer(&src, &dst, &size);
    wgpu::CommandBuffer commands = encoder.Finish();
    queue.Submit(1, &commands);
    bool mapped = false;
    const auto future = readback.MapAsync(wgpu::MapMode::Read, 0, bytes, wgpu::CallbackMode::WaitAnyOnly,
                                          [&](wgpu::MapAsyncStatus status, wgpu::StringView) {
                                              mapped = status == wgpu::MapAsyncStatus::Success;
                                          });
    std::vector<uint8_t> out;
    if (wait(future) && mapped)
    {
        const auto *p = static_cast<const uint8_t *>(readback.GetConstMappedRange(0, bytes));
        if (p != nullptr)
            out.assign(p, p + bytes);
        readback.Unmap();
    }
    return out;
}

std::vector<uint8_t> bytes_pattern(size_t n, uint32_t seed)
{
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<uint8_t>((i * 31 + seed * 7) & 0xFF);
    return v;
}
// A shader of the shapes aurora's use: immediates (push constants), uniform and storage buffers, a texture with a
// sampler, vertex and fragment entry points; and a compute entry point in its own module.
constexpr const char *kRenderWgsl = R"(
struct Immediate { colour: vec4f, index: u32 };
var<immediate> imm: Immediate;
struct Uniforms { scale: vec2f };
@group(0) @binding(0) var<uniform> uniforms: Uniforms;
@group(0) @binding(1) var<storage, read> positions: array<vec2f>;
@group(1) @binding(0) var tex: texture_2d<f32>;
@group(1) @binding(1) var samp: sampler;
struct VsOut { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> VsOut {
  let p = positions[i + imm.index] * uniforms.scale;
  return VsOut(vec4f(p, 0.0, 1.0), p * 0.5 + 0.5);
}
@fragment fn fs_main(v: VsOut) -> @location(0) vec4f {
  return textureSample(tex, samp, v.uv) * imm.colour;
}
)";
constexpr const char *kComputeWgsl = R"(
@group(0) @binding(0) var<storage, read_write> data: array<u32>;
@compute @workgroup_size(64) fn cs_main(@builtin(global_invocation_id) id: vec3u) {
  if (id.x < arrayLength(&data)) { data[id.x] = data[id.x] * 2u; }
}
)";

// Immediates and a dynamic-offset uniform in a compute shader: out[i] = u.base + imm + i.
constexpr const char *kComputeImmWgsl = R"(
var<immediate> imm: u32;
struct U { base: u32 };
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var<storage, read_write> out: array<u32>;
@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3u) {
  if (id.x < arrayLength(&out)) { out[id.x] = u.base + imm + id.x; }
}
)";
// ImGui's vertex layout (two Float32x2 and a Unorm8x4), and a dual-source blend output.
constexpr const char *kVertexInputWgsl = R"(
struct VsOut { @builtin(position) pos: vec4f, @location(0) colour: vec4f };
@vertex fn vs_main(@location(0) pos: vec2f, @location(1) uv: vec2f, @location(2) colour: vec4f) -> VsOut {
  return VsOut(vec4f(pos + uv * 0.0, 0.0, 1.0), colour);
}
@fragment fn fs_main(v: VsOut) -> @location(0) vec4f { return v.colour; }
)";
constexpr const char *kDualSourceWgsl = R"(
enable dual_source_blending;
struct FsOut { @location(0) @blend_src(0) colour: vec4f, @location(0) @blend_src(1) blend: vec4f };
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f { return vec4f(f32(i), 0.0, 0.0, 1.0); }
@fragment fn fs_main() -> FsOut { return FsOut(vec4f(1.0), vec4f(0.5)); }
)";

// A rectangle in clip space (x0, y0, x1, y1), wound counter-clockwise, in one colour at depth z: all from immediates.
constexpr const char *kQuadWgsl = R"(
struct Imm { colour: vec4f, rect: vec4f, z: f32 };
var<immediate> imm: Imm;
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
  let corners = array(vec2f(0, 0), vec2f(1, 0), vec2f(1, 1), vec2f(0, 0), vec2f(1, 1), vec2f(0, 1));
  return vec4f(mix(imm.rect.xy, imm.rect.zw, corners[i]), imm.z, 1.0);
}
@fragment fn fs_main() -> @location(0) vec4f { return imm.colour; }
)";
struct QuadImm
{
    float colour[4];
    float rect[4];
    float z;
    float pad[3];
};
// The whole target, textured: texel (0, 0) at the top left.
constexpr const char *kTexturedWgsl = R"(
@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;
struct VsOut { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> VsOut {
  let corners = array(vec2f(0, 0), vec2f(1, 0), vec2f(1, 1), vec2f(0, 0), vec2f(1, 1), vec2f(0, 1));
  let c = corners[i];
  return VsOut(vec4f(c * 2.0 - 1.0, 0.0, 1.0), vec2f(c.x, 1.0 - c.y));
}
@fragment fn fs_main(v: VsOut) -> @location(0) vec4f { return textureSample(tex, samp, v.uv); }
)";

wgpu::ShaderModule wgsl_module(const wgpu::Device &device, const std::string &code)
{
    wgpu::ShaderSourceWGSL source;
    source.code = code.c_str();
    wgpu::ShaderModuleDescriptor d{.nextInChain = &source};
    return device.CreateShaderModule(&d);
}
} // namespace

int main()
{
    // ---- aurora's startup ----
    const std::array features{wgpu::InstanceFeatureName::TimedWaitAny};
    wgpu::InstanceDescriptor id{.requiredFeatureCount = features.size(), .requiredFeatures = features.data()};
    g_instance = wgpu::CreateInstance(&id);
    check(static_cast<bool>(g_instance), "instance created");
    if (!g_instance)
        return 1;

    wgpu::Adapter adapter;
    const wgpu::RequestAdapterOptions options{.featureLevel = wgpu::FeatureLevel::Compatibility,
                                              .powerPreference = wgpu::PowerPreference::HighPerformance,
                                              .backendType = wgpu::BackendType::Vulkan};
    const auto af = g_instance.RequestAdapter(&options, wgpu::CallbackMode::WaitAnyOnly,
                                              [&](wgpu::RequestAdapterStatus status, wgpu::Adapter a, wgpu::StringView) {
                                                  if (status == wgpu::RequestAdapterStatus::Success)
                                                      adapter = std::move(a);
                                              });
    check(wait(af) && adapter, "adapter requested and delivered through WaitAny");
    if (!adapter)
        return 1;
    wgpu::AdapterInfo info;
    adapter.GetInfo(&info);
    check(info.backendType == wgpu::BackendType::Vulkan, "adapter info: Vulkan backend");
    std::printf("     device: %.*s\n", static_cast<int>(info.device.length), info.device.data);
    wgpu::Limits supported;
    check(adapter.GetLimits(&supported) == wgpu::Status::Success && supported.maxImmediateSize >= 64,
          "adapter limits: at least 64 bytes of immediates (aurora's per-draw block)");
    wgpu::SupportedFeatures have;
    adapter.GetFeatures(&have);
    std::vector<wgpu::FeatureName> wanted;
    for (size_t i = 0; i < have.featureCount; ++i)
        wanted.push_back(have.features[i]);
    check(adapter.HasFeature(wgpu::FeatureName::ImplicitDeviceSynchronization),
          "adapter offers ImplicitDeviceSynchronization (aurora's three threads)");

    const wgpu::Limits required{.maxStorageBuffersPerShaderStage = 2,
                                .minUniformBufferOffsetAlignment = std::max<uint32_t>(supported.minUniformBufferOffsetAlignment, 64),
                                .minStorageBufferOffsetAlignment = std::max<uint32_t>(supported.minStorageBufferOffsetAlignment, 16),
                                .maxImmediateSize = 64};
    wgpu::DeviceDescriptor dd{{.requiredFeatureCount = wanted.size(), .requiredFeatures = wanted.data(), .requiredLimits = &required}};
    wgpu::DawnCacheDeviceDescriptor cache;
    cache.SetDawnLoadCacheDataCallback([](std::span<const std::byte> key, std::span<std::byte> value) noexcept -> size_t {
        const auto it = g_cache.find({reinterpret_cast<const char *>(key.data()), key.size()});
        if (it == g_cache.end())
            return 0;
        if (value.size() == it->second.size())
            std::memcpy(value.data(), it->second.data(), value.size());
        return it->second.size();
    });
    cache.SetDawnStoreCacheDataCallback([](std::span<const std::byte> key, std::span<const std::byte> value) noexcept {
        g_cache[{reinterpret_cast<const char *>(key.data()), key.size()}] = {value.begin(), value.end()};
    });
    dd.nextInChain = &cache;
    dd.SetUncapturedErrorCallback([](const wgpu::Device &, wgpu::ErrorType, wgpu::StringView message) {
        std::printf("     (error reported: %.*s)\n", static_cast<int>(message.length), message.data);
        ++g_errors;
    });
    dd.SetDeviceLostCallback(wgpu::CallbackMode::AllowSpontaneous,
                             [](const wgpu::Device &, wgpu::DeviceLostReason reason, wgpu::StringView) {
                                 if (reason == wgpu::DeviceLostReason::Destroyed)
                                     ++g_lost_destroyed;
                             });
    wgpu::Device device;
    const auto df = adapter.RequestDevice(&dd, wgpu::CallbackMode::WaitAnyOnly,
                                          [&](wgpu::RequestDeviceStatus status, wgpu::Device d, wgpu::StringView message) {
                                              if (status == wgpu::RequestDeviceStatus::Success)
                                                  device = std::move(d);
                                              else
                                                  std::printf("     %.*s\n", static_cast<int>(message.length), message.data);
                                          });
    check(wait(df) && device, "device requested with aurora's limits and every offered feature");
    if (!device)
        return 1;
    device.SetLoggingCallback([](wgpu::LoggingType, wgpu::StringView) {}); // repeatable: no capturing lambda, as in aurora
    wgpu::Queue queue = device.GetQueue();
    check(queue && device.GetQueue().Get() == queue.Get(), "one queue, the same each time");
    wgpu::Limits device_limits;
    device.GetLimits(&device_limits);
    check(device_limits.minUniformBufferOffsetAlignment == required.minUniformBufferOffsetAlignment,
          "device limits keep the alignment asked for");

    // ---- saved shaders: a module made before comes from the application's cache, and a damaged entry never does ----
    {
        const auto stats = [] {
            PS5WGPUCompileStats s{};
            ps5wgpu_compile_stats(&s);
            return s;
        };
        // Runs a compute shader with a freshly made module: the value it writes proves the SPIR-V is whole.
        const auto runs = [&](const char *code, uint32_t expected) {
            wgpu::ShaderModule module = wgsl_module(device, code);
            const wgpu::BindGroupLayoutEntry le{.binding = 0, .visibility = wgpu::ShaderStage::Compute,
                                                .buffer = {.type = wgpu::BufferBindingType::Storage}};
            const wgpu::BindGroupLayoutDescriptor ld{.entryCount = 1, .entries = &le};
            wgpu::BindGroupLayout layout = device.CreateBindGroupLayout(&ld);
            const wgpu::PipelineLayoutDescriptor pd{.bindGroupLayoutCount = 1, .bindGroupLayouts = &layout};
            const wgpu::ComputePipelineDescriptor cd{.layout = device.CreatePipelineLayout(&pd),
                                                     .compute = {.module = module, .entryPoint = "main"}};
            wgpu::ComputePipeline pipeline = device.CreateComputePipeline(&cd);
            const wgpu::BufferDescriptor bd{.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopySrc, .size = 16};
            wgpu::Buffer out = device.CreateBuffer(&bd);
            const wgpu::BindGroupEntry be{.binding = 0, .buffer = out, .size = 16};
            const wgpu::BindGroupDescriptor gd{.layout = layout, .entryCount = 1, .entries = &be};
            wgpu::BindGroup group = device.CreateBindGroup(&gd);
            if (!pipeline || !group)
                return false;
            wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
            wgpu::ComputePassEncoder pass = encoder.BeginComputePass();
            pass.SetPipeline(pipeline);
            pass.SetBindGroup(0, group);
            pass.DispatchWorkgroups(1);
            pass.End();
            wgpu::CommandBuffer commands = encoder.Finish();
            queue.Submit(1, &commands);
            return read_back(device, queue, out, 16) == std::vector<uint32_t>(4, expected);
        };
        constexpr const char *a = "@group(0) @binding(0) var<storage, read_write> o: array<u32, 4>;\n"
                                  "@compute @workgroup_size(4) fn main(@builtin(local_invocation_index) i: u32) { o[i] = 41u; }";
        constexpr const char *b = "@group(0) @binding(0) var<storage, read_write> o: array<u32, 4>;\n"
                                  "@compute @workgroup_size(4) fn main(@builtin(local_invocation_index) i: u32) { o[i] = 43u; }";
        const auto s0 = stats();
        check(runs(a, 41) && stats().shaders_translated == s0.shaders_translated + 1 && g_cache.size() == 1,
              "a new shader is translated, runs, and is saved in the application's cache");
        check(runs(a, 41) && stats().shaders_loaded == s0.shaders_loaded + 1 &&
                  stats().shaders_translated == s0.shaders_translated + 1,
              "the same shader again: loaded from the cache, not translated, and runs the same");
        check(runs(b, 43) && g_cache.size() == 2, "a shader that differs by one digit gets its own entry");

        // Damaged bytes all over the entry, and shorter lengths: refused, translated again, the entry repaired.
        const auto whole = *g_cache.begin();
        size_t refused = 0, tried = 0;
        const auto try_damaged = [&](std::vector<std::byte> bytes) {
            g_cache[whole.first] = std::move(bytes);
            const uint32_t before = stats().shaders_translated;
            wgsl_module(device, whole.first.substr(whole.first.find('\n') + 1));
            refused += stats().shaders_translated == before + 1 && g_cache[whole.first] == whole.second;
            ++tried;
        };
        const size_t step = std::max<size_t>(1, whole.second.size() / 97); // about 100 places, spread over the entry
        for (size_t i = 0; i < whole.second.size(); i = i < 32 ? i + 1 : i + step)
        {
            auto damaged = whole.second;
            damaged[i] ^= std::byte{0x10};
            try_damaged(damaged);
        }
        for (size_t n = 1; n < whole.second.size(); n = n < 32 ? n + 1 : n + step)
            try_damaged({whole.second.begin(), whole.second.begin() + static_cast<ptrdiff_t>(n)});
        std::printf("     %zu damaged entries tried\n", tried);
        check(tried > 100 && refused == tried, "a damaged or cut-off entry is refused, translated again and repaired");
        g_cache.clear();
    }

    // ---- an empty submit and the work-done future, as aurora idles the queue ----
    {
        wgpu::CommandBuffer empty = device.CreateCommandEncoder().Finish();
        queue.Submit(1, &empty);
        bool done = false;
        const auto f = queue.OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
                                                 [&](wgpu::QueueWorkDoneStatus s, wgpu::StringView) {
                                                     done = s == wgpu::QueueWorkDoneStatus::Success;
                                                 });
        check(wait(f, 1'000'000'000ull) && done, "empty submit, then OnSubmittedWorkDone through WaitAny");
    }
    {
        const wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::CopySrc, .size = 64u << 20};
        wgpu::Buffer from = device.CreateBuffer(&d), to = device.CreateBuffer(&d);
        wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
        for (int i = 0; i < 4; ++i)
            encoder.CopyBufferToBuffer(from, 0, to, 0, d.size);
        wgpu::CommandBuffer copies = encoder.Finish();
        queue.Submit(1, &copies);
        bool done = false;
        const auto f = queue.OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
                                                 [&](wgpu::QueueWorkDoneStatus s, wgpu::StringView) {
                                                     done = s == wgpu::QueueWorkDoneStatus::Success;
                                                 });
        check(wait(f, UINT64_MAX) && done, "WaitAny without a time limit waits until the work is done");
    }

    // ---- data through the GPU ----
    constexpr size_t bytes = 4096;
    {
        wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::CopySrc,
                                 .size = bytes};
        wgpu::Buffer gpu = device.CreateBuffer(&d);
        check(read_back(device, queue, gpu, bytes) == std::vector<uint32_t>(bytes / 4, 0u),
              "a new GPU buffer reads as zero");
        const auto words = pattern(bytes / 4, 1);
        queue.WriteBuffer(gpu, 0, words.data(), bytes);
        check(read_back(device, queue, gpu, bytes) == words, "WriteBuffer, GPU copy, map for reading: the same bytes back");
        const auto part = pattern(16, 2);
        queue.WriteBuffer(gpu, 256, part.data(), part.size() * 4);
        auto expect = words;
        std::copy(part.begin(), part.end(), expect.begin() + 64);
        check(read_back(device, queue, gpu, bytes) == expect, "a later WriteBuffer lands in queue order, at its offset");
    }
    {
        wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::CopySrc, .size = bytes, .mappedAtCreation = true};
        wgpu::Buffer gpu = device.CreateBuffer(&d);
        const auto words = pattern(bytes / 4, 3);
        auto *p = static_cast<uint32_t *>(gpu.GetMappedRange(0, bytes));
        check(p != nullptr, "mappedAtCreation of GPU memory gives a writable range");
        if (p != nullptr)
            std::memcpy(p, words.data(), bytes);
        gpu.Unmap();
        check(read_back(device, queue, gpu, bytes) == words, "mappedAtCreation contents reach the GPU on Unmap");
    }
    {
        wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::MapWrite | wgpu::BufferUsage::CopySrc, .size = bytes};
        wgpu::Buffer upload = device.CreateBuffer(&d);
        bool mapped = false;
        const auto f = upload.MapAsync(wgpu::MapMode::Write, 0, bytes, wgpu::CallbackMode::WaitAnyOnly,
                                       [&](wgpu::MapAsyncStatus s, wgpu::StringView) { mapped = s == wgpu::MapAsyncStatus::Success; });
        check(wait(f) && mapped, "MapAsync for writing");
        const auto words = pattern(bytes / 4, 4);
        if (auto *p = static_cast<uint32_t *>(upload.GetMappedRange(0, bytes)))
            std::memcpy(p, words.data(), bytes);
        upload.Unmap();
        check(read_back(device, queue, upload, bytes) == words, "a write-mapped buffer's bytes reach the GPU");
    }

    // ---- callback modes ----
    {
        wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst, .size = 256};
        wgpu::Buffer b = device.CreateBuffer(&d);
        const auto words = pattern(64, 5);
        queue.WriteBuffer(b, 0, words.data(), 256);
        std::atomic<bool> fired{false};
        b.MapAsync(wgpu::MapMode::Read, 0, 256, wgpu::CallbackMode::AllowSpontaneous,
                   [&](wgpu::MapAsyncStatus s, wgpu::StringView) { fired = s == wgpu::MapAsyncStatus::Success; });
        const auto start = std::chrono::steady_clock::now();
        while (!fired && std::chrono::steady_clock::now() - start < std::chrono::seconds(5))
            device.Tick(); // aurora's readbacks use AllowSpontaneous and are completed by Tick and ProcessEvents
        const auto *p = static_cast<const uint32_t *>(b.GetConstMappedRange(0, 256));
        check(fired && p != nullptr && std::equal(words.begin(), words.end(), p),
              "AllowSpontaneous MapAsync completes through Tick, with the written bytes");
        b.Unmap();

        bool done = false;
        queue.OnSubmittedWorkDone(wgpu::CallbackMode::AllowProcessEvents,
                                  [&](wgpu::QueueWorkDoneStatus, wgpu::StringView) { done = true; });
        const auto start2 = std::chrono::steady_clock::now();
        while (!done && std::chrono::steady_clock::now() - start2 < std::chrono::seconds(5))
            g_instance.ProcessEvents();
        check(done, "AllowProcessEvents callback fires in ProcessEvents");

        int waitonly_fired = 0;
        const auto f = queue.OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
                                                 [&](wgpu::QueueWorkDoneStatus, wgpu::StringView) { ++waitonly_fired; });
        for (int i = 0; i < 20; ++i)
        {
            g_instance.ProcessEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const bool silent = waitonly_fired == 0;
        check(silent && wait(f) && waitonly_fired == 1, "WaitAnyOnly callback waits for WaitAny, then fires once");
    }
    {
        wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst, .size = 256};
        wgpu::Buffer b = device.CreateBuffer(&d);
        wgpu::MapAsyncStatus status = wgpu::MapAsyncStatus::Success;
        const auto f = b.MapAsync(wgpu::MapMode::Read, 0, 256, wgpu::CallbackMode::WaitAnyOnly,
                                  [&](wgpu::MapAsyncStatus s, wgpu::StringView) { status = s; });
        b.Unmap();
        check(wait(f) && status == wgpu::MapAsyncStatus::Aborted, "Unmap during a pending map reports Aborted");
    }

    // ---- errors ----
    {
        const int before = g_errors.load();
        wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::CopySrc, .size = 256};
        wgpu::Buffer no_dst = device.CreateBuffer(&d);
        const uint32_t word = 1;
        queue.WriteBuffer(no_dst, 0, &word, 4);
        check(g_errors.load() == before + 1, "WriteBuffer to a buffer without CopyDst reports one validation error");
    }

    // ---- a buffer released while the GPU still uses it ----
    {
        wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::CopySrc | wgpu::BufferUsage::CopyDst, .size = 1 << 20};
        wgpu::Buffer big = device.CreateBuffer(&d);
        wgpu::Buffer other = device.CreateBuffer(&d);
        wgpu::CommandEncoder e = device.CreateCommandEncoder();
        e.CopyBufferToBuffer(big, 0, other, 0, 1 << 20);
        wgpu::CommandBuffer c = e.Finish();
        queue.Submit(1, &c);
        big.Destroy();
        big = nullptr;
        other = nullptr;
        bool done = false;
        const auto f = queue.OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
                                                 [&](wgpu::QueueWorkDoneStatus, wgpu::StringView) { done = true; });
        check(wait(f) && done, "buffers destroyed while in use go once the GPU is done (validation stays quiet)");
    }

    // ---- three threads at once, as aurora's game, GX and render threads ----
    {
        std::atomic<int> bad{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 3; ++t)
            threads.emplace_back([&, t] {
                wgpu::BufferDescriptor d{.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::CopySrc, .size = 1024};
                wgpu::Buffer mine = device.CreateBuffer(&d);
                for (int i = 0; i < 40; ++i)
                {
                    const auto words = pattern(256, static_cast<uint32_t>(t * 1000 + i));
                    queue.WriteBuffer(mine, 0, words.data(), 1024);
                    if (read_back(device, queue, mine, 1024) != words)
                        ++bad;
                }
            });
        for (auto &th : threads)
            th.join();
        check(bad.load() == 0, "three threads writing, copying and mapping at once: every read-back right");
    }

    // ---- textures ----
    {
        constexpr uint32_t W = 64, row = W * 4; // RGBA8: 256 bytes a row
        wgpu::TextureDescriptor td{.usage = wgpu::TextureUsage::CopySrc | wgpu::TextureUsage::CopyDst |
                                            wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::RenderAttachment,
                                   .size = {W, W, 1}, .format = wgpu::TextureFormat::RGBA8Unorm, .mipLevelCount = 2};
        wgpu::Texture tex = device.CreateTexture(&td);
        check(tex && tex.GetWidth() == W && tex.GetHeight() == W && tex.GetFormat() == wgpu::TextureFormat::RGBA8Unorm,
              "texture created; width, height and format read back");
        check(read_texture(device, queue, tex, 0, W, W, row) == std::vector<uint8_t>(row * W, 0),
              "a new texture reads as zero");
        auto image = bytes_pattern(row * W, 1);
        const wgpu::TexelCopyTextureInfo at{.texture = tex};
        const wgpu::TexelCopyBufferLayout layout{.bytesPerRow = row, .rowsPerImage = W};
        const wgpu::Extent3D whole{W, W, 1};
        queue.WriteTexture(&at, image.data(), image.size(), &layout, &whole);
        check(read_texture(device, queue, tex, 0, W, W, row) == image, "WriteTexture, then CopyTextureToBuffer: the same texels");

        // A 16x16 patch at (8, 8), its rows 76 bytes apart: WriteTexture allows any stride, Vulkan copies do not.
        constexpr uint32_t P = 16, stride = P * 4 + 12;
        const auto patch = bytes_pattern(stride * P, 2);
        const wgpu::TexelCopyTextureInfo at8{.texture = tex, .origin = {8, 8, 0}};
        const wgpu::TexelCopyBufferLayout odd{.bytesPerRow = stride, .rowsPerImage = P};
        const wgpu::Extent3D patch_size{P, P, 1};
        queue.WriteTexture(&at8, patch.data(), patch.size(), &odd, &patch_size);
        for (uint32_t y = 0; y < P; ++y)
            std::memcpy(&image[(8 + y) * row + 8 * 4], &patch[y * stride], P * 4);
        check(read_texture(device, queue, tex, 0, W, W, row) == image,
              "WriteTexture of a patch with an unaligned row stride lands exactly, the rest untouched");

        // Mip 1 (32x32) from a buffer, rows 256 bytes apart.
        const auto mip1 = bytes_pattern(256 * 32, 3);
        wgpu::BufferDescriptor bd{.usage = wgpu::BufferUsage::CopySrc | wgpu::BufferUsage::CopyDst, .size = mip1.size()};
        wgpu::Buffer src = device.CreateBuffer(&bd);
        queue.WriteBuffer(src, 0, mip1.data(), mip1.size());
        {
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            const wgpu::TexelCopyBufferInfo from{.layout = {.bytesPerRow = 256, .rowsPerImage = 32}, .buffer = src};
            const wgpu::TexelCopyTextureInfo to{.texture = tex, .mipLevel = 1};
            const wgpu::Extent3D size{32, 32, 1};
            e.CopyBufferToTexture(&from, &to, &size);
            wgpu::CommandBuffer c = e.Finish();
            queue.Submit(1, &c);
        }
        auto expect_mip1 = std::vector<uint8_t>(256 * 32, 0);
        for (uint32_t y = 0; y < 32; ++y)
            std::memcpy(&expect_mip1[y * 256], &mip1[y * 256], 32 * 4);
        check(read_texture(device, queue, tex, 1, 32, 32, 256) == expect_mip1, "CopyBufferToTexture into mip 1");

        wgpu::Texture copy = device.CreateTexture(&td);
        {
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            const wgpu::TexelCopyTextureInfo from{.texture = tex}, to{.texture = copy};
            e.CopyTextureToTexture(&from, &to, &whole);
            wgpu::CommandBuffer c = e.Finish();
            queue.Submit(1, &c);
        }
        check(read_texture(device, queue, copy, 0, W, W, row) == image, "CopyTextureToTexture: an exact copy");

        wgpu::TextureView plain = tex.CreateView();
        wgpu::TextureComponentSwizzleDescriptor swizzle;
        swizzle.swizzle = {.r = wgpu::ComponentSwizzle::B, .g = wgpu::ComponentSwizzle::G, .b = wgpu::ComponentSwizzle::R,
                           .a = wgpu::ComponentSwizzle::One};
        wgpu::TextureViewDescriptor vd{.nextInChain = &swizzle, .baseMipLevel = 1, .mipLevelCount = 1};
        wgpu::TextureView swizzled = tex.CreateView(&vd);
        check(plain && swizzled, "views: the whole texture, and mip 1 with a component swizzle");
    }
    {
        // Every format aurora uses (block formats when the device has them).
        const bool bc = device.HasFeature(wgpu::FeatureName::TextureCompressionBC);
        struct F
        {
            wgpu::TextureFormat format;
            bool depth_stencil, block;
        };
        const F formats[] = {{wgpu::TextureFormat::R8Unorm, false, false},
                             {wgpu::TextureFormat::RG8Unorm, false, false},
                             {wgpu::TextureFormat::R16Sint, false, false},
                             {wgpu::TextureFormat::R32Float, false, false},
                             {wgpu::TextureFormat::RGBA8Unorm, false, false},
                             {wgpu::TextureFormat::RGBA8UnormSrgb, false, false},
                             {wgpu::TextureFormat::BGRA8Unorm, false, false},
                             {wgpu::TextureFormat::BGRA8UnormSrgb, false, false},
                             {wgpu::TextureFormat::RGB10A2Unorm, false, false},
                             {wgpu::TextureFormat::Depth32Float, true, false},
                             {wgpu::TextureFormat::Depth24Plus, true, false},
                             {wgpu::TextureFormat::Stencil8, true, false},
                             {wgpu::TextureFormat::BC1RGBAUnorm, false, true},
                             {wgpu::TextureFormat::BC1RGBAUnormSrgb, false, true},
                             {wgpu::TextureFormat::BC2RGBAUnorm, false, true},
                             {wgpu::TextureFormat::BC3RGBAUnorm, false, true},
                             {wgpu::TextureFormat::BC4RUnorm, false, true},
                             {wgpu::TextureFormat::BC5RGUnorm, false, true},
                             {wgpu::TextureFormat::BC6HRGBUfloat, false, true},
                             {wgpu::TextureFormat::BC7RGBAUnorm, false, true}};
        int made = 0, expected = 0;
        for (const F &f : formats)
        {
            if (f.block && !bc)
                continue;
            ++expected;
            wgpu::TextureDescriptor td{.usage = (f.depth_stencil ? wgpu::TextureUsage::RenderAttachment
                                                                 : wgpu::TextureUsage::CopySrc | wgpu::TextureUsage::CopyDst) |
                                                wgpu::TextureUsage::TextureBinding,
                                       .size = {16, 16, 1}, .format = f.format, .mipLevelCount = f.depth_stencil ? 1u : 3u};
            wgpu::Texture t = device.CreateTexture(&td);
            wgpu::TextureView v = t ? t.CreateView() : nullptr;
            if (t && v)
                ++made;
            else
                std::printf("     format %u not made\n", static_cast<unsigned>(f.format));
        }
        std::printf("     %d formats (block formats %s)\n", expected, bc ? "included" : "not on this device");
        check(made == expected, "every format aurora uses: texture and view made (three mips for colour formats)");
        if (bc)
        {
            wgpu::TextureDescriptor td{.usage = wgpu::TextureUsage::CopySrc | wgpu::TextureUsage::CopyDst,
                                       .size = {8, 8, 1}, .format = wgpu::TextureFormat::BC1RGBAUnorm};
            wgpu::Texture t = device.CreateTexture(&td);
            check(read_texture(device, queue, t, 0, 8, 8, 256, 2) == std::vector<uint8_t>(256 * 2, 0),
                  "a new block-compressed texture reads as zero (zeros copied in)");
            const auto blocks = bytes_pattern(16 * 2, 4); // 2x2 blocks of 8 bytes
            const wgpu::TexelCopyTextureInfo at{.texture = t};
            const wgpu::TexelCopyBufferLayout l{.bytesPerRow = 16, .rowsPerImage = 2};
            const wgpu::Extent3D sz{8, 8, 1};
            queue.WriteTexture(&at, blocks.data(), blocks.size(), &l, &sz);
            auto expect = std::vector<uint8_t>(256 * 2, 0);
            std::memcpy(&expect[0], &blocks[0], 16);
            std::memcpy(&expect[256], &blocks[16], 16);
            check(read_texture(device, queue, t, 0, 8, 8, 256, 2) == expect, "BC1 blocks written and read back unchanged");
        }
        wgpu::TextureDescriptor dd{.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding,
                                   .size = {32, 32, 1}, .format = wgpu::TextureFormat::Depth32Float};
        wgpu::Texture depth = device.CreateTexture(&dd);
        wgpu::TextureViewDescriptor depth_only{.aspect = wgpu::TextureAspect::DepthOnly};
        check(depth && depth.CreateView(&depth_only), "depth texture with a depth-only view");
    }
    {
        // Identical samplers share one Vulkan sampler: more than Vulkan's usual 4000-sampler limit, all made.
        wgpu::SamplerDescriptor sd{.addressModeU = wgpu::AddressMode::Repeat, .addressModeV = wgpu::AddressMode::Repeat,
                                   .magFilter = wgpu::FilterMode::Linear, .minFilter = wgpu::FilterMode::Linear,
                                   .mipmapFilter = wgpu::MipmapFilterMode::Linear, .lodMaxClamp = 1000.f, .maxAnisotropy = 8};
        std::vector<wgpu::Sampler> many;
        for (int i = 0; i < 5000; ++i)
            many.push_back(device.CreateSampler(&sd));
        bool all = true;
        for (auto &s : many)
            all = all && static_cast<bool>(s);
        check(all, "5000 identical anisotropic samplers, all made (one Vulkan sampler behind them)");
        wgpu::SamplerDescriptor cmp{.compare = wgpu::CompareFunction::LessEqual};
        check(static_cast<bool>(device.CreateSampler(&cmp)) && static_cast<bool>(device.CreateSampler()),
              "a comparison sampler, and the default sampler");
    }
    {
        const int before = g_errors.load();
        wgpu::TextureDescriptor td{.usage = wgpu::TextureUsage::CopyDst, .size = {16, 16, 1},
                                   .format = wgpu::TextureFormat::RGBA8Unorm};
        wgpu::Texture t = device.CreateTexture(&td);
        wgpu::BufferDescriptor bd{.usage = wgpu::BufferUsage::CopySrc, .size = 4096};
        wgpu::Buffer b = device.CreateBuffer(&bd);
        wgpu::CommandEncoder e = device.CreateCommandEncoder();
        const wgpu::TexelCopyBufferInfo from{.layout = {.bytesPerRow = 100, .rowsPerImage = 16}, .buffer = b};
        const wgpu::TexelCopyTextureInfo to{.texture = t};
        const wgpu::Extent3D size{16, 16, 1};
        e.CopyBufferToTexture(&from, &to, &size); // rows must be 256 bytes apart in an encoder copy
        check(g_errors.load() == before + 1, "an encoder copy with rows not 256 bytes apart reports one validation error");
    }

    // ---- shader modules ----
    {
        int before = g_errors.load();
        wgpu::ShaderModule render = wgsl_module(device, kRenderWgsl);
        wgpu::ShaderModule compute = wgsl_module(device, kComputeWgsl);
        check(render && compute && g_errors.load() == before,
              "WGSL with immediates, buffers, a texture and sampler, and a compute shader: compiled, no error");

        // aurora's own GX shaders, as its shader generator writes them.
        int files = 0, quiet = 0;
        const char *dir = std::getenv("PS5WGPU_WGSL_DIR");
        if (DIR *d = dir != nullptr ? opendir(dir) : nullptr)
        {
            while (const dirent *e = readdir(d))
            {
                const std::string name = e->d_name;
                if (name.size() < 5 || name.substr(name.size() - 5) != ".wgsl")
                    continue;
                std::ifstream in(std::string(dir) + "/" + name);
                std::stringstream text;
                text << in.rdbuf();
                ++files;
                before = g_errors.load();
                wgpu::ShaderModule m = wgsl_module(device, text.str());
                if (m && g_errors.load() == before)
                    ++quiet;
                else
                    std::printf("     %s did not compile\n", name.c_str());
            }
            closedir(d);
        }
        std::printf("     %d of aurora's GX shaders\n", files);
        check(files > 0 && quiet == files, "every aurora GX shader compiles through Tint into Vulkan shader modules");

        before = g_errors.load();
        wgpu::ShaderModule broken = wgsl_module(device, "@fragment fn fs_main() -> @location(0) vec4f { return nope; }");
        check(broken && g_errors.load() == before + 1,
              "WGSL that does not compile: one validation error, and still a module object (as in Dawn)");
    }

    // ---- bind groups, pipelines, compute passes ----
    {
        constexpr uint32_t N = 256;
        std::vector<uint32_t> values(N);
        for (uint32_t i = 0; i < N; ++i)
            values[i] = i * 3 + 1;
        wgpu::BufferDescriptor sd{.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::CopySrc,
                                  .size = N * 4};
        wgpu::Buffer data = device.CreateBuffer(&sd);
        queue.WriteBuffer(data, 0, values.data(), N * 4);

        wgpu::BindGroupLayoutEntry entry{.binding = 0, .visibility = wgpu::ShaderStage::Compute,
                                         .buffer = {.type = wgpu::BufferBindingType::Storage}};
        wgpu::BindGroupLayoutDescriptor bgld{.entryCount = 1, .entries = &entry};
        wgpu::BindGroupLayout bgl = device.CreateBindGroupLayout(&bgld);
        wgpu::PipelineLayoutDescriptor pld{.bindGroupLayoutCount = 1, .bindGroupLayouts = &bgl};
        wgpu::PipelineLayout pl = device.CreatePipelineLayout(&pld);
        wgpu::ComputePipelineDescriptor cpd{.layout = pl, .compute = {.module = wgsl_module(device, kComputeWgsl),
                                                                       .entryPoint = "cs_main"}};
        wgpu::ComputePipeline pipeline = device.CreateComputePipeline(&cpd);
        wgpu::BindGroupEntry be{.binding = 0, .buffer = data};
        wgpu::BindGroupDescriptor bgd{.layout = bgl, .entryCount = 1, .entries = &be};
        wgpu::BindGroup group = device.CreateBindGroup(&bgd);
        check(bgl && pl && pipeline && group, "bind group layout, pipeline layout, compute pipeline and bind group made");

        wgpu::CommandEncoder e = device.CreateCommandEncoder();
        wgpu::ComputePassEncoder pass = e.BeginComputePass();
        pass.SetBindGroup(0, group); // before the pipeline: WebGPU allows either order
        pass.SetPipeline(pipeline);
        pass.DispatchWorkgroups(N / 64);
        pass.DispatchWorkgroups(N / 64); // twice: the second must see the first's writes
        pass.End();
        wgpu::CommandBuffer c = e.Finish();
        queue.Submit(1, &c);
        // Dropped while the GPU may still run them: freed only once it is done (validation would see a use after free).
        pipeline = nullptr;
        group = nullptr;
        pl = nullptr;
        bgl = nullptr;
        const std::vector<uint32_t> got = read_back(device, queue, data, N * 4);
        bool right = got.size() == N;
        for (uint32_t i = 0; right && i < N; ++i)
            right = got[i] == values[i] * 4;
        check(right, "a compute pass ran twice through a bind group: every value doubled twice, in order");
    }
    {
        // Immediates and a uniform buffer with a dynamic offset.
        constexpr uint32_t N = 128;
        const uint32_t align = 256;
        std::vector<uint32_t> uniforms(align / 4 * 2, 0);
        uniforms[0] = 1000;
        uniforms[align / 4] = 5000; // the block a dynamic offset of 256 picks
        wgpu::BufferDescriptor ud{.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst, .size = align * 2};
        wgpu::Buffer ubuf = device.CreateBuffer(&ud);
        queue.WriteBuffer(ubuf, 0, uniforms.data(), align * 2);
        wgpu::BufferDescriptor od{.usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopySrc, .size = N * 4};
        wgpu::Buffer out = device.CreateBuffer(&od);
        const wgpu::BindGroupLayoutEntry entries[] = {
            {.binding = 0, .visibility = wgpu::ShaderStage::Compute,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .hasDynamicOffset = true, .minBindingSize = 4}},
            {.binding = 1, .visibility = wgpu::ShaderStage::Compute, .buffer = {.type = wgpu::BufferBindingType::Storage}}};
        wgpu::BindGroupLayoutDescriptor bgld{.entryCount = 2, .entries = entries};
        wgpu::BindGroupLayout bgl = device.CreateBindGroupLayout(&bgld);
        wgpu::PipelineLayoutDescriptor pld{.bindGroupLayoutCount = 1, .bindGroupLayouts = &bgl, .immediateSize = 4};
        wgpu::PipelineLayout pl = device.CreatePipelineLayout(&pld);
        wgpu::ComputePipelineDescriptor cpd{.layout = pl, .compute = {.module = wgsl_module(device, kComputeImmWgsl)}};
        wgpu::ComputePipeline pipeline = device.CreateComputePipeline(&cpd); // no entry name: the module's only one
        const wgpu::BindGroupEntry be[] = {{.binding = 0, .buffer = ubuf, .size = 16}, {.binding = 1, .buffer = out}};
        wgpu::BindGroupDescriptor bgd{.layout = bgl, .entryCount = 2, .entries = be};
        wgpu::BindGroup group = device.CreateBindGroup(&bgd);
        wgpu::CommandEncoder e = device.CreateCommandEncoder();
        wgpu::ComputePassEncoder pass = e.BeginComputePass();
        pass.SetPipeline(pipeline);
        const uint32_t offset = align, imm = 7;
        pass.SetBindGroup(0, group, 1, &offset);
        pass.SetImmediates(0, &imm, 4);
        pass.DispatchWorkgroups(N / 64);
        pass.End();
        wgpu::CommandBuffer c = e.Finish();
        queue.Submit(1, &c);
        const std::vector<uint32_t> got = read_back(device, queue, out, N * 4);
        bool right = pipeline && got.size() == N;
        for (uint32_t i = 0; right && i < N; ++i)
            right = got[i] == 5000 + 7 + i;
        check(right, "immediates and a dynamic uniform offset reach the shader (out[i] = 5000 + 7 + i)");
    }
    {
        // A render pipeline of aurora's shape: immediates, two bind groups, blending, depth; and others aurora makes.
        const wgpu::BindGroupLayoutEntry g0[] = {
            {.binding = 0, .visibility = wgpu::ShaderStage::Vertex, .buffer = {.type = wgpu::BufferBindingType::Uniform}},
            {.binding = 1, .visibility = wgpu::ShaderStage::Vertex,
             .buffer = {.type = wgpu::BufferBindingType::ReadOnlyStorage}}};
        const wgpu::BindGroupLayoutEntry g1[] = {
            {.binding = 0, .visibility = wgpu::ShaderStage::Fragment,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 1, .visibility = wgpu::ShaderStage::Fragment, .sampler = {.type = wgpu::SamplerBindingType::Filtering}}};
        wgpu::BindGroupLayoutDescriptor d0{.entryCount = 2, .entries = g0}, d1{.entryCount = 2, .entries = g1};
        const wgpu::BindGroupLayout layouts[] = {device.CreateBindGroupLayout(&d0), device.CreateBindGroupLayout(&d1)};
        wgpu::PipelineLayoutDescriptor pld{.bindGroupLayoutCount = 2, .bindGroupLayouts = layouts, .immediateSize = 32};
        wgpu::PipelineLayout pl = device.CreatePipelineLayout(&pld);
        wgpu::ShaderModule module = wgsl_module(device, kRenderWgsl);
        const wgpu::BlendState alpha{.color = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::SrcAlpha,
                                               .dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha},
                                     .alpha = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::One,
                                               .dstFactor = wgpu::BlendFactor::Zero}};
        wgpu::ColorTargetState target{.format = wgpu::TextureFormat::RGBA8Unorm, .blend = &alpha};
        wgpu::FragmentState fs{.module = module, .entryPoint = "fs_main", .targetCount = 1, .targets = &target};
        wgpu::DepthStencilState depth{.format = wgpu::TextureFormat::Depth32Float,
                                      .depthWriteEnabled = wgpu::OptionalBool::True,
                                      .depthCompare = wgpu::CompareFunction::LessEqual, .depthBias = 2,
                                      .depthBiasSlopeScale = 1.5f};
        wgpu::RenderPipelineDescriptor rpd{.layout = pl, .vertex = {.module = module, .entryPoint = "vs_main"},
                                           .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList,
                                                         .frontFace = wgpu::FrontFace::CW, .cullMode = wgpu::CullMode::None},
                                           .depthStencil = &depth, .multisample = {.count = 1}, .fragment = &fs};
        wgpu::RenderPipeline gx_like = device.CreateRenderPipeline(&rpd);

        // Multisampled (4x), into BGRA8 with a stencil test like aurora's (Stencil8, Replace then Equal).
        wgpu::ColorTargetState bgra{.format = wgpu::TextureFormat::BGRA8Unorm, .writeMask = wgpu::ColorWriteMask::Red};
        wgpu::FragmentState fs2{.module = module, .entryPoint = "fs_main", .targetCount = 1, .targets = &bgra};
        wgpu::DepthStencilState stencil{.format = wgpu::TextureFormat::Stencil8,
                                        .stencilFront = {.compare = wgpu::CompareFunction::Equal,
                                                         .passOp = wgpu::StencilOperation::IncrementClamp},
                                        .stencilBack = {.compare = wgpu::CompareFunction::Always,
                                                        .passOp = wgpu::StencilOperation::Replace},
                                        .stencilReadMask = 0xFF, .stencilWriteMask = 0xFF};
        wgpu::RenderPipelineDescriptor rpd2 = rpd;
        rpd2.depthStencil = &stencil;
        rpd2.multisample.count = 4;
        rpd2.fragment = &fs2;
        wgpu::RenderPipeline msaa_stencil = device.CreateRenderPipeline(&rpd2);

        // ImGui's: vertex buffers, no bind groups, a 16-bit index strip... as a list here, with constant blending.
        wgpu::ShaderModule vin = wgsl_module(device, kVertexInputWgsl);
        const wgpu::VertexAttribute attrs[] = {{.format = wgpu::VertexFormat::Float32x2, .offset = 0, .shaderLocation = 0},
                                               {.format = wgpu::VertexFormat::Float32x2, .offset = 8, .shaderLocation = 1},
                                               {.format = wgpu::VertexFormat::Unorm8x4, .offset = 16, .shaderLocation = 2}};
        wgpu::VertexBufferLayout vbl{.stepMode = wgpu::VertexStepMode::Vertex, .arrayStride = 20, .attributeCount = 3,
                                     .attributes = attrs};
        const wgpu::BlendState constant{.color = {.srcFactor = wgpu::BlendFactor::Constant, .dstFactor = wgpu::BlendFactor::Zero},
                                        .alpha = {.srcFactor = wgpu::BlendFactor::One, .dstFactor = wgpu::BlendFactor::Zero}};
        wgpu::ColorTargetState t3{.format = wgpu::TextureFormat::RGBA8Unorm, .blend = &constant};
        wgpu::FragmentState fs3{.module = vin, .entryPoint = "fs_main", .targetCount = 1, .targets = &t3};
        wgpu::PipelineLayoutDescriptor empty{};
        wgpu::RenderPipelineDescriptor rpd3{.layout = device.CreatePipelineLayout(&empty),
                                            .vertex = {.module = vin, .entryPoint = "vs_main", .bufferCount = 1,
                                                       .buffers = &vbl},
                                            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleStrip,
                                                          .stripIndexFormat = wgpu::IndexFormat::Uint16},
                                            .multisample = {.count = 1}, .fragment = &fs3};
        wgpu::RenderPipeline imgui_like = device.CreateRenderPipeline(&rpd3);
        check(gx_like && msaa_stencil && imgui_like,
              "render pipelines: aurora's GX shape, 4x multisampled with a stencil test, and ImGui's vertex buffers");

        if (device.HasFeature(wgpu::FeatureName::DualSourceBlending))
        {
            wgpu::ShaderModule dual = wgsl_module(device, kDualSourceWgsl);
            const wgpu::BlendState src1{.color = {.srcFactor = wgpu::BlendFactor::One,
                                                  .dstFactor = wgpu::BlendFactor::OneMinusSrc1Alpha},
                                        .alpha = {.srcFactor = wgpu::BlendFactor::One, .dstFactor = wgpu::BlendFactor::Zero}};
            wgpu::ColorTargetState t4{.format = wgpu::TextureFormat::RGBA8Unorm, .blend = &src1};
            wgpu::FragmentState fs4{.module = dual, .entryPoint = "fs_main", .targetCount = 1, .targets = &t4};
            wgpu::RenderPipelineDescriptor rpd4{.layout = device.CreatePipelineLayout(&empty),
                                                .vertex = {.module = dual, .entryPoint = "vs_main"},
                                                .multisample = {.count = 1}, .fragment = &fs4};
            check(static_cast<bool>(device.CreateRenderPipeline(&rpd4)), "a dual-source blending pipeline (Src1Alpha)");
        }

        int before = g_errors.load();
        wgpu::RenderPipelineDescriptor wrong = rpd;
        wrong.vertex.entryPoint = "no_such_entry";
        check(!device.CreateRenderPipeline(&wrong) && g_errors.load() == before + 1,
              "a pipeline naming a missing entry point reports one validation error");
        before = g_errors.load();
        wgpu::BufferDescriptor bd{.usage = wgpu::BufferUsage::CopyDst, .size = 256};
        wgpu::Buffer not_uniform = device.CreateBuffer(&bd);
        wgpu::BufferDescriptor sd{.usage = wgpu::BufferUsage::Storage, .size = 256};
        wgpu::Buffer storage = device.CreateBuffer(&sd);
        const wgpu::BindGroupEntry bad[] = {{.binding = 0, .buffer = not_uniform}, {.binding = 1, .buffer = storage}};
        wgpu::BindGroupDescriptor bgd{.layout = layouts[0], .entryCount = 2, .entries = bad};
        check(!device.CreateBindGroup(&bgd) && g_errors.load() == before + 1,
              "a bind group with a buffer lacking Uniform usage reports one validation error");
    }

    // ---- render passes: drawn, then read back pixel by pixel ----
    {
        constexpr uint32_t S = 64, ROW = S * 4;
        const auto target = [&](wgpu::TextureFormat format, uint32_t samples = 1) {
            wgpu::TextureDescriptor td{.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc,
                                       .size = {S, S, 1}, .format = format, .sampleCount = samples};
            return device.CreateTexture(&td);
        };
        const auto pixel = [&](const std::vector<uint8_t> &img, uint32_t x, uint32_t y) {
            uint32_t v = 0;
            if (img.size() >= size_t{ROW} * S)
                std::memcpy(&v, &img[y * ROW + x * 4], 4);
            return v;
        };
        const auto rgba = [](uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; };
        const uint32_t RED = rgba(255, 0, 0, 255), GREEN = rgba(0, 255, 0, 255), BLUE = rgba(0, 0, 255, 255);

        wgpu::ShaderModule quad = wgsl_module(device, kQuadWgsl);
        wgpu::PipelineLayoutDescriptor imm_layout{.immediateSize = sizeof(QuadImm)};
        wgpu::PipelineLayout quad_layout = device.CreatePipelineLayout(&imm_layout);
        struct Options
        {
            wgpu::TextureFormat depth = wgpu::TextureFormat::Undefined;
            wgpu::CompareFunction depth_compare = wgpu::CompareFunction::Always;
            const wgpu::BlendState *blend = nullptr;
            wgpu::FrontFace front = wgpu::FrontFace::CCW;
            wgpu::CullMode cull = wgpu::CullMode::None;
            uint32_t samples = 1;
            wgpu::ColorWriteMask mask = wgpu::ColorWriteMask::All;
            wgpu::StencilFaceState stencil{};
        };
        const auto quad_pipeline = [&](const Options &o) {
            wgpu::ColorTargetState t{.format = wgpu::TextureFormat::RGBA8Unorm, .blend = o.blend, .writeMask = o.mask};
            wgpu::FragmentState fs{.module = quad, .entryPoint = "fs_main", .targetCount = 1, .targets = &t};
            wgpu::DepthStencilState ds{.format = o.depth,
                                       .depthWriteEnabled = o.depth == wgpu::TextureFormat::Depth32Float
                                                                ? wgpu::OptionalBool::True
                                                                : wgpu::OptionalBool::False,
                                       .depthCompare = o.depth == wgpu::TextureFormat::Depth32Float
                                                           ? o.depth_compare
                                                           : wgpu::CompareFunction::Undefined,
                                       .stencilFront = o.stencil, .stencilBack = o.stencil};
            wgpu::RenderPipelineDescriptor d{.layout = quad_layout, .vertex = {.module = quad, .entryPoint = "vs_main"},
                                             .primitive = {.frontFace = o.front, .cullMode = o.cull},
                                             .depthStencil = o.depth != wgpu::TextureFormat::Undefined ? &ds : nullptr,
                                             .multisample = {.count = o.samples}, .fragment = &fs};
            return device.CreateRenderPipeline(&d);
        };
        const auto draw_quad = [](const wgpu::RenderPassEncoder &pass, std::array<float, 4> colour,
                                  std::array<float, 4> rect, float z = 0.5f) {
            QuadImm imm{{colour[0], colour[1], colour[2], colour[3]}, {rect[0], rect[1], rect[2], rect[3]}, z, {}};
            pass.SetImmediates(0, &imm, sizeof(imm));
            pass.Draw(6);
        };
        const auto colour_pass = [&](const wgpu::CommandEncoder &e, const wgpu::Texture &tex, wgpu::Color clear,
                                     const wgpu::RenderPassDepthStencilAttachment *ds = nullptr,
                                     const wgpu::Texture *resolve = nullptr) {
            wgpu::RenderPassColorAttachment c{.view = tex.CreateView(), .loadOp = wgpu::LoadOp::Clear,
                                              .storeOp = wgpu::StoreOp::Store, .clearValue = clear};
            if (resolve != nullptr)
                c.resolveTarget = resolve->CreateView();
            wgpu::RenderPassDescriptor d{.colorAttachmentCount = 1, .colorAttachments = &c, .depthStencilAttachment = ds};
            return e.BeginRenderPass(&d);
        };
        const auto submit = [&](const wgpu::CommandEncoder &e) {
            wgpu::CommandBuffer c = e.Finish();
            queue.Submit(1, &c);
        };
        const std::array<float, 4> top_half{-1, 0, 1, 1}, whole{-1, -1, 1, 1}, red{1, 0, 0, 1}, green{0, 1, 0, 1};

        {
            // Clear to blue, draw red over the top half of clip space: it must land in the top rows of the texture.
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::RenderPipeline p = quad_pipeline({});
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 1, 1});
            pass.SetPipeline(p);
            draw_quad(pass, red, top_half);
            pass.End();
            submit(e);
            p = nullptr; // released while the GPU may still draw with it
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            check(pixel(img, 10, 5) == RED && pixel(img, 50, 30) == RED && pixel(img, 10, 40) == BLUE &&
                      pixel(img, 50, 60) == BLUE,
                  "clear, then a draw: top half of clip space lands in the top rows (y flipped right)");
        }
        {
            // Depth: red at 0.5, then green at 0.7 with LessEqual over the whole target: green only where nothing nearer.
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::TextureDescriptor dd{.usage = wgpu::TextureUsage::RenderAttachment, .size = {S, S, 1},
                                       .format = wgpu::TextureFormat::Depth32Float};
            wgpu::Texture depth = device.CreateTexture(&dd);
            wgpu::RenderPassDepthStencilAttachment ds{.view = depth.CreateView(), .depthLoadOp = wgpu::LoadOp::Clear,
                                                      .depthStoreOp = wgpu::StoreOp::Store, .depthClearValue = 1.0f};
            wgpu::RenderPipeline p = quad_pipeline({.depth = wgpu::TextureFormat::Depth32Float,
                                                    .depth_compare = wgpu::CompareFunction::LessEqual});
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 1, 1}, &ds);
            pass.SetPipeline(p);
            draw_quad(pass, red, top_half, 0.5f);
            draw_quad(pass, green, whole, 0.7f);
            pass.End();
            submit(e);
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            check(pixel(img, 20, 10) == RED && pixel(img, 20, 50) == GREEN,
                  "depth test: a farther draw stays behind a nearer one, and fills where nothing is nearer");
        }
        {
            // Culling: the quad is counter-clockwise; culling back faces keeps it only when CCW is the front.
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::RenderPipeline kept = quad_pipeline({.front = wgpu::FrontFace::CCW, .cull = wgpu::CullMode::Back});
            wgpu::RenderPipeline culled = quad_pipeline({.front = wgpu::FrontFace::CW, .cull = wgpu::CullMode::Back});
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 1, 1});
            pass.SetPipeline(kept);
            draw_quad(pass, red, {-1, 0, 1, 1});
            pass.SetPipeline(culled);
            draw_quad(pass, green, {-1, -1, 1, 0});
            pass.End();
            submit(e);
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            check(pixel(img, 30, 10) == RED && pixel(img, 30, 50) == BLUE,
                  "front faces and culling follow WebGPU's winding");
        }
        {
            // Scissor (left half), viewport (right half, a quad over its whole clip space), blend constant.
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            const wgpu::BlendState constant{
                .color = {.srcFactor = wgpu::BlendFactor::Constant, .dstFactor = wgpu::BlendFactor::Zero},
                .alpha = {.srcFactor = wgpu::BlendFactor::One, .dstFactor = wgpu::BlendFactor::Zero}};
            wgpu::RenderPipeline plain = quad_pipeline({});
            wgpu::RenderPipeline blended = quad_pipeline({.blend = &constant});
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 1, 1});
            pass.SetPipeline(plain);
            pass.SetScissorRect(0, 0, S / 2, S / 2);
            draw_quad(pass, red, whole);
            pass.SetScissorRect(0, 0, S, S);
            pass.SetViewport(S / 2, S / 2, S / 2, S / 2, 0, 1);
            pass.SetPipeline(blended);
            const wgpu::Color c{0.5, 0.25, 1.0, 1.0};
            pass.SetBlendConstant(&c);
            draw_quad(pass, {1, 1, 1, 1}, whole);
            pass.End();
            submit(e);
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            const uint32_t mixed = pixel(img, 48, 48);
            const auto near = [](uint32_t v, uint32_t want) { return (v > want ? v - want : want - v) <= 1; };
            check(pixel(img, 10, 10) == RED && pixel(img, 40, 10) == BLUE && pixel(img, 10, 40) == BLUE &&
                      near(mixed & 0xFF, 128) && near(mixed >> 8 & 0xFF, 64) && (mixed >> 16 & 0xFF) == 255,
                  "scissor and viewport place draws exactly; the blend constant scales the colour");
        }
        {
            // Stencil (aurora's pattern): mark the top half with Replace and no colour, then draw red where Equal.
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::TextureDescriptor sd{.usage = wgpu::TextureUsage::RenderAttachment, .size = {S, S, 1},
                                       .format = wgpu::TextureFormat::Stencil8};
            wgpu::Texture st = device.CreateTexture(&sd);
            wgpu::RenderPassDepthStencilAttachment ds{.view = st.CreateView(), .stencilLoadOp = wgpu::LoadOp::Clear,
                                                      .stencilStoreOp = wgpu::StoreOp::Store, .stencilClearValue = 0};
            wgpu::RenderPipeline mark = quad_pipeline({.depth = wgpu::TextureFormat::Stencil8,
                                                       .mask = wgpu::ColorWriteMask::None,
                                                       .stencil = {.compare = wgpu::CompareFunction::Always,
                                                                   .passOp = wgpu::StencilOperation::Replace}});
            wgpu::RenderPipeline test = quad_pipeline({.depth = wgpu::TextureFormat::Stencil8,
                                                       .stencil = {.compare = wgpu::CompareFunction::Equal}});
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 1, 1}, &ds);
            pass.SetStencilReference(1);
            pass.SetPipeline(mark);
            draw_quad(pass, green, top_half);
            pass.SetPipeline(test);
            draw_quad(pass, red, whole);
            pass.End();
            submit(e);
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            check(pixel(img, 10, 10) == RED && pixel(img, 10, 50) == BLUE,
                  "stencil: marked with Replace (colour masked off), then drawn only where Equal");
        }
        {
            // 4x multisampling, resolved into a single-sampled texture.
            wgpu::Texture ms = target(wgpu::TextureFormat::RGBA8Unorm, 4);
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::RenderPipeline p = quad_pipeline({.samples = 4});
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, ms, {0, 0, 1, 1}, nullptr, &t);
            pass.SetPipeline(p);
            draw_quad(pass, red, top_half);
            pass.End();
            submit(e);
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            check(pixel(img, 10, 10) == RED && pixel(img, 10, 50) == BLUE,
                  "a 4x multisampled draw resolves into a single-sampled texture");
        }
        {
            // A texture through a bind group: four texels, one per quarter of the target.
            const uint32_t texels[4] = {RED, GREEN, BLUE, rgba(255, 255, 255, 255)};
            wgpu::TextureDescriptor td{.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
                                       .size = {2, 2, 1}, .format = wgpu::TextureFormat::RGBA8Unorm};
            wgpu::Texture src = device.CreateTexture(&td);
            const wgpu::TexelCopyTextureInfo at{.texture = src};
            const wgpu::TexelCopyBufferLayout l{.bytesPerRow = 8, .rowsPerImage = 2};
            const wgpu::Extent3D sz{2, 2, 1};
            queue.WriteTexture(&at, texels, sizeof(texels), &l, &sz);
            const wgpu::BindGroupLayoutEntry entries[] = {
                {.binding = 0, .visibility = wgpu::ShaderStage::Fragment,
                 .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
                {.binding = 1, .visibility = wgpu::ShaderStage::Fragment,
                 .sampler = {.type = wgpu::SamplerBindingType::Filtering}}};
            wgpu::BindGroupLayoutDescriptor bgld{.entryCount = 2, .entries = entries};
            wgpu::BindGroupLayout bgl = device.CreateBindGroupLayout(&bgld);
            wgpu::PipelineLayoutDescriptor pld{.bindGroupLayoutCount = 1, .bindGroupLayouts = &bgl};
            wgpu::ShaderModule m = wgsl_module(device, kTexturedWgsl);
            wgpu::ColorTargetState ct{.format = wgpu::TextureFormat::RGBA8Unorm};
            wgpu::FragmentState fs{.module = m, .entryPoint = "fs_main", .targetCount = 1, .targets = &ct};
            wgpu::RenderPipelineDescriptor rpd{.layout = device.CreatePipelineLayout(&pld),
                                               .vertex = {.module = m, .entryPoint = "vs_main"},
                                               .multisample = {.count = 1}, .fragment = &fs};
            wgpu::RenderPipeline p = device.CreateRenderPipeline(&rpd);
            wgpu::SamplerDescriptor samp{};
            const wgpu::BindGroupEntry be[] = {{.binding = 0, .textureView = src.CreateView()},
                                               {.binding = 1, .sampler = device.CreateSampler(&samp)}};
            wgpu::BindGroupDescriptor bgd{.layout = bgl, .entryCount = 2, .entries = be};
            wgpu::BindGroup g = device.CreateBindGroup(&bgd);
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 0, 1});
            pass.SetBindGroup(0, g);
            pass.SetPipeline(p);
            pass.Draw(6);
            pass.End();
            submit(e);
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            check(pixel(img, 10, 10) == RED && pixel(img, 50, 10) == GREEN && pixel(img, 10, 50) == BLUE &&
                      pixel(img, 50, 50) == texels[3],
                  "a texture sampled through a bind group: texel (0, 0) at the top left, each in its quarter");
        }
        {
            // ImGui's way: a vertex buffer (position, uv, Unorm8x4 colour) and 16-bit indices.
            struct Vertex
            {
                float pos[2], uv[2];
                uint32_t colour;
            };
            const Vertex verts[4] = {{{-1, 0}, {0, 0}, GREEN}, {{1, 0}, {0, 0}, GREEN},
                                     {{1, 1}, {0, 0}, GREEN},  {{-1, 1}, {0, 0}, GREEN}};
            const uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
            wgpu::BufferDescriptor vbd{.usage = wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst, .size = sizeof(verts)};
            wgpu::Buffer vb = device.CreateBuffer(&vbd);
            queue.WriteBuffer(vb, 0, verts, sizeof(verts));
            wgpu::BufferDescriptor ibd{.usage = wgpu::BufferUsage::Index | wgpu::BufferUsage::CopyDst, .size = 12};
            wgpu::Buffer ib = device.CreateBuffer(&ibd);
            queue.WriteBuffer(ib, 0, indices, sizeof(indices));
            wgpu::ShaderModule m = wgsl_module(device, kVertexInputWgsl);
            const wgpu::VertexAttribute attrs[] = {{.format = wgpu::VertexFormat::Float32x2, .offset = 0, .shaderLocation = 0},
                                                   {.format = wgpu::VertexFormat::Float32x2, .offset = 8, .shaderLocation = 1},
                                                   {.format = wgpu::VertexFormat::Unorm8x4, .offset = 16, .shaderLocation = 2}};
            wgpu::VertexBufferLayout vbl{.stepMode = wgpu::VertexStepMode::Vertex, .arrayStride = sizeof(Vertex),
                                         .attributeCount = 3, .attributes = attrs};
            wgpu::ColorTargetState ct{.format = wgpu::TextureFormat::RGBA8Unorm};
            wgpu::FragmentState fs{.module = m, .entryPoint = "fs_main", .targetCount = 1, .targets = &ct};
            wgpu::PipelineLayoutDescriptor none{};
            wgpu::RenderPipelineDescriptor rpd{.layout = device.CreatePipelineLayout(&none),
                                               .vertex = {.module = m, .entryPoint = "vs_main", .bufferCount = 1,
                                                          .buffers = &vbl},
                                               .multisample = {.count = 1}, .fragment = &fs};
            wgpu::RenderPipeline p = device.CreateRenderPipeline(&rpd);
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 1, 1});
            pass.SetPipeline(p);
            pass.SetVertexBuffer(0, vb);
            pass.SetIndexBuffer(ib, wgpu::IndexFormat::Uint16);
            pass.DrawIndexed(6);
            pass.End();
            submit(e);
            const auto img = read_texture(device, queue, t, 0, S, S, ROW);
            check(pixel(img, 30, 10) == GREEN && pixel(img, 30, 50) == BLUE,
                  "vertex and 16-bit index buffers: an indexed quad with per-vertex colour");
        }
        {
            const int before = g_errors.load();
            wgpu::Texture t = target(wgpu::TextureFormat::RGBA8Unorm);
            wgpu::CommandEncoder e = device.CreateCommandEncoder();
            wgpu::RenderPassEncoder pass = colour_pass(e, t, {0, 0, 0, 1});
            pass.Draw(3); // no pipeline
            pass.End();
            wgpu::CommandBuffer c = e.Finish();
            check(g_errors.load() == before + 1, "a draw without a pipeline reports one validation error");
        }
    }

    // ---- presentation: a headless surface stands in for the console's display ----
    {
        wgpu::ChainedStruct headless;
        headless.sType = static_cast<wgpu::SType>(PS5WGPU_STYPE_SURFACE_SOURCE_HEADLESS);
        wgpu::SurfaceDescriptor sd{.nextInChain = &headless};
        wgpu::Surface surface = g_instance.CreateSurface(&sd);
        wgpu::SurfaceCapabilities caps;
        const bool have_caps = surface && surface.GetCapabilities(adapter, &caps) == wgpu::Status::Success;
        bool fifo = false;
        for (size_t i = 0; have_caps && i < caps.presentModeCount; ++i)
            fifo = fifo || caps.presentModes[i] == wgpu::PresentMode::Fifo;
        check(have_caps && caps.formatCount > 0 && fifo, "a surface, its formats and present modes (Fifo among them)");

        // Configured as aurora does, then three frames drawn and shown; again in a format the display lacks, which
        // the layer converts (and scales, when sizes differ) as it copies each frame out.
        std::vector<wgpu::TextureFormat> formats{caps.formatCount > 0 ? caps.formats[0] : wgpu::TextureFormat::BGRA8Unorm};
        for (wgpu::TextureFormat f : {wgpu::TextureFormat::RGBA8Unorm, wgpu::TextureFormat::BGRA8Unorm,
                                      wgpu::TextureFormat::RGB10A2Unorm, wgpu::TextureFormat::R8Unorm})
        {
            bool offered = false;
            for (size_t i = 0; i < caps.formatCount; ++i)
                offered = offered || caps.formats[i] == f;
            if (!offered)
            {
                formats.push_back(f); // the first the display lacks: converted as each frame is copied out
                break;
            }
        }
        int shown = 0, wanted = 0;
        for (wgpu::TextureFormat format : formats)
        {
            wgpu::SurfaceConfiguration config{.device = device, .format = format,
                                              .usage = wgpu::TextureUsage::RenderAttachment, .width = 64, .height = 48,
                                              .presentMode = wgpu::PresentMode::Fifo};
            surface.Configure(&config);
            for (int frame = 0; frame < 3; ++frame)
            {
                ++wanted;
                wgpu::SurfaceTexture st;
                surface.GetCurrentTexture(&st);
                if (st.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal || !st.texture ||
                    st.texture.GetWidth() != 64 || st.texture.GetHeight() != 48)
                    continue;
                wgpu::CommandEncoder e = device.CreateCommandEncoder();
                wgpu::RenderPassColorAttachment c{.view = st.texture.CreateView(), .loadOp = wgpu::LoadOp::Clear,
                                                  .storeOp = wgpu::StoreOp::Store,
                                                  .clearValue = {0.1 * frame, 0.2, 0.6, 1.0}};
                wgpu::RenderPassDescriptor rpd{.colorAttachmentCount = 1, .colorAttachments = &c};
                wgpu::RenderPassEncoder pass = e.BeginRenderPass(&rpd);
                pass.End();
                wgpu::CommandBuffer cb = e.Finish();
                queue.Submit(1, &cb);
                if (surface.Present() == wgpu::Status::Success)
                    ++shown;
            }
        }
        std::printf("     %zu configuration(s): %s\n", formats.size(),
                    formats.size() > 1 ? "the display's own format, and one it lacks, converted on the way out"
                                       : "the display's own format (it offers every candidate: no conversion run)");
        check(shown == wanted, "frames drawn into the surface's texture and presented, every one");
        surface.Unconfigure();
        wgpu::SurfaceTexture after;
        surface.GetCurrentTexture(&after);
        check(after.status == wgpu::SurfaceGetCurrentTextureStatus::Error && !after.texture,
              "after Unconfigure, no texture is handed out");
    }
    {
        // aurora's instance setup chains Dawn's own descriptor (Dawn toggles, validation level): accepted and passed over.
        dawn::native::DawnInstanceDescriptor dawn_desc;
        dawn_desc.backendValidationLevel = dawn::native::BackendValidationLevel::Disabled;
        wgpu::InstanceDescriptor id{.nextInChain = &dawn_desc};
        check(dawn_desc.sType == wgpu::SType::DawnInstanceDescriptor && static_cast<bool>(wgpu::CreateInstance(&id)),
              "an instance made with Dawn's own descriptor chained, as aurora makes it");
    }

    check(g_errors.load() == 6, "no error reported but the six deliberate ones");
    queue = nullptr;
    device = nullptr;
    check(g_lost_destroyed.load() == 1, "releasing the device reports it lost with reason Destroyed");
    adapter = nullptr;
    g_instance = nullptr;
    std::printf("%s: %d check(s) failed\n", g_failed == 0 ? "WebGPU layer core: all checks passed" : "WebGPU layer core",
                g_failed);
    return g_failed == 0 ? 0 : 1;
}
