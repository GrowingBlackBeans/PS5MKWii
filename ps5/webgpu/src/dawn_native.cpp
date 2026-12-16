/*
 * PS5MKWii WebGPU layer: the one piece of Dawn's own C++ API aurora calls (lib/webgpu/gpu.cpp, at instance creation).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * aurora chains a dawn::native::DawnInstanceDescriptor (validation level, a logging callback, Dawn toggles) into
 * wgpuCreateInstance. Its constructor lives in Dawn's library, so the layer defines it, exactly as Dawn does: it marks
 * the struct's sType. wgpuCreateInstance passes over the chain: there are no Dawn toggles or backend validation here,
 * and aurora also sets its logging callback on the device, where the layer reports.
 */
#include <dawn/native/DawnNative.h>

namespace dawn::native
{
DawnInstanceDescriptor::DawnInstanceDescriptor()
{
    sType = wgpu::SType::DawnInstanceDescriptor;
}
} // namespace dawn::native
