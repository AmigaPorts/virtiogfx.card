/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "gpu.h"

struct ExecIFace;

// Embed first in the OS4 bus context. PCI owns the locked allocations
// and their bus addresses until the transport confirms a complete reset.
struct GpuDma {
    struct ExecIFace* exec;
    struct Gpu* gpu;
};

bool publishGpuDma(void* context, const struct GpuBuffer* memory);
bool collectGpuDma(void* context, const struct GpuBuffer* memory);
void finishGpuDma(void* context, const struct GpuBuffer* memory);
