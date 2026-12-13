/* SPDX-License-Identifier: MPL-2.0 */
#include "os4/pci.h"

#include <exec/exec.h>
#include <interfaces/exec.h>
#include <interfaces/pcie.h>
#include <libraries/pcitags.h>

enum {
    QUEUE_ALLOCATION = GPU_QUEUE_BYTES + GPU_QUEUE_ALIGN - 1,
    PCI_COMMAND = 4,
    PCI_MEMORY = 2,
    PCI_MASTER = 4,
    PCI_NO_INTX = 0x400
};

static uint32_t readConfig(void* context, unsigned offset, unsigned width)
{
    struct VirtioPci* card = context;
    struct PCIEIFace* pci = card->pci;

    if (width == 1) {
        return pci->pci_read_config_byte(offset, card->device);
    }
    if (width == 2) {
        return pci->pci_read_config_word(offset, card->device);
    }

    return pci->pci_read_config_long(offset, card->device);
}

static uintptr_t mapBar(void* context, unsigned bar, uint32_t offset, uint32_t length)
{
    struct VirtioPci* card = context;
    struct PCIEIFace* pci = card->pci;

    if (!card->bars[bar]) {
        ULONG address = 0, size = 0, flags = 0;
        struct TagItem attributes[] = {{PRM_MemoryAddr0 + bar, (ULONG)&address}, {PRM_MemorySize0 + bar, (ULONG)&size},
            {PRM_MemoryFlags0 + bar, (ULONG)&flags}, {TAG_DONE, 0}};

        if (pci->GetBoardAttrsA(card->device, attributes) != 3 || !address || !size || (flags & 1)) {
            return 0;
        }

        // PRM_MemoryAddr returns the CPU mapping. The bus address of a
        // 64-bit BAR need not fit the 32-bit ObtainPCIRegion interface.
        if (size - 1 > ~0UL - address) {
            return 0;
        }
        card->bars[bar] = (UBYTE*)address;
        card->lengths[bar] = size;
    }

    if (offset > card->lengths[bar] || length > card->lengths[bar] - offset) {
        return 0;
    }

    return (uintptr_t)(card->bars[bar] + offset);
}

static uint32_t readRegister(void* context, uintptr_t address, unsigned width)
{
    struct VirtioPci* card = context;
    struct PCIEIFace* pci = card->pci;

    if (width == 1) {
        return pci->pci_inb((APTR)address);
    }
    if (width == 2) {
        return pci->pci_inw((APTR)address);
    }

    return pci->pci_inl((APTR)address);
}

static void writeRegister(void* context, uintptr_t address, unsigned width, uint32_t value)
{
    struct VirtioPci* card = context;
    struct PCIEIFace* pci = card->pci;

    if (width == 1) {
        pci->pci_outb(value, (APTR)address);
    } else if (width == 2) {
        pci->pci_outw(value, (APTR)address);
    } else {
        pci->pci_outl(value, (APTR)address);
    }
}

static bool enableMaster(void* context)
{
    struct VirtioPci* card = context;
    struct PCIEIFace* pci = card->pci;

    return pci->pci_set_master(card->device) && (pci->pci_read_config_word(PCI_COMMAND, card->device) & PCI_MASTER);
}

static ULONG busAddress(struct VirtioPci* card, UBYTE* data, ULONG size)
{
    struct PCIEIFace* pci = card->pci;
    ULONG start = (ULONG)pci->pci_logic_to_physic_addr(data, card->device);

    if (!start || size - 1 > ~0UL - start ||
        (ULONG)pci->pci_logic_to_physic_addr(data + size - 1, card->device) != start + size - 1) {
        return 0;
    }
    return start;
}

bool closeVirtioGpu(struct VirtioPci* card)
{
    struct ExecIFace* exec = card->dma.exec;
    struct PCIEIFace* pci = card->pci;
    struct pci_dev* device = card->device;

    if (device) {
        if (!gpuReset(&card->gpu)) {
            // Retain every mapping and the claim until the device confirms reset.
            UWORD command = (card->saved_command | PCI_MEMORY | PCI_NO_INTX) & ~PCI_MASTER;
            pci->pci_write_config_word(PCI_COMMAND, command, device);
            return false;
        }

        if (card->expanded.data) {
            pci->ReleaseDMAMemoryForBoard(device, card->expanded.data, card->expanded.size);
            card->expanded.data = NULL;
        }

        if (card->memory.data) {
            pci->ReleaseDMAMemoryForBoard(device, card->memory.data, card->memory.size);
            card->memory.data = NULL;
        }

        if (card->queue_allocation) {
            pci->ReleaseDMAMemoryForBoard(device, card->queue_allocation, QUEUE_ALLOCATION);
            card->queue_allocation = NULL;
        }

        for (unsigned i = 0; i < 6; ++i) {
            card->bars[i] = NULL;
            card->lengths[i] = 0;
        }

        if (card->saved_command != UINT16_MAX) {
            pci->pci_write_config_word(PCI_COMMAND, card->saved_command, device);
        }

        struct TagItem release[] = {{PRM_BoardOwner, 0}, {TAG_DONE, 0}};
        if (!pci->SetBoardAttrsA(device, release)) {
            return false;
        }
        card->device = NULL;
    }

    if (pci) {
        exec->DropInterface((struct Interface*)pci);
        card->pci = NULL;
    }
    if (card->library) {
        exec->CloseLibrary(card->library);
        card->library = NULL;
    }

    return true;
}

static bool startBoard(struct VirtioPci* card)
{
    struct PCIEIFace* pci = card->pci;
    struct pci_dev* device = card->device;

    card->stage = GPU_COMMAND;
    card->saved_command = pci->pci_read_config_word(PCI_COMMAND, device);
    if (card->saved_command == UINT16_MAX) {
        return false;
    }

    UWORD command = (card->saved_command | PCI_MEMORY | PCI_NO_INTX) & ~PCI_MASTER;
    pci->pci_write_config_word(PCI_COMMAND, command, device);
    if (pci->pci_read_config_word(PCI_COMMAND, device) != command) {
        return false;
    }

    card->stage = GPU_QUEUE;
    card->queue_allocation = pci->AllocateDMAMemoryForBoard(device, QUEUE_ALLOCATION, MEM_NONCACHEABLE);
    if (!card->queue_allocation) {
        return false;
    }

    ULONG bus = busAddress(card, card->queue_allocation, QUEUE_ALLOCATION);
    if (!bus) {
        return false;
    }

    ULONG adjustment = (0UL - bus) & (GPU_QUEUE_ALIGN - 1);
    struct GpuBuffer queue = {card->queue_allocation + adjustment, bus + adjustment, GPU_QUEUE_BYTES};
    const struct GpuBus io = {card, readConfig, mapBar, readRegister, writeRegister, enableMaster, publishGpuDma,
        collectGpuDma, finishGpuDma};

    card->stage = GPU_START;
    if (!gpuStart(&card->gpu, &io, &queue)) {
        return false;
    }

    card->stage = GPU_TIMING;
    if (!gpuTiming(&card->gpu, &card->timing)) {
        return false;
    }

    // One front buffer and space for offscreen bitmaps. EDID bounds the dimensions to 12 bits.
    card->stage = GPU_MEMORY;
    ULONG size = card->gpu.width * card->gpu.height * 8;
    card->memory.data = pci->AllocateDMAMemoryForBoard(device, size, MEM_NONCACHEABLE);
    if (!card->memory.data) {
        return false;
    }

    card->memory.size = size;
    card->memory.bus = busAddress(card, card->memory.data, size);
    if (!card->memory.bus) {
        return false;
    }

    // Keep the conversion surface outside RTG's bitmap allocator. If a
    // second contiguous allocation fails, direct scanout is still usable.
    ULONG frame = size / 2;
    UBYTE* data = pci->AllocateDMAMemoryForBoard(device, frame, MEM_NONCACHEABLE);
    if (data) {
        ULONG bus = busAddress(card, data, frame);
        if (bus) {
            card->expanded = (struct GpuBuffer){data, bus, frame};
        } else {
            pci->ReleaseDMAMemoryForBoard(device, data, frame);
        }
    }

    return true;
}

bool openVirtioGpu(struct VirtioPci* card, struct ExecIFace* exec)
{
    if (card->library) {
        return false;
    }

    card->dma.exec = exec;
    card->dma.gpu = &card->gpu;
    card->stage = GPU_LIBRARY;
    card->library = exec->OpenLibrary("pcie.library", 2);
    if (!card->library) {
        return false;
    }

    card->stage = GPU_INTERFACE;
    card->pci = (struct PCIEIFace*)exec->GetInterface(card->library, "main", 1, NULL);
    if (card->pci) {
        card->stage = GPU_FIND;
        card->owner.ln_Name = "virtiogfx.card";
        struct TagItem claim[] = {{PRM_BoardOwner, (ULONG)&card->owner}, {TAG_DONE, 0}};
        struct pci_dev* device = NULL;

        while ((device = card->pci->pci_find_device(VIRTIO_VENDOR, VIRTIO_GPU, device))) {
            card->stage = GPU_CLAIM;
            if (card->pci->SetBoardAttrsA(device, claim)) {
                card->device = device;
                if (startBoard(card)) {
                    card->stage = GPU_OPEN;
                    return true;
                }
                break;
            }
        }
    }

    closeVirtioGpu(card);
    return false;
}
