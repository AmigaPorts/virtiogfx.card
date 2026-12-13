/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "os4/pci.h"

#include <exec/exec.h>
#include <libraries/Picasso96.h>
#include <stddef.h>

struct BoardInfo;

// RTG 53 keeps the classic two-byte packing for objects shared with the
// monitor. Only the card-owned fields are used. See P96 Driver Development
// https://wiki.icomp.de/wiki/P96_Driver_Development
#pragma pack(push, 2)
enum { MODE_COUNT = 5, CHUNKY = 1, TRUE_ALPHA = 4 };

struct ModeInfo {
    struct Node Node;
    UBYTE reserved[4];
    UWORD Width, Height;
    UBYTE Depth, Flags;
    UWORD HorTotal, HorBlankSize, HorSyncStart, HorSyncSize;
    UBYTE HorSyncSkew, HorEnableSkew;
    UWORD VerTotal, VerBlankSize, VerSyncStart, VerSyncSize;
    UBYTE clockData[2];
    ULONG PixelClock;
};

struct LibResolution {
    struct Node Node;
    char P96ID[6];
    char Name[22];
    ULONG DisplayID;
    UWORD Width, Height, Flags;
    struct ModeInfo* Modes[MODE_COUNT];
    struct BoardInfo* BoardInfo;
    APTR Private;
};
#pragma pack(pop)

_Static_assert(sizeof(struct ModeInfo) == 48, "RTG mode size");
_Static_assert(offsetof(struct ModeInfo, PixelClock) == 44, "RTG mode clock");
_Static_assert(sizeof(struct LibResolution) == 80, "RTG resolution size");
_Static_assert(offsetof(struct LibResolution, Modes) == 52, "RTG modes");

// Picasso96 owns the bitmap. The worker takes a copy of this view before
// submitting the transfer, so a later pan cannot change it mid-command.
struct VirtioView {
    struct GpuBuffer bitmap;
    ULONG pitch;
    UWORD x, y;
    bool indexed;
};

// All supplied records must remain valid while the board is registered.
bool buildVirtioMode(const struct Gpu* gpu, struct BoardInfo* board, unsigned unit, ULONG id,
    struct LibResolution* resolution, struct ModeInfo* mode, struct ModeInfo* indexed);

UWORD virtioPitch(UWORD width, RGBFTYPE format);
bool buildVirtioView(const struct VirtioPci* card, UBYTE* memory, UWORD width, WORD x, WORD y, RGBFTYPE format,
    struct VirtioView* view);
