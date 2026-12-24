// PS5MKWii: fills our WebGPU layer's descriptor pools to the last entry, on the PS5's own driver built for this machine
// (scripts/setup_radv_host.sh), where the memory after each pool cannot be touched, as on the console.
// SPDX-License-Identifier: GPL-3.0-or-later
//   check <seed>     makes 40,000 bind groups of 1 to 8 textures with as many samplers or none, in a random order, as a
//                    game's draws mix them; a write past a pool ends it with SIGSEGV
#include <webgpu/webgpu_cpp.h>

#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

static volatile int g_made = 0;
static void fault(int, siginfo_t *info, void *)
{
    const auto at = reinterpret_cast<uintptr_t>(info->si_addr);
    std::printf("fault at 0x%zx (%s) after %d bind groups\n", static_cast<size_t>(at),
                at % 0x4000 == 0 ? "the start of a page" : "inside a page", g_made);
    std::fflush(stdout);
    std::_Exit(139);
}

int main(int argc, char **argv)
{
    struct sigaction action{};
    action.sa_sigaction = fault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, nullptr);
    std::mt19937 random(argc > 1 ? std::atoi(argv[1]) : 1);
    const std::array features{wgpu::InstanceFeatureName::TimedWaitAny};
    const wgpu::InstanceDescriptor id{.requiredFeatureCount = features.size(), .requiredFeatures = features.data()};
    wgpu::Instance instance = wgpu::CreateInstance(&id);
    wgpu::Adapter adapter;
    const wgpu::RequestAdapterOptions options{.featureLevel = wgpu::FeatureLevel::Compatibility,
                                              .backendType = wgpu::BackendType::Vulkan};
    instance.WaitAny(instance.RequestAdapter(&options, wgpu::CallbackMode::WaitAnyOnly,
                                             [&](wgpu::RequestAdapterStatus, wgpu::Adapter a, wgpu::StringView) { adapter = std::move(a); }),
                     5'000'000'000ull);
    if (!adapter)
        return std::puts("no adapter"), 2;
    static int errors = 0;
    wgpu::DeviceDescriptor dd{};
    dd.SetUncapturedErrorCallback([](const wgpu::Device &, wgpu::ErrorType, wgpu::StringView m) {
        if (errors++ == 0)
            std::printf("error: %.*s\n", static_cast<int>(m.length), m.data);
    });
    wgpu::Device device;
    instance.WaitAny(adapter.RequestDevice(&dd, wgpu::CallbackMode::WaitAnyOnly,
                                           [&](wgpu::RequestDeviceStatus, wgpu::Device d, wgpu::StringView) { device = std::move(d); }),
                     5'000'000'000ull);
    if (!device)
        return std::puts("no device"), 2;

    const wgpu::TextureDescriptor td{.usage = wgpu::TextureUsage::TextureBinding, .size = {4, 4, 1}, .format = wgpu::TextureFormat::RGBA8Unorm};
    const wgpu::TextureView view = device.CreateTexture(&td).CreateView();
    const wgpu::Sampler sampler = device.CreateSampler();
    struct Shape
    {
        wgpu::BindGroupLayout layout;
        std::vector<wgpu::BindGroupEntry> entries;
    };
    std::vector<Shape> shapes;
    for (uint32_t textures = 1; textures <= 8; ++textures)
        for (const uint32_t samplers : {0u, textures})
        {
            std::vector<wgpu::BindGroupLayoutEntry> le(textures + samplers);
            Shape shape{.entries = std::vector<wgpu::BindGroupEntry>(textures + samplers)};
            for (uint32_t i = 0; i < textures + samplers; ++i)
            {
                le[i].binding = shape.entries[i].binding = i;
                le[i].visibility = wgpu::ShaderStage::Fragment;
                if (i < textures)
                    le[i].texture.sampleType = wgpu::TextureSampleType::Float, shape.entries[i].textureView = view;
                else
                    le[i].sampler.type = wgpu::SamplerBindingType::Filtering, shape.entries[i].sampler = sampler;
            }
            const wgpu::BindGroupLayoutDescriptor ld{.entryCount = le.size(), .entries = le.data()};
            shape.layout = device.CreateBindGroupLayout(&ld);
            shapes.push_back(std::move(shape));
        }
    std::vector<wgpu::BindGroup> groups; // kept, so the pools fill
    for (int i = 0; i < 40000; g_made = ++i)
    {
        const Shape &shape = shapes[random() % shapes.size()];
        const wgpu::BindGroupDescriptor gd{.layout = shape.layout, .entryCount = shape.entries.size(), .entries = shape.entries.data()};
        groups.push_back(device.CreateBindGroup(&gd));
        if (!groups.back() || errors)
            return std::printf("FAIL bind group %d\n", i), 1;
    }
    std::puts("PASS");
    std::fflush(stdout);
    std::_Exit(0); // the driver's teardown is not what this checks
}
