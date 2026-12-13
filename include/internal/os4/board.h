/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "os4/scanout.h"

// OS4 rtg.library 53 shares the classic BoardInfo layout. The SDK's
// libraries/Picasso96.h defines RGB formats but omits the driver interface.
// Leave RTG-owned state untouched, including the default drawing vectors.
// This is a view into an object allocated by RTG, never its allocation size.
#pragma pack(push, 2)
struct BoardInfo {
    APTR RegisterBase;
    UBYTE* MemoryBase;
    APTR reservedMemory;
    ULONG MemorySize;
    STRPTR BoardName;
    UBYTE names[32];
    struct Library* CardBase;
    APTR ChipBase;
    struct ExecBase* ExecBase;
    UBYTE system[94];
    struct MinList ResolutionsList;
    ULONG BoardType, PaletteChipType, GraphicsControllerType;
    UWORD MoniSwitch, BitsPerCannon;
    ULONG Flags;
    UWORD SoftSpriteFlags;
    UBYTE sprite[6];
    UWORD BoardNum, RGBFormats;
    UWORD MaxHorValue[MODE_COUNT], MaxVerValue[MODE_COUNT];
    UWORD MaxHorResolution[MODE_COUNT], MaxVerResolution[MODE_COUNT];
    ULONG MaxMemorySize, MaxChunkSize, MemoryClock;
    ULONG PixelClockCount[MODE_COUNT];
    APTR memoryVectors[2];

    BOOL (*SetSwitch)(struct BoardInfo*, BOOL);
    void (*SetColorArray)(struct BoardInfo*, UWORD, UWORD);
    void (*SetDAC)(struct BoardInfo*, RGBFTYPE);
    void (*SetGC)(struct BoardInfo*, struct ModeInfo*, BOOL);
    void (*SetPanning)(struct BoardInfo*, UBYTE*, UWORD, WORD, WORD, RGBFTYPE);
    UWORD (*CalculateBytesPerRow)(struct BoardInfo*, UWORD, RGBFTYPE);
    APTR (*CalculateMemory)(struct BoardInfo*, APTR, RGBFTYPE);
    ULONG (*GetCompatibleFormats)(struct BoardInfo*, RGBFTYPE);
    BOOL (*SetDisplay)(struct BoardInfo*, BOOL);
    LONG (*ResolvePixelClock)(struct BoardInfo*, struct ModeInfo*, ULONG, RGBFTYPE);
    ULONG (*GetPixelClock)(struct BoardInfo*, struct ModeInfo*, ULONG, RGBFTYPE);
    void (*SetClock)(struct BoardInfo*);
    void (*SetMemoryMode)(struct BoardInfo*, RGBFTYPE);
    APTR maskVectors[3];
    void (*WaitVerticalSync)(struct BoardInfo*, BOOL);
    APTR drawingVectors[34];
    BOOL (*GetVSyncState)(struct BoardInfo*, BOOL);
    APTR featureVectors[17];

    struct ModeInfo* ModeInfo;
    RGBFTYPE RGBFormat;
    WORD XOffset, YOffset;
    UBYTE Depth, reserved;
    UWORD Border;
    ULONG Mask;
    struct {
        UBYTE Red, Green, Blue;
    } CLUT[256];
    UBYTE runtime[136];
    ULONG CardData[16];
    UBYTE* MemorySpaceBase;
    ULONG MemorySpaceSize;
};
#pragma pack(pop)

_Static_assert(offsetof(struct BoardInfo, ResolutionsList) == 158, "RTG resolutions");
_Static_assert(offsetof(struct BoardInfo, RGBFormats) == 200, "RTG formats");
_Static_assert(offsetof(struct BoardInfo, SetSwitch) == 282, "RTG switch");
_Static_assert(offsetof(struct BoardInfo, SetPanning) == 298, "RTG pan");
_Static_assert(offsetof(struct BoardInfo, WaitVerticalSync) == 346, "RTG sync");
_Static_assert(offsetof(struct BoardInfo, GetVSyncState) == 486, "RTG status");
_Static_assert(offsetof(struct BoardInfo, ModeInfo) == 558, "RTG mode");
_Static_assert(offsetof(struct BoardInfo, CLUT) == 578, "RTG palette");
_Static_assert(offsetof(struct BoardInfo, CardData) == 1482, "RTG private data");
_Static_assert(offsetof(struct BoardInfo, MemorySpaceSize) == 1550, "RTG memory size");

struct VirtioBoard {
    struct VirtioPci pci;
    struct BoardInfo* info;
    struct VirtioScanout display;
    struct ModeInfo mode;
    struct ModeInfo indexed;
    struct LibResolution resolution;
};

bool initVirtioBoard(struct VirtioBoard* card, ULONG displayId);
