/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

enum {
    VIRTIO_VENDOR = 0x1af4,
    VIRTIO_GPU = 0x1050,
    GPU_QUEUE_BYTES = 2048,
    GPU_QUEUE_ALIGN = 64,
    GPU_EDID_BYTES = 1024
};

struct GpuBuffer {
    uint8_t* data;
    uint32_t bus;
    uint32_t size;
};

// Addresses and sizes refer to the current PCI function. The caller owns the
// PCI claim and the DMA buffers until gpuReset succeeds.
struct GpuBus {
    void* context;
    uint32_t (*config)(void* context, unsigned offset, unsigned width);
    uintptr_t (*map)(void* context, unsigned bar, uint32_t offset, uint32_t length);
    uint32_t (*read)(void* context, uintptr_t address, unsigned width);
    void (*write)(void* context, uintptr_t address, unsigned width, uint32_t value);
    bool (*enableMaster)(void* context);
    bool (*publish)(void* context, const struct GpuBuffer* buffer);
    // Refresh only the device-written subrange of the published queue.
    bool (*collect)(void* context, const struct GpuBuffer* buffer);
    void (*finish)(void* context, const struct GpuBuffer* buffer);
};

struct Gpu {
    struct GpuBus io;
    struct GpuBuffer queue;
    uintptr_t common;
    uintptr_t notify;
    uintptr_t config;
    uint32_t notify_length;
    uint32_t notify_multiplier;
    uint32_t fence;
    uint16_t index;
    uint32_t scanout;
    uint32_t width;
    uint32_t height;
    uint32_t edid_bytes;
    uint8_t edid[GPU_EDID_BYTES];
    bool queue_pending;
    bool surface_pending;
    bool needs_reset;
    bool ready;
    bool attached;
    bool visible;
    struct GpuBuffer surface;
    uint32_t stride;
    uint32_t x;
};

// Start with a cleared structure. Calls on one GPU must be serialized.
bool gpuStart(struct Gpu* gpu, const struct GpuBus* io, const struct GpuBuffer* queue);
bool gpuReset(struct Gpu* gpu);
bool gpuShow(struct Gpu* gpu, const struct GpuBuffer* pixels, uint32_t pitch, uint32_t x, uint32_t y);
bool gpuBlank(struct Gpu* gpu);

struct GpuTiming {
    uint32_t clock_hz;
    uint16_t htotal, vtotal;
    uint16_t hfront, vfront;
    uint16_t hsync, vsync;
    bool positive_h, positive_v;
};

bool gpuTiming(const struct Gpu* gpu, struct GpuTiming* timing);
