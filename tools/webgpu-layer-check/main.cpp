// Check of PS5MKWii's WebGPU layer (ps5/webgpu) on the build machine: Mesa's software Vulkan with Khronos's validation
// layer, synchronization validation on (scripts/webgpu_layer_check.sh). It drives the layer through Dawn's C++ API, as
// aurora does: aurora's startup sequence, then what the core promises. One line per check; exit 1 on any failure.
#include <webgpu/webgpu_cpp.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

    check(g_errors.load() == 1, "no error reported but the deliberate one");
    queue = nullptr;
    device = nullptr;
    check(g_lost_destroyed.load() == 1, "releasing the device reports it lost with reason Destroyed");
    adapter = nullptr;
    g_instance = nullptr;
    std::printf("%s: %d check(s) failed\n", g_failed == 0 ? "WebGPU layer core: all checks passed" : "WebGPU layer core",
                g_failed);
    return g_failed == 0 ? 0 : 1;
}
