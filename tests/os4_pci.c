/* SPDX-License-Identifier: MPL-2.0 */
// Compile this file with the AmigaOS 4 SDK and link with virtiogfx_core.
// The mock PCI function uses translated addresses and a single EDID timing.
#include "os4/mode.h"
#include "queue.h"

#include <exec/exec.h>
#include <interfaces/exec.h>
#include <interfaces/pcie.h>
#include <libraries/pcitags.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WIDTH = 640, HEIGHT = 480, INITIAL_COMMAND = 7, DMA_OFFSET = 0x1000000 };
static struct VirtioPci board;
static struct Library library;
static struct PCIEIFace pci;
static struct ExecIFace exec;
static unsigned libraries, interfaces, claims, allocations, dmas;
static uint16_t command;
static struct pci_dev mock_device;
static struct pci_dev* const device = &mock_device;
static uint8_t mmio[0x4000] __attribute__((aligned(64)));
static uint8_t ring[GPU_QUEUE_BYTES + GPU_QUEUE_ALIGN - 1] __attribute__((aligned(64)));
static uint8_t pixels[WIDTH * HEIGHT * 8] __attribute__((aligned(64)));
static uint8_t expanded[WIDTH * HEIGHT * 4] __attribute__((aligned(64)));
static bool fail_reset;
static enum {
    NORMAL,
    NO_LIBRARY,
    NO_INTERFACE,
    MISSING,
    CLAIM_DENIED,
    WRONG_BAR_SIZE,
    QUEUE_DISCONTIGUOUS,
    NO_FRAMEBUFFER,
    NO_EXPANSION,
    HALT_SUBMIT
} fault;
// Display info, EDID, create, attach, transfer, scanout, flush, blank.
static const unsigned commands[] = {0x100, 0x10a, 0x101, 0x106, 0x105, 0x103, 0x104, 0x103};
static unsigned operations;

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            printf("Failed at line %d\n", __LINE__);                                                                   \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

static struct Library* openLibrary(struct ExecIFace* self, CONST_STRPTR name, ULONG version)
{
    CHECK(self == &exec && !strcmp(name, "pcie.library") && version == 2 && !libraries);
    if (fault == NO_LIBRARY) {
        return NULL;
    }

    ++libraries;
    return &library;
}

static APTR closeLibrary(struct ExecIFace* self, struct Library* lib)
{
    CHECK(self == &exec && lib == &library && !claims && !interfaces && !allocations && libraries == 1);
    --libraries;
    return NULL;
}

static struct Interface* getInterface(
    struct ExecIFace* self, struct Library* lib, CONST_STRPTR name, ULONG version, const struct TagItem* tags)
{
    CHECK(self == &exec && lib == &library && !strcmp(name, "main") && version == 1 && !tags && !interfaces);
    if (fault == NO_INTERFACE) {
        return NULL;
    }

    ++interfaces;
    return (struct Interface*)&pci;
}

static void dropInterface(struct ExecIFace* self, struct Interface* iface)
{
    CHECK(self == &exec && iface == (struct Interface*)&pci && interfaces == 1 && !claims && !allocations);
    --interfaces;
}

static struct pci_dev* findDevice(struct PCIEIFace* self, UWORD vendor, UWORD id, struct pci_dev* prev)
{
    CHECK(self == &pci && vendor == VIRTIO_VENDOR && id == VIRTIO_GPU);
    return fault == MISSING || prev ? NULL : device;
}

static BOOL setAttrs(struct PCIEIFace* self, struct pci_dev* dev, struct TagItem* tags)
{
    CHECK(self == &pci && dev == device && tags[0].ti_Tag == PRM_BoardOwner && tags[1].ti_Tag == TAG_DONE);
    if (tags->ti_Data) {
        if (fault == CLAIM_DENIED) {
            return FALSE;
        }
        CHECK(tags->ti_Data == (ULONG)&board.owner && !claims);
        ++claims;
    } else {
        CHECK(claims == 1 && !allocations && command == INITIAL_COMMAND);
        --claims;
    }
    return TRUE;
}

static ULONG getAttrs(struct PCIEIFace* self, struct pci_dev* dev, struct TagItem* tags)
{
    CHECK(self == &pci && dev == device && tags[0].ti_Tag == PRM_MemoryAddr4 && tags[1].ti_Tag == PRM_MemorySize4 &&
        tags[2].ti_Tag == PRM_MemoryFlags4 && tags[3].ti_Tag == TAG_DONE);
    *(ULONG*)tags[0].ti_Data = (ULONG)mmio;
    *(ULONG*)tags[1].ti_Data = fault == WRONG_BAR_SIZE ? 4096 : sizeof(mmio);
    *(ULONG*)tags[2].ti_Data = 4;
    return 3;
}

static APTR allocateDma(struct PCIEIFace* self, struct pci_dev* dev, ULONG size, ULONG flags)
{
    CHECK(self == &pci && dev == device && claims && flags == MEM_NONCACHEABLE);
    if (size == sizeof(ring)) {
        CHECK(!allocations && !(command & 4));
        ++allocations;
        return ring;
    }
    if (size == sizeof(expanded)) {
        CHECK(allocations == 2);
        if (fault == NO_EXPANSION) {
            return NULL;
        }
        ++allocations;
        return expanded;
    }
    CHECK(allocations == 1 && size == sizeof(pixels));
    if (fault == NO_FRAMEBUFFER) {
        return NULL;
    }
    ++allocations;
    return pixels;
}

static void releaseDma(struct PCIEIFace* self, struct pci_dev* dev, APTR data, ULONG size)
{
    CHECK(self == &pci && dev == device && claims && !dmas && !mmio[20]);
    CHECK((data == ring && size == sizeof(ring) && allocations == 1) ||
        (data == pixels && size == sizeof(pixels) && allocations == 2) ||
        (data == expanded && size == sizeof(expanded) && allocations == 3));
    --allocations;
}

static APTR translateDma(struct PCIEIFace* self, APTR address, struct pci_dev* dev)
{
    CHECK(self == &pci && dev == device && claims);
    if (fault == QUEUE_DISCONTIGUOUS && address == ring + sizeof(ring) - 1) {
        return NULL;
    }

    return (APTR)((ULONG)address + DMA_OFFSET);
}

static UBYTE readConfig8(struct PCIEIFace* self, UBYTE reg, struct pci_dev* dev)
{
    CHECK(self == &pci && dev == device && claims);
    return reg == 0x34 ? 0x40 : 4;
}

static UWORD readConfig16(struct PCIEIFace* self, UBYTE reg, struct pci_dev* dev)
{
    CHECK(self == &pci && dev == device && claims);
    return reg == 4 ? command : 0x10;
}

static ULONG readConfig32(struct PCIEIFace* self, UBYTE reg, struct pci_dev* dev)
{
    CHECK(self == &pci && dev == device && claims);
    // PCI vendor capabilities on BAR 4. The common, notify and device
    // windows startDma at offsets 0, 0x1000 and 0x2000 respectively.
    switch (reg) {
        case 0:
            return (VIRTIO_GPU << 16) | VIRTIO_VENDOR;
        case 0x40:
            return 0x01105009;
        case 0x50:
            return 0x02146409;
        case 0x64:
            return 0x04100009;
        case 0x58:
            return 0x1000;
        case 0x6c:
            return 0x2000;
        case 0x4c:
        case 0x5c:
        case 0x70:
            return 0x1000;
        default:
            return 0;
    }
}

static void commandWrite(struct PCIEIFace* self, UBYTE reg, UWORD v, struct pci_dev* dev)
{
    CHECK(self == &pci && dev == device && claims && reg == 4);
    command = v;
}

static BOOL enableMaster(struct PCIEIFace* self, struct pci_dev* dev)
{
    CHECK(self == &pci && dev == device && claims && command == 0x403 && load16(mmio + 28) == 1);
    command |= 4;
    return TRUE;
}

static ULONG startDma(struct ExecIFace* self, CONST_APTR data, ULONG size, ULONG flags)
{
    CHECK(self == &exec && claims);
    if (data == ring) {
        CHECK(!(dmas & 1) && size == GPU_QUEUE_BYTES && !flags);
        dmas |= 1;
    } else {
        CHECK(data == pixels && !dmas && size == sizeof(pixels) / 2 && flags == DMAF_ReadFromRAM);
        dmas = 2;
    }
    return 1;
}

static void endDma(struct ExecIFace* self, CONST_APTR data, ULONG size, ULONG flags)
{
    CHECK(self == &exec && claims);
    if (data == ring) {
        CHECK((dmas & 1) && size == GPU_QUEUE_BYTES && !flags);
        dmas &= ~1U;
    } else {
        CHECK(data == pixels && dmas == 2 && size == sizeof(pixels) / 2 && flags == DMAF_NoModify);
        dmas = 0;
    }
}

static void invalidate(struct ExecIFace* self, APTR data, ULONG size, ULONG flags)
{
    CHECK(self == &exec && (dmas & 1) && flags == CACRF_InvalidateD && size && data);
}

static UBYTE read8(struct PCIEIFace* self, APTR p)
{
    CHECK(self == &pci);
    return *(UBYTE*)p;
}

static UWORD read16(struct PCIEIFace* self, APTR p)
{
    CHECK(self == &pci);
    return load16(p);
}

static ULONG read32(struct PCIEIFace* self, APTR p)
{
    CHECK(self == &pci);
    if (p == mmio + 4) {
        return load32(mmio) ? 1 : 2;
    }
    if (p == mmio + 0x2008) {
        return 1;
    }
    return load32(p);
}

static void write8(struct PCIEIFace* self, UBYTE value, APTR p)
{
    CHECK(self == &pci && p == mmio + 20);
    if (!value) {
        if (fail_reset) {
            return;
        }
        operations = 0;
        memset(mmio, 0, sizeof(mmio));
        store16(mmio + 24, 256);
    }
    *(uint8_t*)p = value;
}

static void write32(struct PCIEIFace* self, ULONG value, APTR p)
{
    CHECK(self == &pci);
    store32(p, value);
}

static void write16(struct PCIEIFace* self, UWORD value, APTR p)
{
    CHECK(self == &pci);
    if (p != mmio + 0x1000) {
        store16(p, value);
        return;
    }

    CHECK(!value && mmio[20] == 15 && (command & 4) && (dmas & 1));
    CHECK(load32(mmio + 32) == (ULONG)ring + DMA_OFFSET);

    uint8_t* request = ring + GPU_CTRL_REQUEST;
    uint8_t* response = ring + GPU_CTRL_RESPONSE;
    uint16_t n = load16(ring + GPU_CTRL_AVAIL + 2);
    uint8_t* used = ring + GPU_CTRL_USED;
    unsigned op = load32(request);

    CHECK(operations < sizeof(commands) / sizeof(commands[0]) && op == commands[operations]);
    if (fault == HALT_SUBMIT) {
        return;
    }

    ++operations;
    if (op == 0x100) {
        store32(response, 0x1101);
        store32(response + 32, WIDTH);
        store32(response + 36, HEIGHT);
        store32(response + 40, 1);
    } else if (op == 0x10a) {
        store32(response, 0x1104);
        store32(response + 24, 128);
        uint8_t* edid = response + 32;
        memset(edid, 0, 128);
        memset(edid + 1, 255, 6);
        const uint8_t dtd[18] = {0xd5, 9, 128, 160, 32, 224, 45, 16, 16, 96, 0xa2, 0, 0, 0, 0, 0, 0, 24};
        memcpy(edid + 54, dtd, 18);
        for (unsigned i = 0; i < 127; i++) {
            edid[127] -= edid[i];
        }
    } else {
        CHECK(op >= 0x101 && op <= 0x106);
        if (op == 0x106) {
            CHECK(load32(request + 32) == (ULONG)pixels + DMA_OFFSET && load32(request + 40) == sizeof(pixels) / 2);
        }
        if (op == 0x105) {
            CHECK(dmas == 3);
        }
        if (op == 0x103) {
            CHECK(load32(request + 44) == (operations == 6 ? 1U : 0U));
        }
        store32(response, 0x1100);
    }

    store32(response + 4, 1);
    store32(response + 8, load32(request + 8));
    store32(used + 8 + 8 * ((n - 1) & 1), load32(ring + 24));
    store16(used + 2, n);
}

static struct ExecIFace exec = {.OpenLibrary = openLibrary,
    .CloseLibrary = closeLibrary,
    .GetInterface = getInterface,
    .DropInterface = dropInterface,
    .StartDMA = startDma,
    .EndDMA = endDma,
    .CacheClearE = invalidate};

static struct PCIEIFace pci = {.pci_find_device = findDevice,
    .SetBoardAttrsA = setAttrs,
    .GetBoardAttrsA = getAttrs,
    .pci_read_config_byte = readConfig8,
    .pci_read_config_word = readConfig16,
    .pci_read_config_long = readConfig32,
    .pci_write_config_word = commandWrite,
    .AllocateDMAMemoryForBoard = allocateDma,
    .ReleaseDMAMemoryForBoard = releaseDma,
    .pci_logic_to_physic_addr = translateDma,
    .pci_set_master = enableMaster,
    .pci_inb = read8,
    .pci_inw = read16,
    .pci_inl = read32,
    .pci_outb = write8,
    .pci_outw = write16,
    .pci_outl = write32};

static void testMode(void)
{
    struct LibResolution resolution = {0};
    struct ModeInfo mode = {0};
    ULONG storage;
    struct BoardInfo* info = (struct BoardInfo*)&storage;

    CHECK(!buildVirtioMode(&board.gpu, info, 10, 123, &resolution, &mode, NULL));
    CHECK(!buildVirtioMode(&board.gpu, info, 0, UINT32_MAX, &resolution, &mode, NULL));
    CHECK(buildVirtioMode(&board.gpu, info, 1, 123, &resolution, &mode, NULL));
    CHECK(resolution.BoardInfo == info && resolution.DisplayID == 123 && resolution.Flags == 2);
    CHECK(resolution.Node.ln_Name == (STRPTR)resolution.P96ID && !memcmp(resolution.P96ID, "P96-1:", 6));
    CHECK(!strcmp(resolution.Name, "VirtIO") && resolution.Modes[4] == &mode);
    CHECK(resolution.Width == WIDTH && resolution.Height == HEIGHT && mode.Depth == 32);
    CHECK(mode.Width == WIDTH && mode.Height == HEIGHT && mode.PixelClock == 25170000 && !mode.Flags);
    CHECK(mode.HorTotal == 800 && mode.HorSyncStart == 16 && mode.HorSyncSize == 96);
    CHECK(mode.VerTotal == 525 && mode.VerSyncStart == 10 && mode.VerSyncSize == 2);
}

static void testPanning(void)
{
    const RGBFTYPE format = RGBFB_B8G8R8A8;
    struct VirtioView view;
    UBYTE* back = pixels + sizeof(pixels) / 2;

    CHECK(!virtioPitch(16384, format) && virtioPitch(16383, format) == 65532);
    CHECK(buildVirtioView(&board, back, WIDTH, 0, 0, format, &view));
    CHECK(view.bitmap.data == back && view.bitmap.bus == (ULONG)back + DMA_OFFSET);
    CHECK(view.bitmap.size == sizeof(pixels) / 2 && view.pitch == WIDTH * 4);
    CHECK(!buildVirtioView(&board, back + 4, WIDTH, 0, 0, format, &view));
    CHECK(!buildVirtioView(&board, pixels + 1, WIDTH, 0, 0, format, &view));
    CHECK(!buildVirtioView(&board, pixels, WIDTH, 1, 0, format, &view));
    CHECK(!buildVirtioView(&board, pixels, WIDTH, 0, HEIGHT + 1, format, &view));
    CHECK(!buildVirtioView(&board, pixels, WIDTH, -1, 0, format, &view));
    CHECK(!buildVirtioView(&board, pixels, WIDTH, 0, -1, format, &view));
    CHECK(!buildVirtioView(&board, pixels, WIDTH, 0, 0, RGBFB_R5G6B5, &view));
    CHECK(view.bitmap.data == back && view.bitmap.size == sizeof(pixels) / 2);

    CHECK(buildVirtioView(&board, pixels, WIDTH * 2, WIDTH, HEIGHT, RGBFB_CLUT, &view));
    CHECK(view.indexed && view.pitch == WIDTH * 2 && view.x == WIDTH && view.y == HEIGHT);
    CHECK(!buildVirtioView(&board, pixels, WIDTH, 0, HEIGHT * 7 + 1, RGBFB_CLUT, &view));

    CHECK(buildVirtioView(&board, pixels, WIDTH * 2, WIDTH, 0, format, &view));
    CHECK(!view.indexed);
    CHECK(view.x == WIDTH && !view.y && view.pitch == WIDTH * 8);
    CHECK(buildVirtioView(&board, pixels, WIDTH, 0, HEIGHT, format, &view));
    CHECK(!view.x && view.y == HEIGHT && view.pitch == WIDTH * 4);

    CHECK(buildVirtioView(&board, pixels, WIDTH, 0, 0, format, &view));
    CHECK(gpuShow(&board.gpu, &view.bitmap, view.pitch, view.x, view.y) && operations == 7 && !dmas);
}

int main(void)
{
    static const struct {
        unsigned failure;
        enum VirtioStage stage;
    } failures[] = {{NO_LIBRARY, GPU_LIBRARY}, {NO_INTERFACE, GPU_INTERFACE}, {MISSING, GPU_FIND},
        {CLAIM_DENIED, GPU_CLAIM}, {WRONG_BAR_SIZE, GPU_START}, {QUEUE_DISCONTIGUOUS, GPU_QUEUE},
        {NO_FRAMEBUFFER, GPU_MEMORY}};

    command = INITIAL_COMMAND;
    for (unsigned i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        fault = failures[i].failure;
        CHECK(!openVirtioGpu(&board, &exec) && board.stage == failures[i].stage);
        CHECK(!libraries && !interfaces && !claims && !allocations && !dmas && command == INITIAL_COMMAND);
    }

    fault = NO_EXPANSION;
    CHECK(openVirtioGpu(&board, &exec) && !board.expanded.data);
    struct VirtioView view;
    CHECK(!buildVirtioView(&board, pixels, WIDTH, 0, 0, RGBFB_CLUT, &view));
    CHECK(buildVirtioView(&board, pixels, WIDTH, 0, 0, RGBFB_B8G8R8A8, &view));
    CHECK(closeVirtioGpu(&board) && !libraries && !allocations);

    fault = NORMAL;
    CHECK(openVirtioGpu(&board, &exec) && board.gpu.edid_bytes == 128);
    CHECK(board.timing.htotal == 800 && board.timing.vtotal == 525);
    testMode();
    testPanning();
    CHECK(gpuBlank(&board.gpu) && operations == 8 && !dmas);
    CHECK(closeVirtioGpu(&board) && !libraries);

    // Lost completion followed by a stuck reset. The card must retain
    // all DMA allocations, the PCI claim and the interface until reset.
    CHECK(openVirtioGpu(&board, &exec));
    fault = HALT_SUBMIT;
    CHECK(!gpuShow(&board.gpu, &board.memory, WIDTH * 4, 0, 0) && dmas);
    fail_reset = true;
    CHECK(!closeVirtioGpu(&board) && !(command & 4) && allocations == 3 && claims && dmas && libraries);
    CHECK(!openVirtioGpu(&board, &exec));

    fail_reset = false;
    CHECK(closeVirtioGpu(&board) && !libraries && !dmas && !allocations && !claims);
    return 0;
}
