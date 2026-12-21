/*
 * PS5MKWii WebGPU layer: shader modules. aurora gives WGSL; Tint (ps5/tint_compile.cpp, the path Spike 2 proved on the
 * console) turns each entry point into SPIR-V, and each becomes a Vulkan shader module.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Every entry point is compiled when the module is made, as aurora's modules hold only the entry points it uses (a
 * vertex and a fragment shader, or one compute shader). WGSL errors are reported there, as Dawn reports them.
 *
 * Tint takes about 8 ms a shader on the console, so its SPIR-V goes into the application's own cache when the device was
 * given one (Dawn's DawnCacheDeviceDescriptor; aurora always gives one), and the next launch reads it back. A saved entry
 * that is not whole is ignored and made again.
 */
#include "internal.hpp"

#include "ps5_webgpu.h"
#include "tint_compile.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>

using namespace ps5wgpu;

// ---- what compiling costs ----
namespace
{
std::mutex g_stats_lock;
PS5WGPUCompileStats g_stats{};

double ms_since(Clock::time_point started)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - started).count();
}
} // namespace

void ps5wgpu::count_shader(bool loaded, Clock::time_point started)
{
    std::lock_guard guard(g_stats_lock);
    ++(loaded ? g_stats.shaders_loaded : g_stats.shaders_translated);
    g_stats.shader_ms += ms_since(started);
}

void ps5wgpu::count_pipeline(Clock::time_point started)
{
    const double ms = ms_since(started);
    std::lock_guard guard(g_stats_lock);
    ++g_stats.pipelines;
    g_stats.pipeline_ms += ms;
    g_stats.slowest_pipeline_ms = std::max(g_stats.slowest_pipeline_ms, ms);
}

extern "C" void ps5wgpu_compile_stats(PS5WGPUCompileStats *stats)
{
    std::lock_guard guard(g_stats_lock);
    *stats = g_stats;
}

// ---- saved SPIR-V ----
// An entry, in 32-bit words: magic, a checksum of everything after it (2 words), the number of entry points; then for each
// its stage, name length in bytes, SPIR-V length in words, the name padded with zeros to whole words, and the SPIR-V.
namespace
{
using EntryPoints = std::vector<mkw::tint_compile::EntryPoint>;
constexpr uint32_t saved_magic = 0x31565053; // "SPV1"
constexpr uint32_t spirv_magic = 0x07230203;
constexpr size_t saved_header = 3;

uint64_t checksum(const uint32_t *words, size_t count) // FNV-1a over whole words
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < count; ++i)
        h = (h ^ words[i]) * 0x100000001b3ull;
    return h;
}

std::string cache_key(const std::string &wgsl)
{
    return std::string("ps5wgpu spirv ") + mkw::tint_compile::output_version + '\n' + wgsl;
}

std::vector<uint32_t> pack(const EntryPoints &entries)
{
    std::vector<uint32_t> words(saved_header);
    words.push_back(static_cast<uint32_t>(entries.size()));
    for (const auto &e : entries)
    {
        words.push_back(static_cast<uint32_t>(e.stage));
        words.push_back(static_cast<uint32_t>(e.name.size()));
        words.push_back(static_cast<uint32_t>(e.spirv.size()));
        const size_t at = words.size();
        words.resize(at + (e.name.size() + 3) / 4);
        std::memcpy(words.data() + at, e.name.data(), e.name.size());
        words.insert(words.end(), e.spirv.begin(), e.spirv.end());
    }
    const uint64_t sum = checksum(words.data() + saved_header, words.size() - saved_header);
    words[0] = saved_magic;
    words[1] = static_cast<uint32_t>(sum);
    words[2] = static_cast<uint32_t>(sum >> 32);
    return words;
}

bool unpack(const std::vector<uint32_t> &words, EntryPoints &entries)
{
    if (words.size() <= saved_header || words[0] != saved_magic)
        return false;
    const uint64_t sum = checksum(words.data() + saved_header, words.size() - saved_header);
    if (words[1] != static_cast<uint32_t>(sum) || words[2] != static_cast<uint32_t>(sum >> 32))
        return false;
    size_t at = saved_header;
    const uint32_t count = words[at++];
    for (uint32_t i = 0; i < count; ++i)
    {
        if (words.size() - at < 3)
            return false;
        const uint32_t stage = words[at], name_bytes = words[at + 1], spirv_words = words[at + 2];
        at += 3;
        const size_t name_words = (size_t{name_bytes} + 3) / 4;
        if (stage > static_cast<uint32_t>(mkw::tint_compile::Stage::compute) || name_words > words.size() - at ||
            spirv_words > words.size() - at - name_words || spirv_words == 0 || words[at + name_words] != spirv_magic)
            return false;
        mkw::tint_compile::EntryPoint e;
        e.stage = static_cast<mkw::tint_compile::Stage>(stage);
        e.name.assign(reinterpret_cast<const char *>(words.data() + at), name_bytes);
        at += name_words;
        e.spirv.assign(words.begin() + static_cast<ptrdiff_t>(at), words.begin() + static_cast<ptrdiff_t>(at + spirv_words));
        at += spirv_words;
        entries.push_back(std::move(e));
    }
    return count > 0 && at == words.size();
}

bool load_saved(WGPUDeviceImpl *device, const std::string &key, EntryPoints &entries)
{
    const auto &load = device->cache_load;
    if (load.callback == nullptr)
        return false;
    const auto *k = reinterpret_cast<const uint8_t *>(key.data());
    const size_t bytes = load.callback(key.size(), k, 0, nullptr, load.userdata1, load.userdata2); // how large it is
    if (bytes == 0 || bytes % sizeof(uint32_t) != 0 || bytes > (64u << 20))
        return false;
    std::vector<uint32_t> words(bytes / sizeof(uint32_t));
    if (load.callback(key.size(), k, bytes, reinterpret_cast<uint8_t *>(words.data()), load.userdata1, load.userdata2) != bytes)
        return false;
    if (unpack(words, entries))
        return true;
    entries.clear();
    return false;
}

void save(WGPUDeviceImpl *device, const std::string &key, const EntryPoints &entries)
{
    const auto &store = device->cache_store;
    if (store.callback == nullptr || entries.empty())
        return;
    const std::vector<uint32_t> words = pack(entries);
    store.callback(key.size(), reinterpret_cast<const uint8_t *>(key.data()), words.size() * sizeof(uint32_t),
                   reinterpret_cast<const uint8_t *>(words.data()), store.userdata1, store.userdata2);
}
} // namespace

const WGPUShaderModuleImpl::Entry *WGPUShaderModuleImpl::find(const char *name, size_t length, VkShaderStageFlagBits stage) const
{
    if (name == nullptr) // WebGPU: no name means the module's only entry point for this stage
    {
        const Entry *only = nullptr;
        for (const Entry &e : entries)
            if (e.stage == stage)
            {
                if (only != nullptr)
                    return nullptr;
                only = &e;
            }
        return only;
    }
    const size_t n = length == WGPU_STRLEN ? std::strlen(name) : length;
    for (const Entry &e : entries)
        if (e.stage == stage && e.name.size() == n && std::memcmp(e.name.data(), name, n) == 0)
            return &e;
    return nullptr;
}

WGPUShaderModuleImpl::~WGPUShaderModuleImpl()
{
    // Vulkan pipelines keep what they need: a shader module may go as soon as nothing will make a pipeline from it.
    std::lock_guard guard(device->lock);
    for (Entry &e : entries)
        device->vk.vkDestroyShaderModule(device->device, e.module, nullptr);
}

extern "C" WGPUShaderModule wgpuDeviceCreateShaderModule(WGPUDevice device, WGPUShaderModuleDescriptor const *descriptor)
{
    auto *m = new WGPUShaderModuleImpl;
    m->device = Ref<WGPUDeviceImpl>(device);
    const WGPUShaderSourceWGSL *wgsl = nullptr;
    for (const WGPUChainedStruct *c = descriptor->nextInChain; c != nullptr; c = c->next)
        if (c->sType == WGPUSType_ShaderSourceWGSL)
            wgsl = reinterpret_cast<const WGPUShaderSourceWGSL *>(c);
    if (wgsl == nullptr)
    {
        device->error(WGPUErrorType_Validation, "CreateShaderModule: only WGSL source is supported");
        return m;
    }

    // The cache and Tint run outside the device lock: it is the slow part (milliseconds a shader), and touches no device state.
    const std::string source = to_string(wgsl->code);
    const auto started = Clock::now();
    const std::string key = cache_key(source);
    EntryPoints compiled;
    const bool loaded = load_saved(device, key, compiled);
    if (!loaded)
    {
        static std::once_flag tint_ready;
        std::call_once(tint_ready, [] { mkw::tint_compile::initialize(); });
        std::string error;
        if (!mkw::tint_compile::wgsl_to_spirv_all(source, compiled, error))
        {
            device->error(WGPUErrorType_Validation, "CreateShaderModule: " + error);
            return m;
        }
        save(device, key, compiled);
    }
    count_shader(loaded, started);

    std::lock_guard guard(device->lock);
    for (auto &ep : compiled)
    {
        WGPUShaderModuleImpl::Entry e;
        e.name = ep.name;
        e.stage = ep.stage == mkw::tint_compile::Stage::vertex     ? VK_SHADER_STAGE_VERTEX_BIT
                  : ep.stage == mkw::tint_compile::Stage::fragment ? VK_SHADER_STAGE_FRAGMENT_BIT
                                                                   : VK_SHADER_STAGE_COMPUTE_BIT;
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = ep.spirv.size() * sizeof(uint32_t);
        ci.pCode = ep.spirv.data();
        if (device->vk.vkCreateShaderModule(device->device, &ci, nullptr, &e.module) != VK_SUCCESS)
        {
            device->error(WGPUErrorType_OutOfMemory, "CreateShaderModule: vkCreateShaderModule failed for " + ep.name);
            return m; // the entries made so far are freed with the module
        }
        m->entries.push_back(std::move(e));
    }
    m->valid = true;
    return m;
}

extern "C" void wgpuShaderModuleAddRef(WGPUShaderModule module)
{
    add_ref(module);
}
extern "C" void wgpuShaderModuleRelease(WGPUShaderModule module)
{
    release(module);
}
