/* SPDX-License-Identifier: MPL-2.0 */
#include "queue.h"

enum {
    GET_DISPLAY_INFO = 0x100,
    RESOURCE_CREATE_2D = 0x101,
    RESOURCE_UNREF = 0x102,
    SET_SCANOUT = 0x103,
    RESOURCE_FLUSH = 0x104,
    TRANSFER_TO_HOST_2D = 0x105,
    RESOURCE_ATTACH_BACKING = 0x106,
    GET_EDID = 0x10a,
    OK_NODATA = 0x1100,
    OK_DISPLAY_INFO = 0x1101,
    OK_EDID = 0x1104,
    FORMAT_BGRX = 2,
    FRAMEBUFFER = 1,
    MAX_SCANOUTS = 16
};

static bool validEdid(const uint8_t* data, uint32_t size)
{
    if (size < 128 || size > GPU_EDID_BYTES || size < 128U * (1U + data[126]) || load32(data) != 0xffffff00 ||
        load32(data + 4) != 0x00ffffff) {
        return false;
    }

    for (unsigned block = 0; block <= data[126]; ++block) {
        uint8_t sum = 0;
        for (unsigned i = 0; i < 128; ++i) {
            sum += data[block * 128 + i];
        }

        if (sum) {
            return false;
        }
    }

    return true;
}

bool gpuQueryDisplay(struct Gpu* gpu, bool has_edid)
{
    unsigned count = gpu->io.read(gpu->io.context, gpu->config + 8, 4);
    if (!count || count > MAX_SCANOUTS) {
        return false;
    }

    gpuRequest(gpu, GET_DISPLAY_INFO);
    const uint8_t* response = gpuSubmit(gpu, GPU_HEADER_BYTES, OK_DISPLAY_INFO, GPU_HEADER_BYTES + MAX_SCANOUTS * 24);
    if (!response) {
        return false;
    }

    for (unsigned i = 0; i < count; ++i) {
        const uint8_t* display = response + GPU_HEADER_BYTES + i * 24;
        if (!load32(display + 16) || !load32(display + 8) || !load32(display + 12)) {
            continue;
        }

        gpu->width = load32(display + 8);
        gpu->height = load32(display + 12);
        gpu->scanout = i;
        if (has_edid) {
            uint8_t* request = gpuRequest(gpu, GET_EDID);
            store32(request + 24, i);
            response = gpuSubmit(gpu, 32, OK_EDID, 32 + GPU_EDID_BYTES);
            if (!response) {
                return false;
            }

            if (validEdid(response + 32, load32(response + 24))) {
                gpu->edid_bytes = 128U * (1U + response[32 + 126]);
                for (unsigned j = 0; j < gpu->edid_bytes; ++j) {
                    gpu->edid[j] = response[32 + j];
                }
            }
        }

        return true;
    }

    return false;
}

static bool execute(struct Gpu* gpu, uint32_t size)
{
    return gpuSubmit(gpu, size, OK_NODATA, GPU_HEADER_BYTES) != NULL;
}

static bool attach(struct Gpu* gpu, const struct GpuBuffer* surface, uint32_t pitch)
{
    uint8_t* request = gpuRequest(gpu, RESOURCE_CREATE_2D);
    store32(request + 24, FRAMEBUFFER);
    store32(request + 28, FORMAT_BGRX);
    store32(request + 32, pitch / 4);
    store32(request + 36, gpu->height);

    if (!execute(gpu, 40)) {
        return false;
    }

    request = gpuRequest(gpu, RESOURCE_ATTACH_BACKING);
    store32(request + 24, FRAMEBUFFER);
    store32(request + 28, 1);
    store32(request + 32, surface->bus);
    store32(request + 40, surface->size);

    if (!execute(gpu, 48)) {
        return false;
    }

    gpu->surface = *surface;
    gpu->stride = pitch;
    gpu->attached = true;
    return true;
}

static void rectangle(struct Gpu* gpu, uint8_t* request)
{
    store32(request + 24, gpu->x);
    store32(request + 32, gpu->width);
    store32(request + 36, gpu->height);
}

bool gpuBlank(struct Gpu* gpu)
{
    if (!gpu->ready) {
        return false;
    }

    if (gpu->visible) {
        uint8_t* request = gpuRequest(gpu, SET_SCANOUT);
        store32(request + 40, gpu->scanout);

        if (!execute(gpu, 48)) {
            return false;
        }
        gpu->visible = false;
    }

    return true;
}

bool gpuShow(struct Gpu* gpu, const struct GpuBuffer* pixels, uint32_t pitch, uint32_t x, uint32_t y)
{
    if (!gpu->ready || !pixels || !pixels->data || !pixels->bus || !pixels->size ||
        pixels->size - 1 > UINT32_MAX - pixels->bus || !pitch || (pitch & 3) || x > pitch / 4 ||
        gpu->width > pitch / 4 - x || y > pixels->size / pitch || gpu->height > pixels->size / pitch - y) {
        return false;
    }

    uint32_t start = y * pitch;
    struct GpuBuffer surface = {pixels->data + start, pixels->bus + start, pitch * gpu->height};

    // Back the resource with the P96 bitmap directly. Reuse it for refreshes.
    if (gpu->attached && (gpu->surface.bus != surface.bus || gpu->stride != pitch)) {
        if (!gpuBlank(gpu)) {
            return false;
        }

        uint8_t* request = gpuRequest(gpu, RESOURCE_UNREF);
        store32(request + 24, FRAMEBUFFER);
        if (!execute(gpu, 32)) {
            return false;
        }
        gpu->attached = false;
    }

    if (!gpu->attached && !attach(gpu, &surface, pitch)) {
        return false;
    }

    if (!gpu->io.publish(gpu->io.context, &surface)) {
        return false;
    }

    gpu->surface_pending = true;

    bool pan = !gpu->visible || gpu->x != x;
    gpu->x = x;
    uint8_t* request = gpuRequest(gpu, TRANSFER_TO_HOST_2D);
    rectangle(gpu, request);
    store32(request + 40, 4 * x);
    store32(request + 48, FRAMEBUFFER);

    if (!execute(gpu, 56)) {
        return false;
    }

    if (pan) {
        request = gpuRequest(gpu, SET_SCANOUT);
        rectangle(gpu, request);
        store32(request + 40, gpu->scanout);
        store32(request + 44, FRAMEBUFFER);

        if (!execute(gpu, 48)) {
            return false;
        }
        gpu->visible = true;
    }

    request = gpuRequest(gpu, RESOURCE_FLUSH);
    rectangle(gpu, request);
    store32(request + 40, FRAMEBUFFER);
    return execute(gpu, 48);
}

// Picasso96 needs a pixel clock and blanking geometry. Use only a progressive
// detailed timing for the scanout dimensions reported by the host.
bool gpuTiming(const struct Gpu* gpu, struct GpuTiming* timing)
{
    if (gpu->edid_bytes < 128) {
        return false;
    }

    for (unsigned i = 54; i < 126; i += 18) {
        const uint8_t* d = gpu->edid + i;
        unsigned clock = d[0] | ((unsigned)d[1] << 8);
        unsigned width = d[2] | ((unsigned)(d[4] & 0xf0) << 4);
        unsigned height = d[5] | ((unsigned)(d[7] & 0xf0) << 4);
        if (!clock || (d[17] & 0x98) != 0x18 || width != gpu->width || height != gpu->height) {
            continue;
        }

        unsigned hblank = d[3] | ((unsigned)(d[4] & 15) << 8);
        unsigned vblank = d[6] | ((unsigned)(d[7] & 15) << 8);
        unsigned hfront = d[8] | ((unsigned)(d[11] & 0xc0) << 2);
        unsigned hsync = d[9] | ((unsigned)(d[11] & 0x30) << 4);
        unsigned vfront = (d[10] >> 4) | ((unsigned)(d[11] & 12) << 2);
        unsigned vsync = (d[10] & 15) | ((unsigned)(d[11] & 3) << 4);

        if (!hsync || !vsync || hfront + hsync > hblank || vfront + vsync > vblank) {
            continue;
        }

        timing->clock_hz = clock * 10000UL;
        timing->htotal = width + hblank;
        timing->vtotal = height + vblank;
        timing->hfront = hfront;
        timing->vfront = vfront;
        timing->hsync = hsync;
        timing->vsync = vsync;
        timing->positive_h = !!(d[17] & 2);
        timing->positive_v = !!(d[17] & 4);
        return true;
    }

    return false;
}
