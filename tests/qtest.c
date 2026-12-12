/* SPDX-License-Identifier: MPL-2.0 */
// Link the unmodified core with these qtest bus callbacks under a test runtime.
#include "gpu.h"
#include <stdio.h>
#include <stdlib.h>

static uint32_t transaction(const char* type, uintptr_t address, unsigned width, uint32_t value)
{
    printf("%s %lx %x %x\n", type, (unsigned long)address, width, value);
    fflush(stdout);
    if (scanf("%x", &value) != 1) {
        exit(80);
    }
    return value;
}

static uint32_t config(void* context, unsigned offset, unsigned width)
{
    (void)context;
    return transaction("config", offset, width, 0);
}

static uintptr_t map(void* context, unsigned bar, uint32_t offset, uint32_t length)
{
    (void)context;
    return transaction("map", bar, offset, length);
}

static uint32_t readReg(void* context, uintptr_t address, unsigned width)
{
    (void)context;
    return transaction("read", address, width, 0);
}

static void writeReg(void* context, uintptr_t address, unsigned width, uint32_t value)
{
    (void)context;
    transaction("write", address, width, value);
}

static bool master(void* context)
{
    (void)context;
    return transaction("master", 0, 0, 0);
}

static bool pending[2];
static bool lose_completion;

static void finish(void* context, const struct GpuBuffer* buffer)
{
    unsigned slot = context != buffer->data;
    if (!pending[slot]) {
        abort();
    }
    pending[slot] = false;
}

static bool publish(void* context, const struct GpuBuffer* buffer)
{
    unsigned slot = context != buffer->data;
    if (pending[slot]) {
        abort();
    }
    pending[slot] = true;
    if (context != buffer->data) {
        return transaction("pixels", buffer->bus, buffer->size, 0);
    }

    printf("publish %x %x ", buffer->bus, buffer->size);
    for (unsigned i = 0; i < buffer->size; ++i) {
        printf("%02x", buffer->data[i]);
    }
    putchar('\n');
    fflush(stdout);
    unsigned result;
    return scanf("%x", &result) == 1 && result;
}

static bool collect(void* context, const struct GpuBuffer* buffer)
{
    (void)context;
    if (lose_completion) {
        return false;
    }

    printf("collect %x %x 0\n", buffer->bus, buffer->size);
    fflush(stdout);
    for (unsigned i = 0; i < buffer->size; ++i) {
        unsigned byte;
        if (scanf("%2x", &byte) != 1) {
            return false;
        }
        buffer->data[i] = byte;
    }
    return true;
}

int main(void)
{
    static struct Gpu gpu;
    static uint8_t bytes[GPU_QUEUE_BYTES] __attribute__((aligned(GPU_QUEUE_ALIGN)));
    const struct GpuBus io = {bytes, config, map, readReg, writeReg, master, publish, collect, finish};
    const struct GpuBuffer queue = {bytes, 0x1000000, sizeof(bytes)};

    if (!gpuStart(&gpu, &io, &queue)) {
        fprintf(stderr, "Start failed, fence %u\n", gpu.fence);
        return 1;
    }

    fprintf(stderr, "Mode %ux%u, EDID %u\n", gpu.width, gpu.height, gpu.edid_bytes);
    struct GpuTiming timing;
    if (!gpuTiming(&gpu, &timing) || timing.htotal <= gpu.width || timing.vtotal <= gpu.height) {
        return 5;
    }
    transaction("mode", gpu.width, gpu.height, gpu.edid_bytes);
    unsigned pitch = (gpu.width + 16) * 4;
    struct GpuBuffer framebuffer = {calloc(gpu.height + 2, pitch), 0x2000000, (gpu.height + 2) * pitch};

    if (gpuShow(&gpu, &framebuffer, pitch, 17, 0) || gpuShow(&gpu, &framebuffer, pitch, 0, 3)) {
        return 2;
    }

    if (!framebuffer.data) {
        return 6;
    }

    for (unsigned f = 0; f < 4; ++f) {
        unsigned x = f == 2 ? 8 : 0;
        unsigned y = f == 3 ? 2 : 0;

        if (!gpuShow(&gpu, &framebuffer, pitch, x, y)) {
            fprintf(stderr, "Display failed, fence %u\n", gpu.fence);
            return 3;
        }
        transaction("frame", f, x, y);
    }

    if (!gpuBlank(&gpu) || gpu.visible || pending[0] || pending[1]) {
        return 4;
    }

    // A lost completion must keep both buffers pinned until reset.
    lose_completion = true;
    if (gpuShow(&gpu, &framebuffer, pitch, 0, 2) || gpu.ready || !pending[0] || !pending[1]) {
        return 7;
    }

    if (!gpuReset(&gpu) || pending[0] || pending[1]) {
        return 8;
    }
    free(framebuffer.data);
    return 0;
}
