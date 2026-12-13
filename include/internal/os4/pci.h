/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "os4/dma.h"

#include <exec/nodes.h>

enum VirtioStage {
    GPU_CLOSED,
    GPU_LIBRARY,
    GPU_INTERFACE,
    GPU_FIND,
    GPU_CLAIM,
    GPU_COMMAND,
    GPU_QUEUE,
    GPU_START,
    GPU_TIMING,
    GPU_MEMORY,
    GPU_OPEN
};

struct VirtioPci {
    struct GpuDma dma;
    struct Gpu gpu;
    struct GpuTiming timing;
    struct GpuBuffer memory;
    struct GpuBuffer expanded;
    struct Library* library;
    struct PCIEIFace* pci;
    struct pci_dev* device;
    struct Node owner;
    uint16_t saved_command;
    uint8_t* bars[6];
    uint32_t lengths[6];
    uint8_t* queue_allocation;
    enum VirtioStage stage;
};

// Start with a cleared card. Preserve the storage on failure if device is
// still set. The GPU must release all outstanding DMA before the next open.
bool openVirtioGpu(struct VirtioPci* card, struct ExecIFace* exec);
bool closeVirtioGpu(struct VirtioPci* card);
