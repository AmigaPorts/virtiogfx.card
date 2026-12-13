/* SPDX-License-Identifier: MPL-2.0 */
#include "os4/dma.h"
#include "queue.h"

#include <exec/execbase.h>
#include <interfaces/exec.h>
#include <stdlib.h>

static uint8_t bytes[GPU_QUEUE_BYTES] __attribute__((aligned(GPU_QUEUE_ALIGN)));
static uint8_t pixels[256] __attribute__((aligned(GPU_QUEUE_ALIGN)));
static unsigned active, polls, responses;
static bool reject;
static bool late;

static ULONG start(struct ExecIFace* self, CONST_APTR data, ULONG size, ULONG flags)
{
    (void)self;
    unsigned slot = data == bytes ? 1 : 2;

    if ((active & slot) || (slot == 1 && (size != sizeof(bytes) || flags)) ||
        (slot == 2 && (data != pixels || size != sizeof(pixels) || flags != DMAF_ReadFromRAM))) {
        abort();
    }

    if (reject) {
        return 0;
    }

    active |= slot;
    return 1;
}

static void finish(struct ExecIFace* self, CONST_APTR data, ULONG size, ULONG flags)
{
    (void)self;
    unsigned slot = data == bytes ? 1 : 2;

    if (!(active & slot) || (slot == 1 && (size != sizeof(bytes) || flags)) ||
        (slot == 2 && (data != pixels || size != sizeof(pixels) || flags != DMAF_NoModify))) {
        abort();
    }

    active &= ~slot;
}

static void invalidate(struct ExecIFace* self, APTR data, ULONG size, ULONG flags)
{
    (void)self;
    if (!(active & 1) || flags != CACRF_InvalidateD) {
        abort();
    }

    if (data == bytes + GPU_CTRL_USED && size == GPU_QUEUE_ALIGN) {
        ++polls;
        if (!late && polls == 2) {
            store16(bytes + GPU_CTRL_USED + 2, 0);
        }
    } else if (data == bytes + GPU_CTRL_RESPONSE && size == GPU_QUEUE_BYTES - GPU_CTRL_RESPONSE &&
               load16(bytes + GPU_CTRL_USED + 2) == 0) {
        uint8_t* response = data;
        store32(response, 0x1100);
        store32(response + 4, 1);
        store32(response + 8, 1);
        ++responses;
    } else {
        abort();
    }
}

static bool collect(void* context, const struct GpuBuffer* memory)
{
    if (!collectGpuDma(context, memory)) {
        return false;
    }

    // The device can advance the used index after the cache operation
    // returns. The response is still stale until its own invalidation.
    if (late && polls == 1 && !responses) {
        store16(bytes + GPU_CTRL_USED + 2, 0);
    }

    return true;
}

static uint32_t readStatus(void* context, uintptr_t address, unsigned width)
{
    (void)context;
    (void)address;
    (void)width;
    return 0;
}

static void notify(void* context, uintptr_t address, unsigned width, uint32_t value)
{
    (void)context;
    (void)address;
    (void)width;
    (void)value;
    store32(bytes + GPU_CTRL_USED + 16, GPU_HEADER_BYTES);
}

static bool submit(struct GpuDma* dma, bool late_completion)
{
    struct Gpu* gpu = dma->gpu;
    gpu->io.context = dma;
    gpu->io.read = readStatus;
    gpu->io.write = notify;
    gpu->io.publish = publishGpuDma;
    gpu->io.collect = collect;
    gpu->io.finish = finishGpuDma;
    gpu->ready = true;
    gpu->index = UINT16_MAX;
    gpu->fence = 0;
    store16(bytes + GPU_CTRL_USED + 2, UINT16_MAX);

    late = late_completion;
    polls = responses = 0;
    gpuRequest(gpu, 0x104);
    return gpuSubmit(gpu, GPU_HEADER_BYTES, 0x1100, GPU_HEADER_BYTES) && !active && responses == 1 &&
        polls == (late ? 1U : 2U);
}

int main(void)
{
    static struct ExecIFace exec = {.StartDMA = start, .EndDMA = finish, .CacheClearE = invalidate};
    struct Gpu gpu = {.queue = {bytes, 0, sizeof(bytes)}};
    struct GpuDma dma = {&exec, &gpu};
    struct GpuBuffer frame = {pixels, 0, sizeof(pixels)};

    reject = true;
    if (publishGpuDma(&dma, &gpu.queue) || publishGpuDma(&dma, &frame) || active) {
        return 1;
    }

    reject = false;
    if (!publishGpuDma(&dma, &frame) || !publishGpuDma(&dma, &gpu.queue) || active != 3) {
        return 2;
    }

    finishGpuDma(&dma, &gpu.queue);
    finishGpuDma(&dma, &frame);
    if (active || !submit(&dma, false)) {
        return 3;
    }

    return submit(&dma, true) ? 0 : 4;
}
