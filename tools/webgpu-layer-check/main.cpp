// Check of PS5MKWii's WebGPU layer (ps5/webgpu) on the build machine: Mesa's software Vulkan with Khronos's validation
// layer, synchronization validation on (scripts/webgpu_layer_check.sh). It drives the layer through Dawn's C++ API, as
// aurora does: aurora's startup sequence, then what the core promises. One line per check; exit 1 on any failure.
#include <webgpu/webgpu_cpp.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
int g_failed = 0;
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

    check(g_errors.load() == 3, "no error reported but the three deliberate ones");
    queue = nullptr;
    device = nullptr;
    check(g_lost_destroyed.load() == 1, "releasing the device reports it lost with reason Destroyed");
    adapter = nullptr;
    g_instance = nullptr;
    std::printf("%s: %d check(s) failed\n", g_failed == 0 ? "WebGPU layer core: all checks passed" : "WebGPU layer core",
                g_failed);
    return g_failed == 0 ? 0 : 1;
}
