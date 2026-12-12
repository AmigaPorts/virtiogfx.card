/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <exec/execbase.h>
#include <libraries/openpci.h>
#include "gpu.h"

#define GPU_NAME "VirtIO"

struct VirtioCard {
    struct Gpu gpu;
    struct GpuTiming timing;
    struct ExecBase* exec;
    struct Library* pci;
    struct pci_dev* device;
    struct Node owner;
    UWORD saved_command;
    UBYTE* bars[6];
    ULONG lengths[6];
    UBYTE* queue_allocation;
    struct GpuBuffer memory;
    struct BoardInfo* board;
    struct Task task;
    struct Task* creator;
    struct Device* timer;
    ULONG refresh_ticks;
    ULONG signal;
    ULONG stack[2048];
    ULONG offset, pitch;
    UWORD x, y;
    BOOL ready, enabled, selected, panned, failed;
};

BOOL openHardware(struct VirtioCard* card, struct Library* pci, struct pci_dev* device);
BOOL closeHardware(struct VirtioCard* card);
