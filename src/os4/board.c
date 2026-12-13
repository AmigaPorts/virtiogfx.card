/* SPDX-License-Identifier: MPL-2.0 */
#include "os4/board.h"

#include <devices/timer.h>
#include <interfaces/exec.h>
#include <interfaces/timer.h>

enum {
    BT_Prototype7 = 23,
    BIF_INTERNALMODESONLY = 1 << 11,
    BIF_HIRESSPRITE = 1 << 16,
    BIF_INDISPLAYCHAIN = 1 << 20,
    BIF_NOBLITTER = 1 << 24,
    BIF_SYSTEM2SCREENBLITS = 1 << 25,
    BIF_GRANTDIRECTACCESS = 1 << 26,
    BIF_PALETTESWITCH = 1 << 27,
    BIF_DACSWITCH = 1 << 28
};

static struct VirtioBoard* instance(struct BoardInfo* board)
{
    return (struct VirtioBoard*)board->CardData[0];
}

static bool supported(const struct BoardInfo* board, RGBFTYPE format)
{
    return format == RGBFB_B8G8R8A8 || (format == RGBFB_CLUT && (board->RGBFormats & RGBFF_CLUT));
}

static BOOL setSwitch(struct BoardInfo* board, BOOL enabled)
{
    BOOL previous = board->MoniSwitch;
    board->MoniSwitch = !!enabled;
    selectVirtioScanout(&instance(board)->display, enabled);
    return previous;
}

static BOOL setDisplay(struct BoardInfo* board, BOOL enabled)
{
    enableVirtioScanout(&instance(board)->display, enabled);
    return TRUE;
}

static void setGeometry(struct BoardInfo* board, struct ModeInfo* mode, BOOL border)
{
    const struct VirtioBoard* card = instance(board);
    const struct ModeInfo* fixed = mode && mode->Depth == 8 ? card->resolution.Modes[CHUNKY] : &card->mode;

    if (mode && fixed && mode->Width == fixed->Width && mode->Height == fixed->Height && mode->Depth == fixed->Depth) {
        board->ModeInfo = mode;
        board->Depth = mode->Depth;
        board->Border = border;
    }
}

static UWORD calculatePitch(struct BoardInfo* board, UWORD width, RGBFTYPE format)
{
    return supported(board, format) ? virtioPitch(width, format) : 0;
}

static APTR calculateMemory(struct BoardInfo* board, APTR memory, RGBFTYPE format)
{
    return supported(board, format) ? memory : NULL;
}

static ULONG compatibleFormats(struct BoardInfo* board, RGBFTYPE format)
{
    return supported(board, format) ? board->RGBFormats : 0;
}

static void setPanning(struct BoardInfo* board, UBYTE* memory, UWORD width, WORD x, WORD y, RGBFTYPE format)
{
    struct VirtioBoard* card = instance(board);
    struct VirtioView view;

    if (buildVirtioView(&card->pci, memory, width, x, y, format, &view)) {
        board->XOffset = x;
        board->YOffset = y;
        board->RGBFormat = format;
        panVirtioScanout(&card->display, &view);
    }
}

static ULONG getClock(struct BoardInfo* board, struct ModeInfo* mode, ULONG index, RGBFTYPE format)
{
    (void)mode;
    return !index && supported(board, format) ? instance(board)->pci.timing.clock_hz : 0;
}

static LONG resolveClock(struct BoardInfo* board, struct ModeInfo* mode, ULONG requested, RGBFTYPE format)
{
    if (!mode || !requested || !supported(board, format)) {
        return -1;
    }

    mode->PixelClock = instance(board)->pci.timing.clock_hz;
    return 0;
}

static void setClock(struct BoardInfo* board)
{
    // The host owns the pixel clock.
    (void)board;
}

static void setMemoryMode(struct BoardInfo* board, RGBFTYPE format)
{
    // Both bitmap formats use linear memory.
    (void)board;
    (void)format;
}

static void setDAC(struct BoardInfo* board, RGBFTYPE format)
{
    if (supported(board, format)) {
        board->RGBFormat = format;
    }
}

static void setColors(struct BoardInfo* board, UWORD first, UWORD count)
{
    if (first >= 256 || !count) {
        return;
    }

    struct VirtioScanout* display = &instance(board)->display;
    struct ExecIFace* exec = display->card->dma.exec;
    unsigned end = first + count;

    // Store native PPC words in the byte order required by VirtIO BGRX.
    exec->Forbid();
    for (unsigned i = first; i < end && i < 256; ++i) {
        display->palette[i] = ((ULONG)board->CLUT[i].Blue << 24) | ((ULONG)board->CLUT[i].Green << 16) |
            ((ULONG)board->CLUT[i].Red << 8) | 0xff;
    }
    exec->Permit();
}

static BOOL syncState(struct BoardInfo* board, BOOL expected)
{
    (void)board;
    // VirtIO has no retrace indicator.
    return expected;
}

static void waitSync(struct BoardInfo* board, BOOL end)
{
    if (end) {
        return;
    }

    struct VirtioScanout* display = &instance(board)->display;
    struct ExecIFace* exec = display->card->dma.exec;
    struct EClockVal clock;
    ULONG start;

    // As on 68k, bound the wait by one EDID period. Hold the timer
    // interface only during each read, including while switching modes.
    exec->Forbid();
    if (!display->timer) {
        exec->Permit();
        return;
    }
    display->timer->ReadEClock(&clock);
    start = clock.ev_lo;
    exec->Permit();

    do {
        exec->Forbid();
        if (!display->timer) {
            exec->Permit();
            return;
        }
        display->timer->ReadEClock(&clock);
        exec->Permit();
    } while (clock.ev_lo - start < display->refresh_ticks);
}

bool initVirtioBoard(struct VirtioBoard* card, ULONG displayId)
{
    struct BoardInfo* board = card->info;
    struct ExecIFace* exec = card->pci.dma.exec;
    struct ModeInfo* indexed = card->pci.expanded.data ? &card->indexed : NULL;

    if (!board || board->CardData[0] || board->ResolutionsList.mlh_Head != (APTR)&board->ResolutionsList.mlh_Tail ||
        !buildVirtioMode(&card->pci.gpu, board, board->BoardNum, displayId, &card->resolution, &card->mode, indexed) ||
        !startVirtioScanout(&card->display, &card->pci)) {
        return false;
    }

    board->BoardName = "VirtIO";
    board->BoardType = BT_Prototype7;
    board->GraphicsControllerType = 0;
    board->PaletteChipType = 0;
    board->BitsPerCannon = 8;
    board->Flags &= ~(0xffffUL | BIF_HIRESSPRITE | BIF_SYSTEM2SCREENBLITS | BIF_PALETTESWITCH | BIF_DACSWITCH);
    board->Flags |= BIF_INTERNALMODESONLY | BIF_INDISPLAYCHAIN | BIF_GRANTDIRECTACCESS | BIF_NOBLITTER;
    board->RGBFormats = RGBFF_B8G8R8A8;
    if (indexed) {
        board->RGBFormats |= RGBFF_CLUT;
    }

    board->SoftSpriteFlags = board->RGBFormats;
    board->CardData[0] = (ULONG)card;
    board->SetSwitch = setSwitch;
    board->SetDisplay = setDisplay;
    board->SetGC = setGeometry;
    board->CalculateBytesPerRow = calculatePitch;
    board->CalculateMemory = calculateMemory;
    board->GetCompatibleFormats = compatibleFormats;
    board->SetPanning = setPanning;
    board->ResolvePixelClock = resolveClock;
    board->GetPixelClock = getClock;
    board->SetClock = setClock;
    board->SetMemoryMode = setMemoryMode;
    board->SetDAC = setDAC;
    board->SetColorArray = setColors;
    board->GetVSyncState = syncState;
    board->WaitVerticalSync = waitSync;

    for (unsigned i = 0; i < MODE_COUNT; ++i) {
        const struct ModeInfo* mode = card->resolution.Modes[i];
        board->MaxHorValue[i] = mode ? mode->HorTotal : 0;
        board->MaxVerValue[i] = mode ? mode->VerTotal : 0;
        board->MaxHorResolution[i] = mode ? mode->Width : 0;
        board->MaxVerResolution[i] = mode ? mode->Height : 0;
        board->PixelClockCount[i] = mode ? 1 : 0;
    }

    exec->AddTail((struct List*)&board->ResolutionsList, &card->resolution.Node);
    return true;
}
