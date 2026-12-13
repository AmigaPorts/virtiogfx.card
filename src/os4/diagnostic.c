/* SPDX-License-Identifier: MPL-2.0 */
#include "os4/pci.h"
#include "queue.h"

#include <dos/dos.h>
#include <exec/exec.h>
#include <interfaces/exec.h>

static struct VirtioPci board;

// A pre-DOS boot may have no console. Keep the final state and EDID in
// the diagnostic Resident so the boot can be inspected with a debugger.
static volatile struct {
    char signature[16];
    uint32_t step;
    uint32_t stage;
    uint32_t common;
    uint32_t queue;
    uint32_t fence;
    uint32_t width;
    uint32_t height;
    uint32_t framebuffer;
    uint32_t edid_bytes;
    uint8_t edid[GPU_EDID_BYTES];
} report = {.signature = "VirtIOGPU.OS4"};

enum { OPENING = 1, OPEN_FAILED, DRAWING, SHOWING, SHOW_FAILED, DISPLAYED };

static void drawBars(struct VirtioPci* card)
{
    static const uint32_t colors[] = {0x000000, 0x0000ff, 0x00ff00, 0x00ffff, 0xff0000, 0xff00ff, 0xffff00, 0xffffff};
    uint8_t* output = card->memory.data;
    const uint32_t width = card->gpu.width;

    for (uint32_t y = 0; y < card->gpu.height; ++y) {
        for (unsigned i = 0; i < 8; ++i) {
            for (unsigned x = width * i / 8; x < width * (i + 1) / 8; ++x) {
                store32(output, colors[i]);
                output += 4;
            }
        }
    }
}

static APTR init(APTR unused, BPTR seglist, struct ExecBase* sys)
{
    (void)unused;
    (void)seglist;
    struct ExecIFace* exec = (struct ExecIFace*)sys->MainInterface;

    report.step = OPENING;
    bool opened = openVirtioGpu(&board, exec);
    report.stage = board.stage;
    report.common = board.gpu.common;
    report.queue = board.gpu.queue.bus;
    report.fence = board.gpu.fence;
    report.width = board.gpu.width;
    report.height = board.gpu.height;
    report.framebuffer = board.memory.bus;
    report.edid_bytes = board.gpu.edid_bytes;
    for (unsigned i = 0; i < board.gpu.edid_bytes; ++i) {
        report.edid[i] = board.gpu.edid[i];
    }

    if (!opened) {
        report.step = OPEN_FAILED;
        return NULL;
    }

    report.step = DRAWING;
    drawBars(&board);
    report.step = SHOWING;
    bool visible = gpuShow(&board.gpu, &board.memory, 4 * board.gpu.width, 0, 0);
    report.fence = board.gpu.fence;
    if (!visible) {
        report.step = SHOW_FAILED;
        closeVirtioGpu(&board);
        return NULL;
    }

    // Keep ownership and the scanout backing store for this diagnostic boot.
    report.step = DISPLAYED;
    return &board;
}

const struct Resident virtioGpuTest __attribute__((used)) = {RTC_MATCHWORD, (struct Resident*)&virtioGpuTest,
    (APTR)(&virtioGpuTest + 1), RTF_NATIVE | RTF_COLDSTART, 1, NT_UNKNOWN, 90, (STRPTR) "VirtioGpuTest",
    (STRPTR) "VirtioGpuTest 1.0", (APTR)init};
