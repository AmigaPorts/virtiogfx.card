/* SPDX-License-Identifier: MPL-2.0 */
// Resident and mode registration follow the AmigaPorts P96 template and
// intelgfx.card. The virtual display has no programmable pixel clock or DAC.
#include "hardware.h"

#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/var.h>
#include <exec/memory.h>
#include <exec/resident.h>
#include <graphics/displayinfo.h>
#include <graphics/gfxbase.h>
#include <boardinfo.h>

#define __NOLIBBASE__
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/pcie.h>
#include <proto/timer.h>

LONG __attribute__((used, section(".text.entry"))) doNotExecute(void)
{
    return -1;
}

struct VirtioBase {
    struct CardBase card;
    struct VirtioCard* instance;
};

extern const char rom_end;
static const char card_name[] = LIBRARY_NAME;
static const char board_name[] = GPU_NAME;
static const char version_string[] = VERSION_STRING;
static const ULONG init_table[];

const struct Resident cardResident
    __attribute__((used, aligned(2))) = {RTC_MATCHWORD, (struct Resident*)&cardResident, (APTR)&rom_end, RTF_AUTOINIT,
        LIBRARY_VERSION, NT_LIBRARY, 0, (APTR)card_name, (APTR)version_string, (APTR)init_table};

static APTR initLib(struct VirtioBase* base asm("d0"), BPTR seglist asm("a0"), struct ExecBase* SysBase asm("a6"))
{
    base->card.LibBase.lib_Revision = LIBRARY_REVISION;
    base->card.ExecBase = SysBase;
    base->card.SegList = (APTR)seglist;
    base->card.Name = (APTR)board_name;
    return base;
}

static APTR openLib(ULONG version asm("d0"), struct VirtioBase* base asm("a6"))
{
    (void)version;
    ++base->card.LibBase.lib_OpenCnt;
    base->card.LibBase.lib_Flags &= ~LIBF_DELEXP;
    return base;
}

static BPTR expungeLib(struct VirtioBase* base asm("a6"))
{
    struct ExecBase* SysBase = base->card.ExecBase;

    base->card.LibBase.lib_Flags |= LIBF_DELEXP;
    if (base->card.LibBase.lib_OpenCnt) {
        return 0;
    }

    struct VirtioCard* card = base->instance;
    if (card) {
        // P96 retains active callbacks and the framebuffer beyond CloseLibrary.
        if (card->ready || !closeHardware(card)) {
            return 0;
        }
        CloseLibrary(card->pci);
        FreeMem(card, sizeof(*card));
    }

    BPTR seglist = (BPTR)base->card.SegList;
    ULONG negative = base->card.LibBase.lib_NegSize;
    Remove(&base->card.LibBase.lib_Node);
    FreeMem((UBYTE*)base - negative, negative + base->card.LibBase.lib_PosSize);
    return seglist;
}

static BPTR closeLib(struct VirtioBase* base asm("a6"))
{
    if (base->card.LibBase.lib_OpenCnt) {
        --base->card.LibBase.lib_OpenCnt;
    }
    return base->card.LibBase.lib_Flags & LIBF_DELEXP ? expungeLib(base) : 0;
}

static ULONG reserved(void)
{
    return 0;
}

static BOOL findCard(struct BoardInfo* board asm("a0"), char** tooltypes asm("a1"), struct VirtioBase* base asm("a6"))
{
    (void)tooltypes;
    struct ExecBase* SysBase = base->card.ExecBase;

    if (!board || base->instance) {
        return FALSE;
    }

    struct Library* PCIEBase = OpenLibrary("pcie.library", 2);
    if (!PCIEBase) {
        PCIEBase = OpenLibrary("bcmpcie.library", 2);
    }

    if (!PCIEBase) {
        return FALSE;
    }

    struct VirtioCard* card = AllocMem(sizeof(*card), MEMF_PUBLIC | MEMF_CLEAR);
    if (card) {
        struct pci_dev* device = NULL;
        card->exec = SysBase;

        while ((device = pci_find_device(VIRTIO_VENDOR, VIRTIO_GPU, device))) {
            if (openHardware(card, PCIEBase, device)) {
                base->instance = card;
                card->board = board;
                board->MemoryBase = card->memory.data;
                board->MemorySize = card->memory.size;
                board->MemorySpaceBase = board->MemoryBase;
                board->MemorySpaceSize = board->MemorySize;
                return TRUE;
            }

            if (card->device) {
                // A failed reset retains DMA ownership. Retry on expunge.
                base->instance = card;
                return FALSE;
            }
        }
        FreeMem(card, sizeof(*card));
    }
    CloseLibrary(PCIEBase);
    return FALSE;
}

static void refresh(struct VirtioCard* card)
{
    struct ExecBase* SysBase = card->exec;
    Forbid();
    BOOL visible = card->selected && card->enabled && card->panned;
    ULONG offset = card->offset;
    ULONG pitch = card->pitch;
    UWORD x = card->x, y = card->y;
    Permit();

    if (visible) {
        struct GpuBuffer bitmap = {card->memory.data + offset, card->memory.bus + offset, card->memory.size - offset};
        gpuShow(&card->gpu, &bitmap, pitch, x, y);
    } else {
        gpuBlank(&card->gpu);
    }
}

// CPU writes to P96 bitmaps do not notify a VirtIO device. A dedicated task
// publishes the active bitmap at the refresh cadence reported by the host.
static void displayTask(void)
{
    struct ExecBase* SysBase = *(struct ExecBase**)4;
    struct VirtioCard* card = FindTask(NULL)->tc_UserData;
    struct MsgPort* port = CreateMsgPort();
    struct timerequest* timer = port ? (struct timerequest*)CreateIORequest(port, sizeof(*timer)) : NULL;
    if (timer && !OpenDevice(TIMERNAME, UNIT_MICROHZ, &timer->tr_node, 0)) {
        const struct GpuTiming* mode = &card->timing;
        ULONG interval = ((uint64_t)mode->htotal * mode->vtotal * 1000000) / mode->clock_hz;
        struct Device* TimerBase = timer->tr_node.io_Device;
        struct EClockVal clock;
        ULONG frequency = ReadEClock(&clock);

        card->timer = TimerBase;
        card->refresh_ticks = ((uint64_t)frequency * interval + 999999) / 1000000;
        card->ready = TRUE;
        Signal(card->creator, card->signal);

        while (card->gpu.ready) {
            if (!card->selected || !card->enabled || !card->panned) {
                gpuBlank(&card->gpu);
                Wait(SIGBREAKF_CTRL_E);
            } else {
                timer->tr_node.io_Command = TR_ADDREQUEST;
                timer->tr_time.tv_secs = 0;
                timer->tr_time.tv_micro = interval;
                SendIO(&timer->tr_node);
                Wait(SIGBREAKF_CTRL_E | (1UL << port->mp_SigBit));

                if (!CheckIO(&timer->tr_node)) {
                    AbortIO(&timer->tr_node);
                }
                WaitIO(&timer->tr_node);
            }
            refresh(card);
        }
        // An unconfirmed reset retains ownership and every DMA allocation.
        gpuReset(&card->gpu);
        card->timer = NULL;
        CloseDevice(&timer->tr_node);
    }

    if (timer) {
        DeleteIORequest(&timer->tr_node);
    }
    if (port) {
        DeleteMsgPort(port);
    }

    Forbid();
    if (!card->ready) {
        Signal(card->creator, card->signal);
    } else {
        card->failed = TRUE;
    }
    RemTask(NULL);
}

static BOOL startDisplay(struct VirtioCard* card)
{
    struct ExecBase* SysBase = card->exec;
    BYTE signal = AllocSignal(-1);
    if (signal < 0) {
        return FALSE;
    }

    struct Task* task = &card->task;
    card->creator = FindTask(NULL);
    card->signal = 1UL << signal;
    card->enabled = TRUE;
    task->tc_Node.ln_Type = NT_TASK;
    task->tc_Node.ln_Name = "VirtIO scanout";
    task->tc_UserData = card;
    task->tc_SPLower = card->stack;
    task->tc_SPUpper = card->stack + sizeof(card->stack) / sizeof(card->stack[0]);
    task->tc_SPReg = task->tc_SPUpper;
    task->tc_MemEntry.lh_Head = (struct Node*)&task->tc_MemEntry.lh_Tail;
    task->tc_MemEntry.lh_TailPred = (struct Node*)&task->tc_MemEntry.lh_Head;
    SetSignal(0, card->signal);
    AddTask(task, displayTask, NULL);
    Wait(card->signal);
    FreeSignal(signal);
    return card->ready;
}

static void notifyDisplay(struct VirtioCard* card)
{
    struct ExecBase* SysBase = card->exec;

    Forbid();
    if (!card->failed) {
        Signal(&card->task, SIGBREAKF_CTRL_E);
    }
    Permit();
}

static BOOL setSwitch(struct BoardInfo* board asm("a0"), BOOL enabled asm("d0"))
{
    struct VirtioCard* card = (APTR)board->CardData[0];
    BOOL previous = board->MoniSwitch;

    board->MoniSwitch = !!enabled;
    card->selected = !!enabled;
    notifyDisplay(card);
    return previous;
}

static BOOL setDisplay(struct BoardInfo* board asm("a0"), BOOL enabled asm("d0"))
{
    struct VirtioCard* card = (APTR)board->CardData[0];

    card->enabled = !!enabled;
    notifyDisplay(card);
    return TRUE;
}

static BOOL sampleClock(struct VirtioCard* card, struct EClockVal* clock)
{
    struct ExecBase* SysBase = card->exec;

    // Keep the worker from closing its device during this single read.
    Forbid();
    struct Device* TimerBase = card->timer;
    if (TimerBase) {
        ReadEClock(clock);
    }
    Permit();

    return TimerBase != NULL;
}

static void waitSync(struct BoardInfo* board asm("a0"), BOOL end asm("d0"))
{
    struct VirtioCard* card = (APTR)board->CardData[0];
    struct EClockVal clock;
    if (end || !sampleClock(card, &clock)) {
        return;
    }

    // VirtIO reports no retrace status. P96 specifies a best-effort delay,
    // even during a mode switch when the scanout task cannot run.
    ULONG start = clock.ev_lo;
    while (sampleClock(card, &clock) && clock.ev_lo - start < card->refresh_ticks) {
    }
}

static BOOL syncState(struct BoardInfo* board asm("a0"), BOOL expected asm("d0"))
{
    (void)board;
    // P96's defined response when the hardware lacks a retrace indicator.
    return expected;
}

static void setGeometry(struct BoardInfo* board asm("a0"), struct ModeInfo* mode asm("a1"), BOOL border asm("d0"))
{
    struct VirtioCard* card = (APTR)board->CardData[0];

    if (mode && mode->Width == card->gpu.width && mode->Height == card->gpu.height && mode->Depth == 32) {
        board->ModeInfo = mode;
        board->Depth = mode->Depth;
        board->Border = border;
    }
}

static UWORD calculatePitch(struct BoardInfo* board asm("a0"), UWORD width asm("d0"), UWORD height asm("d1"),
    struct ModeInfo* mode asm("a1"), RGBFTYPE format asm("d7"))
{
    (void)board;
    (void)height;
    (void)mode;
    return format == RGBFB_B8G8R8A8 && width <= 16383 ? width * 4 : 0;
}

static APTR calculateMemory(struct BoardInfo* board asm("a0"), APTR memory asm("a1"),
    struct RenderInfo* render asm("d0"), RGBFTYPE format asm("d7"))
{
    (void)board;
    (void)render;
    return format == RGBFB_B8G8R8A8 ? memory : NULL;
}

static ULONG compatibleFormats(struct BoardInfo* board asm("a0"), RGBFTYPE format asm("d7"))
{
    return format == RGBFB_B8G8R8A8 ? board->RGBFormats : 0;
}

static void setPanning(struct BoardInfo* board asm("a0"), UBYTE* memory asm("a1"), UWORD width asm("d0"),
    UWORD height asm("d3"), WORD x asm("d1"), WORD y asm("d2"), RGBFTYPE format asm("d7"))
{
    (void)height;
    struct VirtioCard* card = (APTR)board->CardData[0];
    struct ExecBase* SysBase = card->exec;
    ULONG offset = (ULONG)memory - (ULONG)card->memory.data;
    ULONG pitch = calculatePitch(board, width, 0, NULL, format);

    if (!pitch || x < 0 || y < 0 || offset >= card->memory.size || (offset & 3) || (ULONG)x + card->gpu.width > width ||
        (ULONG)y + card->gpu.height > (card->memory.size - offset) / pitch) {
        return;
    }

    Forbid();
    card->offset = offset;
    card->pitch = pitch;
    card->x = board->XOffset = x;
    card->y = board->YOffset = y;
    card->panned = TRUE;
    board->RGBFormat = format;
    notifyDisplay(card);
    Permit();
}

static LONG resolveClock(struct BoardInfo* board asm("a0"), struct ModeInfo* mode asm("a1"), ULONG requested asm("d0"),
    RGBFTYPE format asm("d7"))
{
    struct VirtioCard* card = (APTR)board->CardData[0];
    if (!mode || !requested || format != RGBFB_B8G8R8A8) {
        return -1;
    }

    mode->PixelClock = card->timing.clock_hz;
    return 0;
}

static ULONG getClock(struct BoardInfo* board asm("a0"), struct ModeInfo* mode asm("a1"), ULONG index asm("d0"),
    RGBFTYPE format asm("d7"))
{
    (void)mode;
    struct VirtioCard* card = (APTR)board->CardData[0];
    return !index && format == RGBFB_B8G8R8A8 ? card->timing.clock_hz : 0;
}

static void setClock(struct BoardInfo* board asm("a0"))
{
    // The host owns the display clock.
    (void)board;
}

static void setMemoryMode(struct BoardInfo* board asm("a0"), RGBFTYPE format asm("d7"))
{
    // BGRX is the sole, linear framebuffer layout.
    (void)board;
    (void)format;
}

static void setDAC(struct BoardInfo* board asm("a0"), UWORD region asm("d0"), RGBFTYPE format asm("d7"))
{
    (void)region;
    if (format == RGBFB_B8G8R8A8) {
        board->RGBFormat = format;
    }
}

static void setColors(struct BoardInfo* board asm("a0"), UWORD first asm("d0"), UWORD count asm("d1"))
{
    // The host's direct-colour resource has no hardware palette.
    (void)board;
    (void)first;
    (void)count;
}

static void publishEdid(struct VirtioCard* card, unsigned unit)
{
    struct ExecBase* SysBase = card->exec;
    struct DosLibrary* DOSBase = (APTR)OpenLibrary("dos.library", 37);
    if (DOSBase) {
        char name[] = "P96-" GPU_NAME "-0000.edid";
        static const char hex[] = "0123456789abcdef";

        for (unsigned i = 0; i < 4; ++i) {
            name[sizeof(name) - 7 - i] = hex[(unit >> (4 * i)) & 15];
        }

        if (!SetVar(name, (CONST_STRPTR)card->gpu.edid, card->gpu.edid_bytes, GVF_GLOBAL_ONLY | GVF_BINARY_VAR)) {
            DeleteVar(name, GVF_GLOBAL_ONLY);
        }
        CloseLibrary((APTR)DOSBase);
    }
}

static ULONG findDisplayFamily(struct GfxBase* GfxBase)
{
    for (ULONG family = 0x50000000; family < 0x60000000; family += 0x10000) {
        ULONG id = INVALID_ID;

        while ((id = NextDisplayInfo(id)) != (ULONG)INVALID_ID && (id & 0xffff0000) != family) {
        }
        if (id == (ULONG)INVALID_ID) {
            return family | 0x1000;
        }
    }

    return INVALID_ID;
}

static BOOL initCard(struct BoardInfo* board asm("a0"), char** tooltypes asm("a1"), struct VirtioBase* base asm("a6"))
{
    (void)tooltypes;
    struct VirtioCard* card = base->instance;
    struct ExecBase* SysBase = base->card.ExecBase;

    if (!board || !card || board != card->board || card->ready || board->CardData[0] || board->BoardNum > 9 ||
        board->ResolutionsList.mlh_Head != (APTR)&board->ResolutionsList.mlh_Tail) {
        return FALSE;
    }

    struct GfxBase* GfxBase = (APTR)OpenLibrary("graphics.library", 39);
    if (!GfxBase) {
        return FALSE;
    }
    ULONG id = findDisplayFamily(GfxBase);
    CloseLibrary((APTR)GfxBase);
    if (id == (ULONG)INVALID_ID) {
        return FALSE;
    }

    struct LibResolution* resolution = AllocVec(sizeof(*resolution), MEMF_PUBLIC | MEMF_CLEAR);
    struct ModeInfo* mode = AllocVec(sizeof(*mode), MEMF_PUBLIC | MEMF_CLEAR);
    if (!resolution || !mode || !startDisplay(card)) {
        FreeVec(mode);
        FreeVec(resolution);
        return FALSE;
    }

    board->CardBase = &base->card;
    board->ExecBase = SysBase;
    board->BoardName = (APTR)board_name;
    board->BoardType = BT_Prototype7;
    board->GraphicsControllerType = GCT_Unknown;
    board->PaletteChipType = PCT_Unknown;
    board->BitsPerCannon = 8;
    board->Flags &= ~(0xffffUL | BIF_HIRESSPRITE | BIF_SYSTEM2SCREENBLITS | BIF_PALETTESWITCH | BIF_DACSWITCH);
    board->Flags |= BIF_INTERNALMODESONLY | BIF_INDISPLAYCHAIN | BIF_GRANTDIRECTACCESS | BIF_NOBLITTER;
    board->RGBFormats = RGBFF_B8G8R8A8;
    board->SoftSpriteFlags = board->RGBFormats;
    board->CardData[0] = (ULONG)card;
    board->SetSwitch = setSwitch;
    board->SetMemoryMode = setMemoryMode;
    board->SetColorArray = setColors;
    board->SetDAC = setDAC;
    board->SetGC = setGeometry;
    board->SetPanning = setPanning;
    board->CalculateBytesPerRow = calculatePitch;
    board->CalculateMemory = calculateMemory;
    board->GetCompatibleFormats = compatibleFormats;
    board->SetDisplay = setDisplay;
    board->ResolvePixelClock = resolveClock;
    board->GetPixelClock = getClock;
    board->SetClock = setClock;
    board->WaitVerticalSync = waitSync;
    board->GetVSyncState = syncState;

    CopyMem("P96-0:", resolution->P96ID, sizeof(resolution->P96ID));
    resolution->P96ID[4] += board->BoardNum;
    resolution->Node.ln_Name = resolution->P96ID;
    CopyMem((APTR)board_name, resolution->Name, sizeof(board_name));
    resolution->DisplayID = id;
    resolution->Width = card->gpu.width;
    resolution->Height = card->gpu.height;
    resolution->Flags = P96F_PUBLIC;
    resolution->BoardInfo = board;

    const struct GpuTiming* timing = &card->timing;
    for (unsigned i = 0; i < MAXMODES; ++i) {
        board->MaxHorValue[i] = i == TRUEALPHA ? timing->htotal : 0;
        board->MaxVerValue[i] = i == TRUEALPHA ? timing->vtotal : 0;
        board->MaxHorResolution[i] = i == TRUEALPHA ? card->gpu.width : 0;
        board->MaxVerResolution[i] = i == TRUEALPHA ? card->gpu.height : 0;
        board->PixelClockCount[i] = i == TRUEALPHA ? 1 : 0;
    }

    mode->Width = card->gpu.width;
    mode->Height = card->gpu.height;
    mode->Depth = 32;
    mode->PixelClock = timing->clock_hz;
    mode->HorTotal = timing->htotal;
    mode->VerTotal = timing->vtotal;
    mode->HorSyncStart = timing->hfront;
    mode->VerSyncStart = timing->vfront;
    mode->HorSyncSize = timing->hsync;
    mode->VerSyncSize = timing->vsync;
    mode->Flags = (timing->positive_h ? GMF_HPOLARITY : 0) | (timing->positive_v ? GMF_VPOLARITY : 0);
    resolution->Modes[TRUEALPHA] = mode;
    AddTail((struct List*)&board->ResolutionsList, &resolution->Node);
    publishEdid(card, board->BoardNum);
    return TRUE;
}

static const APTR vectors[] = {openLib, closeLib, expungeLib, reserved, findCard, initCard, (APTR)-1};
static const ULONG init_table[] = {sizeof(struct VirtioBase), (ULONG)vectors, 0, (ULONG)initLib};
