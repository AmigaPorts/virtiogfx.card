/* SPDX-License-Identifier: MPL-2.0 */
// Link with the native PPC card core. Exec starts a test task that records
// notifications so each Picasso96 callback can be checked independently.
#include "os4/board.h"

#include <dos/dos.h>
#include <interfaces/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            printf("Failed at line %d\n", __LINE__);                                                                   \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

static struct VirtioBoard card;
static struct BoardInfo board;
static struct Task creator, worker;
static unsigned signals, locks;
static bool reject;
static UBYTE pixels[640 * 480 * 8];
static ULONG expanded[640 * 480];

static void forbid(struct ExecIFace* self)
{
    (void)self;
    CHECK(!locks);
    ++locks;
}

static void permit(struct ExecIFace* self)
{
    (void)self;
    CHECK(locks == 1);
    --locks;
}

static BYTE allocSignal(struct ExecIFace* self, BYTE bit)
{
    (void)self;
    CHECK(bit == -1);
    return 3;
}

static void freeSignal(struct ExecIFace* self, BYTE bit)
{
    (void)self;
    CHECK(bit == 3);
}

static struct Task* findTask(struct ExecIFace* self, CONST_STRPTR name)
{
    (void)self;
    CHECK(!name);
    return &creator;
}

static ULONG setSignal(struct ExecIFace* self, ULONG bits, ULONG mask)
{
    (void)self;
    CHECK(!bits && mask == 8);
    return 0;
}

static struct Task* createTask(struct ExecIFace* self, CONST_STRPTR name, LONG priority, CONST_APTR entry, ULONG size,
    const struct TagItem* tags)
{
    (void)self;
    CHECK(priority == 0);
    CHECK(name && entry && size);
    CHECK(tags[0].ti_Tag == AT_Param1 && tags[0].ti_Data == (ULONG)&card.display);
    return reject ? NULL : &worker;
}

static ULONG waitReady(struct ExecIFace* self, ULONG mask)
{
    (void)self;
    CHECK(!reject && mask == 8 && card.display.creator == &creator);
    card.display.worker = &worker;
    return mask;
}

static void signalWorker(struct ExecIFace* self, struct Task* task, ULONG mask)
{
    (void)self;
    CHECK(locks && task == &worker && mask == SIGBREAKF_CTRL_E);
    ++signals;
}

static void addTail(struct ExecIFace* self, struct List* list, struct Node* node)
{
    (void)self;
    CHECK(list == (struct List*)&board.ResolutionsList && node == &card.resolution.Node);
    node->ln_Pred = list->lh_TailPred;
    node->ln_Succ = (struct Node*)&list->lh_Tail;
    list->lh_Head = list->lh_TailPred = node;
}

static struct ExecIFace exec = {.Forbid = forbid, .Permit = permit, .FindTask = findTask, .CreateTask = createTask,
    .Signal = signalWorker, .Wait = waitReady, .AllocSignal = allocSignal, .FreeSignal = freeSignal,
    .SetSignal = setSignal, .AddTail = addTail};

int main(void)
{
    struct Gpu* gpu = &card.pci.gpu;
    const UBYTE timing[18] = {0xd5, 9, 128, 160, 32, 224, 45, 16, 16, 96, 0xa2, 0, 0, 0, 0, 0, 0, 24};
    gpu->width = 640;
    gpu->height = 480;
    gpu->edid_bytes = 128;
    memcpy(gpu->edid + 54, timing, sizeof(timing));
    gpu->ready = true;
    CHECK(gpuTiming(gpu, &card.pci.timing));

    card.info = &board;
    card.pci.dma.exec = &exec;
    card.pci.memory = (struct GpuBuffer){pixels, 0x1000000, sizeof(pixels)};
    card.pci.expanded = (struct GpuBuffer){(UBYTE*)expanded, 0x2000000, sizeof(expanded)};
    board.ResolutionsList.mlh_Head = (struct MinNode*)&board.ResolutionsList.mlh_Tail;
    board.ResolutionsList.mlh_TailPred = (struct MinNode*)&board.ResolutionsList.mlh_Head;

    reject = true;
    CHECK(!initVirtioBoard(&card, 123));
    CHECK(!board.SetPanning && !board.CardData[0] && !card.display.worker);

    reject = false;
    CHECK(initVirtioBoard(&card, 123));
    CHECK(!initVirtioBoard(&card, 123));
    CHECK(board.ResolutionsList.mlh_Head == (struct MinNode*)&card.resolution.Node);
    CHECK(board.CardData[0] == (ULONG)&card && board.RGBFormats == (RGBFF_B8G8R8A8 | RGBFF_CLUT));
    CHECK(board.MaxHorResolution[4] == 640 && board.MaxVerResolution[4] == 480);
    CHECK(board.PixelClockCount[4] == 1 && board.PixelClockCount[3] == 0);

    const RGBFTYPE format = RGBFB_B8G8R8A8;
    CHECK(board.CalculateBytesPerRow(&board, 640, format) == 2560);
    CHECK(board.CalculateMemory(&board, pixels, format) == pixels);
    CHECK(board.CalculateMemory(&board, pixels, RGBFB_CLUT) == pixels);
    CHECK(board.CalculateBytesPerRow(&board, 640, RGBFB_CLUT) == 640);
    CHECK(card.resolution.Modes[CHUNKY] == &card.indexed && card.indexed.Depth == 8);
    CHECK(board.MaxHorResolution[CHUNKY] == 640 && board.MaxVerResolution[CHUNKY] == 480);
    CHECK(board.GetPixelClock(&board, &card.indexed, 0, RGBFB_CLUT) == 25170000);
    board.SetGC(&board, &card.indexed, FALSE);
    CHECK(board.ModeInfo == &card.indexed && board.Depth == 8);
    board.CLUT[255].Red = 0x12;
    board.CLUT[255].Green = 0x34;
    board.CLUT[255].Blue = 0x56;
    board.SetColorArray(&board, 255, 2);
    CHECK(!card.display.palette[254] && card.display.palette[255] == 0x563412ff && card.display.enabled);
    CHECK(board.GetCompatibleFormats(&board, format) == board.RGBFormats);
    CHECK(board.GetPixelClock(&board, &card.mode, 0, format) == 25170000);
    CHECK(!board.GetPixelClock(&board, &card.mode, 1, format));

    board.SetGC(&board, &card.mode, FALSE);
    CHECK(board.ModeInfo == &card.mode && board.Depth == 32);
    CHECK(!board.SetSwitch(&board, TRUE) && card.display.selected);
    board.SetPanning(&board, pixels, 640, 0, 480, format);
    CHECK(board.YOffset == 480 && card.display.view.y == 480 && signals == 2);
    board.SetPanning(&board, pixels, 640, 0, 481, format);
    CHECK(board.YOffset == 480 && signals == 2);
    CHECK(board.SetDisplay(&board, FALSE) && !card.display.enabled);
    CHECK(board.SetSwitch(&board, FALSE) && !card.display.selected);
    CHECK(signals == 4 && !locks);
    return 0;
}
