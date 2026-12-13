/* SPDX-License-Identifier: MPL-2.0 */
#include "os4/mode.h"

enum { PUBLIC_MODE = 2, POSITIVE_H = 8, POSITIVE_V = 16 };

static void setTiming(struct ModeInfo* mode, const struct Gpu* gpu, const struct GpuTiming* timing, UBYTE depth)
{
    mode->Width = gpu->width;
    mode->Height = gpu->height;
    mode->Depth = depth;
    mode->Flags = (timing->positive_h ? POSITIVE_H : 0) | (timing->positive_v ? POSITIVE_V : 0);
    mode->HorTotal = timing->htotal;
    mode->HorSyncStart = timing->hfront;
    mode->HorSyncSize = timing->hsync;
    mode->VerTotal = timing->vtotal;
    mode->VerSyncStart = timing->vfront;
    mode->VerSyncSize = timing->vsync;
    mode->PixelClock = timing->clock_hz;
}

bool buildVirtioMode(const struct Gpu* gpu, struct BoardInfo* board, unsigned unit, ULONG id,
    struct LibResolution* resolution, struct ModeInfo* mode, struct ModeInfo* indexed)
{
    struct GpuTiming timing;
    if (!gpu || !board || !resolution || !mode || !gpu->width || !gpu->height || unit > 9 ||
        id == UINT32_MAX || !gpuTiming(gpu, &timing)) {
        return false;
    }

    setTiming(mode, gpu, &timing, 32);
    if (indexed) {
        setTiming(indexed, gpu, &timing, 8);
    }

    // The six-byte P96 prefix immediately precedes the board name.
    static const char name[] = "P96-0:VirtIO";
    for (unsigned i = 0; i < sizeof(resolution->P96ID); ++i) {
        resolution->P96ID[i] = name[i];
    }
    resolution->P96ID[4] = '0' + unit;
    for (unsigned i = 0; i < sizeof(name) - sizeof(resolution->P96ID); ++i) {
        resolution->Name[i] = name[sizeof(resolution->P96ID) + i];
    }
    resolution->Node.ln_Name = (STRPTR)resolution->P96ID;
    resolution->DisplayID = id;
    resolution->Width = mode->Width;
    resolution->Height = mode->Height;
    resolution->Flags = PUBLIC_MODE;
    resolution->Modes[CHUNKY] = indexed;
    resolution->Modes[TRUE_ALPHA] = mode;
    resolution->BoardInfo = board;
    return true;
}

UWORD virtioPitch(UWORD width, RGBFTYPE format)
{
    if (format == RGBFB_CLUT) {
        return width;
    }

    return format == RGBFB_B8G8R8A8 && width <= UINT16_MAX / 4 ? width * 4 : 0;
}

bool buildVirtioView(const struct VirtioPci* card, UBYTE* memory, UWORD width, WORD x, WORD y, RGBFTYPE format,
    struct VirtioView* view)
{
    const struct GpuBuffer* allocation = &card->memory;
    ULONG pitch = virtioPitch(width, format);
    ULONG offset = (ULONG)memory - (ULONG)allocation->data;

    // Unlike the 68k callback, the OS4 SetPanning method has no bitmap
    // height. Bound the complete scanout against the claimed DMA range.
    bool indexed = format == RGBFB_CLUT;
    if (!pitch || !allocation->data || !memory || offset >= allocation->size ||
        (indexed ? !card->expanded.data : (offset & 3)) || x < 0 || y < 0 ||
        (ULONG)x + card->gpu.width > width || (ULONG)y + card->gpu.height > (allocation->size - offset) / pitch) {
        return false;
    }

    view->bitmap.data = memory;
    view->bitmap.bus = allocation->bus + offset;
    view->bitmap.size = allocation->size - offset;
    view->pitch = pitch;
    view->x = x;
    view->y = y;
    view->indexed = indexed;
    return true;
}
