/* SPDX-License-Identifier: MPL-2.0 */
#include "queue.h"

enum {
    DEVICE_FEATURE_SELECT = 0,
    DEVICE_FEATURE = 4,
    DRIVER_FEATURE_SELECT = 8,
    DRIVER_FEATURE = 12,
    DEVICE_STATUS = 20,
    QUEUE_SELECT = 22,
    QUEUE_SIZE = 24,
    QUEUE_ENABLE = 28,
    QUEUE_NOTIFY_OFF = 30,
    QUEUE_DESC = 32,
    QUEUE_DRIVER = 40,
    QUEUE_DEVICE = 48,
    ACKNOWLEDGE = 1,
    DRIVER = 2,
    DRIVER_OK = 4,
    FEATURES_OK = 8,
    VERSION_1_HIGH = 1,
    GPU_F_EDID = 2,
    VENDOR_CAP = 9,
    COMMON_CFG = 1,
    NOTIFY_CFG = 2,
    DEVICE_CFG = 4
};

static bool capabilities(struct Gpu* gpu)
{
    const struct GpuBus* io = &gpu->io;
    void* context = io->context;

    if (io->config(context, 0, 4) != ((uint32_t)VIRTIO_GPU << 16 | VIRTIO_VENDOR) ||
        !(io->config(context, 6, 2) & 0x10)) {
        return false;
    }

    unsigned pos = io->config(context, 0x34, 1) & 0xfc;
    uint32_t visited[2] = {0};

    while (pos) {
        uint32_t bit = 1UL << ((pos >> 2) & 31);
        if (pos < 0x40 || (visited[pos >> 7] & bit)) {
            return false;
        }
        visited[pos >> 7] |= bit;

        uint32_t header = io->config(context, pos, 4);
        unsigned type = header >> 24;
        bool common = type == COMMON_CFG && !gpu->common;
        bool notify = type == NOTIFY_CFG && !gpu->notify;
        bool device = type == DEVICE_CFG && !gpu->config;

        if ((header & 255) == VENDOR_CAP && (common || notify || device)) {
            unsigned bytes = (header >> 16) & 255;
            if (bytes < (notify ? 20U : 16U) || pos + bytes > 256) {
                return false;
            }

            unsigned bar = io->config(context, pos + 4, 1);
            uint32_t offset = io->config(context, pos + 8, 4);
            uint32_t length = io->config(context, pos + 12, 4);

            if (bar >= 6 || (offset & 3) ||
                length < (common          ? 56U
                                 : notify ? 2U
                                          : 12U) ||
                length - 1 > UINT32_MAX - offset) {
                return false;
            }

            uintptr_t base = io->map(context, bar, offset, length);
            if (!base || (base & 3) || length - 1 > (uintptr_t)-1 - base) {
                return false;
            }

            if (common) {
                gpu->common = base;
            } else if (notify) {
                gpu->notify = base;
                gpu->notify_length = length;
                gpu->notify_multiplier = io->config(context, pos + 16, 4);
            } else {
                gpu->config = base;
            }
        }

        pos = (header >> 8) & 0xfc;
    }

    return gpu->common && gpu->notify && gpu->config;
}

static uint32_t readCommon(struct Gpu* gpu, unsigned offset, unsigned width)
{
    return gpu->io.read(gpu->io.context, gpu->common + offset, width);
}

static void writeCommon(struct Gpu* gpu, unsigned offset, unsigned width, uint32_t value)
{
    gpu->io.write(gpu->io.context, gpu->common + offset, width, value);
}

static void completeDma(struct Gpu* gpu)
{
    if (gpu->queue_pending) {
        gpu->io.finish(gpu->io.context, &gpu->queue);
        gpu->queue_pending = false;
    }

    if (gpu->surface_pending) {
        gpu->io.finish(gpu->io.context, &gpu->surface);
        gpu->surface_pending = false;
    }
}

bool gpuReset(struct Gpu* gpu)
{
    if (!gpu->needs_reset) {
        return true;
    }

    gpu->ready = false;
    writeCommon(gpu, DEVICE_STATUS, 1, 0);

    for (unsigned attempt = 0; attempt < 100000; ++attempt) {
        if (!readCommon(gpu, DEVICE_STATUS, 1)) {
            completeDma(gpu);
            gpu->needs_reset = false;
            gpu->visible = false;
            gpu->attached = false;
            return true;
        }
    }

    return false;
}

static void writeQueueAddress(struct Gpu* gpu, unsigned reg, uint32_t offset)
{
    writeCommon(gpu, reg, 4, gpu->queue.bus + offset);
    writeCommon(gpu, reg + 4, 4, 0);
}

bool gpuStart(struct Gpu* gpu, const struct GpuBus* io, const struct GpuBuffer* queue)
{
    if (!gpu || gpu->needs_reset || !io || !io->config || !io->map || !io->read || !io->write || !io->enableMaster ||
        !io->publish || !io->collect || !io->finish || !queue || !queue->data || !queue->bus ||
        queue->size != GPU_QUEUE_BYTES || ((uintptr_t)queue->data | queue->bus) % GPU_QUEUE_ALIGN ||
        queue->bus > UINT32_MAX - (GPU_QUEUE_BYTES - 1)) {
        return false;
    }

    gpu->io.context = io->context;
    gpu->io.config = io->config;
    gpu->io.map = io->map;
    gpu->io.read = io->read;
    gpu->io.write = io->write;
    gpu->io.enableMaster = io->enableMaster;
    gpu->io.publish = io->publish;
    gpu->io.collect = io->collect;
    gpu->io.finish = io->finish;
    gpu->queue = *queue;
    gpu->common = 0;
    gpu->notify = 0;
    gpu->config = 0;
    gpu->edid_bytes = 0;
    gpu->index = 0;
    gpu->fence = 0;

    if (!capabilities(gpu)) {
        return false;
    }

    gpu->needs_reset = true;
    if (!gpuReset(gpu)) {
        return false;
    }

    gpu->needs_reset = true;
    writeCommon(gpu, DEVICE_STATUS, 1, ACKNOWLEDGE);
    writeCommon(gpu, DEVICE_STATUS, 1, ACKNOWLEDGE | DRIVER);
    writeCommon(gpu, DEVICE_FEATURE_SELECT, 4, 1);

    if (!(readCommon(gpu, DEVICE_FEATURE, 4) & VERSION_1_HIGH)) {
        return false;
    }

    writeCommon(gpu, DEVICE_FEATURE_SELECT, 4, 0);
    uint32_t edid = readCommon(gpu, DEVICE_FEATURE, 4) & GPU_F_EDID;

    writeCommon(gpu, DRIVER_FEATURE_SELECT, 4, 0);
    writeCommon(gpu, DRIVER_FEATURE, 4, edid);
    writeCommon(gpu, DRIVER_FEATURE_SELECT, 4, 1);
    writeCommon(gpu, DRIVER_FEATURE, 4, VERSION_1_HIGH);
    writeCommon(gpu, DEVICE_STATUS, 1, ACKNOWLEDGE | DRIVER | FEATURES_OK);

    if (readCommon(gpu, DEVICE_STATUS, 1) != (ACKNOWLEDGE | DRIVER | FEATURES_OK)) {
        return false;
    }

    // One control command in flight uses a request and a response descriptor.
    writeCommon(gpu, QUEUE_SELECT, 2, 0);
    if (readCommon(gpu, QUEUE_ENABLE, 2) || readCommon(gpu, QUEUE_SIZE, 2) < 2) {
        return false;
    }

    writeCommon(gpu, QUEUE_SIZE, 2, 2);
    if (readCommon(gpu, QUEUE_SIZE, 2) != 2) {
        return false;
    }

    uint32_t index = readCommon(gpu, QUEUE_NOTIFY_OFF, 2);
    if (index && gpu->notify_multiplier > (gpu->notify_length - 2) / index) {
        return false;
    }
    gpu->notify += index * gpu->notify_multiplier;
    if (gpu->notify & 1) {
        return false;
    }

    for (uint32_t i = 0; i < GPU_QUEUE_BYTES; ++i) {
        queue->data[i] = 0;
    }

    // Poll the used ring. The driver also masks PCI INTx before enabling DMA.
    store16(queue->data + GPU_CTRL_AVAIL, 1);
    if (!io->publish(io->context, queue)) {
        return false;
    }

    // No queue is active yet. Complete the initial cache flush before enabling it.
    io->finish(io->context, queue);

    writeQueueAddress(gpu, QUEUE_DESC, GPU_CTRL_DESC);
    writeQueueAddress(gpu, QUEUE_DRIVER, GPU_CTRL_AVAIL);
    writeQueueAddress(gpu, QUEUE_DEVICE, GPU_CTRL_USED);
    writeCommon(gpu, QUEUE_ENABLE, 2, 1);

    if (!readCommon(gpu, QUEUE_ENABLE, 2) || !io->enableMaster(io->context)) {
        return false;
    }

    writeCommon(gpu, DEVICE_STATUS, 1, ACKNOWLEDGE | DRIVER | FEATURES_OK | DRIVER_OK);
    gpu->ready = true;
    gpu->ready = gpuQueryDisplay(gpu, edid != 0);
    return gpu->ready;
}

uint8_t* gpuRequest(struct Gpu* gpu, uint32_t command)
{
    uint8_t* request = gpu->queue.data + GPU_CTRL_REQUEST;

    for (unsigned i = 0; i < GPU_CTRL_RESPONSE - GPU_CTRL_REQUEST; i += 4) {
        store32(request + i, 0);
    }

    store32(request, command);
    store32(request + 4, 1); // VIRTIO_GPU_FLAG_FENCE
    store32(request + 8, ++gpu->fence);
    return request;
}

static void descriptor(uint8_t* desc, uint32_t address, uint32_t length, uint16_t flags, uint16_t next)
{
    store32(desc, address);
    store32(desc + 4, 0);
    store32(desc + 8, length);
    store16(desc + 12, flags);
    store16(desc + 14, next);
}

static void orderDma(void)
{
#ifdef __amigaos4__
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#else
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
#endif
}

const uint8_t* gpuSubmit(struct Gpu* gpu, uint32_t length, uint32_t response_type, uint32_t response_length)
{
    if (!gpu->ready || length > GPU_CTRL_RESPONSE - GPU_CTRL_REQUEST || response_length < GPU_HEADER_BYTES ||
        response_length > GPU_QUEUE_BYTES - GPU_CTRL_RESPONSE) {
        return NULL;
    }

    if (readCommon(gpu, DEVICE_STATUS, 1) & 0xc0) {
        gpu->ready = false;
        return NULL;
    }

    const struct GpuBuffer* queue = &gpu->queue;
    uint8_t* desc = queue->data + GPU_CTRL_DESC;
    uint8_t* avail = queue->data + GPU_CTRL_AVAIL;
    uint8_t* used = queue->data + GPU_CTRL_USED;
    uint8_t* response = queue->data + GPU_CTRL_RESPONSE;
    unsigned slot = gpu->index & 1;

    descriptor(desc, queue->bus + GPU_CTRL_REQUEST, length, 1, 1);
    descriptor(desc + 16, queue->bus + GPU_CTRL_RESPONSE, response_length, 2, 0);
    store32(response, 0);
    store16(avail + 4 + 2 * slot, 0);
    orderDma();
    store16(avail + 2, ++gpu->index);

    // Timeouts and malformed completions poison the queue. Do not reuse a
    // descriptor or release any DMA memory until a device reset completes.
    gpu->ready = false;
    if (!gpu->io.publish(gpu->io.context, queue)) {
        return NULL;
    }

    gpu->queue_pending = true;
    gpu->io.write(gpu->io.context, gpu->notify, 2, 0);

    const struct GpuBuffer ring = {used, queue->bus + GPU_CTRL_USED, GPU_QUEUE_ALIGN};
    const struct GpuBuffer reply = {response, queue->bus + GPU_CTRL_RESPONSE, GPU_QUEUE_BYTES - GPU_CTRL_RESPONSE};

    for (unsigned i = 0; i < 1000000; ++i) {
        if (!gpu->io.collect(gpu->io.context, &ring)) {
            return NULL;
        }

        // Use the same observation to decide both completion and whether
        // to refresh the response. The device can advance at any time.
        uint16_t index = load16(used + 2);
        if (index == (uint16_t)(gpu->index - 1)) {
            continue;
        }

        orderDma();
        if (index != gpu->index || load32(used + 4 + 8 * slot) != 0 || load32(used + 8 + 8 * slot) != response_length) {
            return NULL;
        }

        if (!gpu->io.collect(gpu->io.context, &reply) || load32(response) != response_type ||
            !(load32(response + 4) & 1) || load32(response + 8) != gpu->fence || load32(response + 12)) {
            return NULL;
        }

        completeDma(gpu);
        gpu->ready = true;
        return response;
    }

    return NULL;
}
