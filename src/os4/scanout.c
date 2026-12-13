/* SPDX-License-Identifier: MPL-2.0 */
#include "os4/scanout.h"

#include <devices/timer.h>
#include <dos/dos.h>
#include <interfaces/exec.h>
#include <interfaces/timer.h>

// The worker is the sole producer on the control queue. A mode change can
// wake it during a timed refresh, even if the current screen is blanked.
static bool waitRefresh(struct ExecIFace* exec, struct TimeRequest* timer, ULONG interval)
{
    struct IORequest* request = &timer->Request;
    ULONG reply = 1UL << request->io_Message.mn_ReplyPort->mp_SigBit;

    timer->Time.Seconds = interval / 1000000;
    timer->Time.Microseconds = interval % 1000000;
    request->io_Command = TR_ADDREQUEST;
    exec->SendIO(request);

    // A reply signal can be stale when the previous transfer was aborted.
    while (!exec->CheckIO(request)) {
        if (exec->Wait(reply | SIGBREAKF_CTRL_E) & SIGBREAKF_CTRL_E) {
            exec->AbortIO(request);
            break;
        }
    }

    BYTE error = exec->WaitIO(request);
    return !error || error == IOERR_ABORTED;
}

static bool present(struct VirtioPci* card, const struct VirtioView* view, const ULONG* palette)
{
    struct Gpu* gpu = &card->gpu;
    if (!view->indexed) {
        return gpuShow(gpu, &view->bitmap, view->pitch, view->x, view->y);
    }

    // VirtIO GPU has no palette. Expand only the visible rectangle, using
    // one snapshot of the palette for the whole frame.
    ULONG* target = (ULONG*)card->expanded.data;
    for (unsigned y = 0; y < gpu->height; ++y) {
        const UBYTE* row = view->bitmap.data + (view->y + y) * view->pitch + view->x;
        for (unsigned x = 0; x < gpu->width; ++x) {
            *target++ = palette[row[x]];
        }
    }

    return gpuShow(gpu, &card->expanded, gpu->width * 4, 0, 0);
}

static void refresh(struct VirtioScanout* display, struct TimeRequest* timer)
{
    struct VirtioPci* card = display->card;
    struct ExecIFace* exec = card->dma.exec;
    const struct GpuTiming* timing = &card->timing;
    ULONG interval = (uint64_t)timing->htotal * timing->vtotal * 1000000 / timing->clock_hz;

    ULONG palette[256];
    for (;;) {
        exec->Forbid();
        struct VirtioView view = display->view;
        bool visible = display->selected && display->enabled && view.bitmap.data;
        if (visible && view.indexed) {
            for (unsigned i = 0; i < 256; ++i) {
                palette[i] = display->palette[i];
            }
        }
        exec->Permit();

        if (!visible) {
            if (!gpuBlank(&card->gpu)) {
                break;
            }
            exec->Wait(SIGBREAKF_CTRL_E);
        } else if (!present(card, &view, palette) || !waitRefresh(exec, timer, interval)) {
            break;
        }
    }

    // Stop callbacks signalling this task before giving up queue ownership.
    exec->Forbid();
    display->worker = NULL;
    display->timer = NULL;
    exec->Permit();
    gpuReset(&card->gpu);
}

static void displayTask(struct VirtioScanout* display)
{
    struct ExecIFace* exec = display->card->dma.exec;
    struct Task* creator = display->creator;
    ULONG ready = display->ready_signal;
    struct MsgPort* port = exec->AllocSysObject(ASOT_PORT, NULL);
    const struct TagItem tags[] = {
        {ASOIOR_Size, sizeof(struct TimeRequest)}, {ASOIOR_ReplyPort, (ULONG)port}, {TAG_DONE, 0}};

    struct TimeRequest* timer = port ? exec->AllocSysObject(ASOT_IOREQUEST, tags) : NULL;
    bool opened = timer && !exec->OpenDevice(TIMERNAME, UNIT_MICROHZ, &timer->Request, 0);
    struct TimerIFace* clock = NULL;
    if (opened) {
        struct Library* device = (struct Library*)timer->Request.io_Device;
        clock = (struct TimerIFace*)exec->GetInterface(device, "main", 1, NULL);
    }

    struct EClockVal start;
    ULONG frequency = clock ? clock->ReadEClock(&start) : 0;
    if (frequency) {
        const struct GpuTiming* timing = &display->card->timing;
        uint64_t ticks = (uint64_t)frequency * timing->htotal * timing->vtotal;
        display->refresh_ticks = (ticks + timing->clock_hz - 1) / timing->clock_hz;
        display->timer = clock;
        display->worker = exec->FindTask(NULL);
        exec->Signal(creator, ready);
        refresh(display, timer);
    }

    if (clock) {
        exec->DropInterface((struct Interface*)clock);
    }
    if (opened) {
        exec->CloseDevice(&timer->Request);
    }

    if (timer) {
        exec->FreeSysObject(ASOT_IOREQUEST, timer);
    }
    if (port) {
        exec->FreeSysObject(ASOT_PORT, port);
    }
    if (!frequency) {
        exec->Signal(creator, ready);
    }
}

bool startVirtioScanout(struct VirtioScanout* display, struct VirtioPci* card)
{
    if (display->worker || !card->gpu.ready || !card->timing.clock_hz) {
        return false;
    }

    struct ExecIFace* exec = card->dma.exec;
    BYTE signal = exec->AllocSignal(-1);
    if (signal < 0) {
        return false;
    }

    display->card = card;
    display->enabled = true;
    display->creator = exec->FindTask(NULL);
    display->ready_signal = 1UL << signal;
    exec->SetSignal(0, display->ready_signal);

    const struct TagItem tags[] = {{AT_Param1, (ULONG)display}, {TAG_DONE, 0}};
    // Match the 68k worker. Periodic transfers must share CPU time with
    // the applications producing the bitmap, even when refresh falls behind.
    if (exec->CreateTask("VirtIO scanout", 0, displayTask, 16384, tags)) {
        exec->Wait(display->ready_signal);
    }

    exec->FreeSignal(signal);
    display->creator = NULL;
    return display->worker != NULL;
}

static void notify(struct VirtioScanout* display)
{
    if (display->worker) {
        display->card->dma.exec->Signal(display->worker, SIGBREAKF_CTRL_E);
    }
}

void selectVirtioScanout(struct VirtioScanout* display, bool selected)
{
    struct ExecIFace* exec = display->card->dma.exec;
    exec->Forbid();
    display->selected = selected;
    notify(display);
    exec->Permit();
}

void enableVirtioScanout(struct VirtioScanout* display, bool enabled)
{
    struct ExecIFace* exec = display->card->dma.exec;
    exec->Forbid();
    display->enabled = enabled;
    notify(display);
    exec->Permit();
}

void panVirtioScanout(struct VirtioScanout* display, const struct VirtioView* view)
{
    struct ExecIFace* exec = display->card->dma.exec;
    exec->Forbid();
    display->view = *view;
    notify(display);
    exec->Permit();
}
