/* SPDX-License-Identifier: MPL-2.0 */
#include "hardware.h"
#include "queue.h"

#include <libraries/pcitags.h>
#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/pcie.h>

enum {
    QUEUE_ALLOCATION = GPU_QUEUE_BYTES + GPU_QUEUE_ALIGN - 1,
    PCI_COMMAND = 4,
    PCI_MEMORY = 2,
    PCI_MASTER = 4,
    PCI_NO_INTX = 0x400
};

static uint32_t readConfig(void* context, unsigned offset, unsigned width)
{
    struct VirtioCard* card = context;
    struct Library* PCIEBase = card->pci;

    if (width == 1) {
        return pci_read_config_byte(offset, card->device);
    }
    if (width == 2) {
        return pci_read_config_word(offset, card->device);
    }

    return pci_read_config_long(offset, card->device);
}

static uintptr_t mapBar(void* context, unsigned bar, uint32_t offset, uint32_t length)
{
    struct VirtioCard* card = context;
    struct Library* PCIEBase = card->pci;

    if (!card->bars[bar]) {
        ULONG address = 0, size = 0, flags = 0;
        struct TagItem attributes[] = {{PRM_MemoryAddr0 + bar, (ULONG)&address}, {PRM_MemorySize0 + bar, (ULONG)&size},
            {PRM_MemoryFlags0 + bar, (ULONG)&flags}, {TAG_DONE, 0}};

        if (GetBoardAttrsA(card->device, attributes) != 3 || !address || !size || (flags & 1)) {
            return 0;
        }

        ULONG bus = (ULONG)pci_logic_to_physic_addr((APTR)address, card->device);
        if (!bus || !(card->bars[bar] = ObtainPCIRegion(card->device, bus, size))) {
            return 0;
        }
        card->lengths[bar] = size;
    }

    if (offset > card->lengths[bar] || length > card->lengths[bar] - offset) {
        return 0;
    }

    return (uintptr_t)(card->bars[bar] + offset);
}

static uint32_t readRegister(void* context, uintptr_t address, unsigned width)
{
    struct VirtioCard* card = context;
    struct Library* PCIEBase = card->pci;

    if (width == 1) {
        return pci_inb((APTR)address);
    }
    if (width == 2) {
        return pci_inw((APTR)address);
    }

    return pci_inl((APTR)address);
}

static void writeRegister(void* context, uintptr_t address, unsigned width, uint32_t value)
{
    struct VirtioCard* card = context;
    struct Library* PCIEBase = card->pci;

    if (width == 1) {
        pci_outb(value, (APTR)address);
    } else if (width == 2) {
        pci_outw(value, (APTR)address);
    } else {
        pci_outl(value, (APTR)address);
    }
}

static bool enableMaster(void* context)
{
    struct VirtioCard* card = context;
    struct Library* PCIEBase = card->pci;

    return pci_set_master(card->device) && (pci_read_config_word(PCI_COMMAND, card->device) & PCI_MASTER);
}

static bool publish(void* context, const struct GpuBuffer* memory)
{
    struct VirtioCard* card = context;
    struct ExecBase* SysBase = card->exec;
    ULONG length = memory->size;
    ULONG flags = memory->data == card->gpu.queue.data ? 0 : DMA_ReadFromRAM;

    CachePreDMA(memory->data, &length, flags);
    if (length != memory->size) {
        CachePostDMA(memory->data, &length, flags);
        return false;
    }
    return true;
}

static bool collect(void* context, const struct GpuBuffer* queue)
{
    struct VirtioCard* card = context;
    struct ExecBase* SysBase = card->exec;

    // The device owns these lines. Invalidate the used ring while polling
    // and the response after the device publishes its new used index.
    CacheClearE(queue->data + GPU_CTRL_USED, GPU_QUEUE_ALIGN, CACRF_ClearD);
    if (load16(queue->data + GPU_CTRL_USED + 2) == card->gpu.index) {
        CacheClearE(queue->data + GPU_CTRL_RESPONSE, GPU_QUEUE_BYTES - GPU_CTRL_RESPONSE, CACRF_ClearD);
    }
    return true;
}

static void finish(void* context, const struct GpuBuffer* memory)
{
    struct VirtioCard* card = context;
    struct ExecBase* SysBase = card->exec;
    ULONG length = memory->size;
    ULONG flags = memory->data == card->gpu.queue.data ? 0 : DMA_ReadFromRAM;

    CachePostDMA(memory->data, &length, flags);
}

static ULONG busAddress(struct VirtioCard* card, UBYTE* data, ULONG size)
{
    struct Library* PCIEBase = card->pci;
    ULONG start = (ULONG)pci_logic_to_physic_addr(data, card->device);

    if (!start || size - 1 > ~0UL - start ||
        (ULONG)pci_logic_to_physic_addr(data + size - 1, card->device) != start + size - 1) {
        return 0;
    }
    return start;
}

BOOL closeHardware(struct VirtioCard* card)
{
    struct Library* PCIEBase = card->pci;

    if (!gpuReset(&card->gpu)) {
        // Keep the claim and allocations until the device confirms reset.
        pci_write_config_word(
            PCI_COMMAND, (card->saved_command | PCI_MEMORY | PCI_NO_INTX) & ~PCI_MASTER, card->device);
        return FALSE;
    }

    if (card->memory.data) {
        ReleaseDMAMemoryForBoard(card->device, card->memory.data, card->memory.size);
        card->memory.data = NULL;
    }

    if (card->queue_allocation) {
        ReleaseDMAMemoryForBoard(card->device, card->queue_allocation, QUEUE_ALLOCATION);
        card->queue_allocation = NULL;
    }

    for (unsigned i = 0; i < 6; ++i) {
        if (card->bars[i]) {
            ReleasePCIRegion(card->device, card->bars[i]);
            card->bars[i] = NULL;
        }
    }

    pci_write_config_word(PCI_COMMAND, card->saved_command, card->device);
    struct TagItem release[] = {{PRM_BoardOwner, 0}, {TAG_DONE, 0}};
    if (!SetBoardAttrsA(card->device, release)) {
        return FALSE;
    }
    card->device = NULL;
    return TRUE;
}

BOOL openHardware(struct VirtioCard* card, struct Library* PCIEBase, struct pci_dev* device)
{
    card->owner.ln_Name = LIBRARY_NAME;
    struct TagItem claim[] = {{PRM_BoardOwner, (ULONG)&card->owner}, {TAG_DONE, 0}};
    if (!SetBoardAttrsA(device, claim)) {
        return FALSE;
    }

    card->device = device;
    card->pci = PCIEBase;
    card->saved_command = pci_read_config_word(PCI_COMMAND, device);
    UWORD command = (card->saved_command | PCI_MEMORY | PCI_NO_INTX) & ~PCI_MASTER;
    pci_write_config_word(PCI_COMMAND, command, device);

    if (pci_read_config_word(PCI_COMMAND, device) != command) {
        goto failed;
    }

    card->queue_allocation = AllocateDMAMemoryForBoard(device, QUEUE_ALLOCATION, MEM_NONCACHEABLE);
    if (!card->queue_allocation) {
        goto failed;
    }

    ULONG bus = busAddress(card, card->queue_allocation, QUEUE_ALLOCATION);
    ULONG adjustment = (0UL - bus) & (GPU_QUEUE_ALIGN - 1);
    struct GpuBuffer queue = {card->queue_allocation + adjustment, bus + adjustment, GPU_QUEUE_BYTES};
    const struct GpuBus io = {
        card, readConfig, mapBar, readRegister, writeRegister, enableMaster, publish, collect, finish};

    if (!bus || !gpuStart(&card->gpu, &io, &queue) || !gpuTiming(&card->gpu, &card->timing)) {
        goto failed;
    }

    // One front buffer and space for P96 offscreen bitmaps. The timing
    // descriptor bounds both dimensions to 12 bits.
    ULONG size = card->gpu.width * card->gpu.height * 8;
    card->memory.data = AllocateDMAMemoryForBoard(device, size, MEM_NONCACHEABLE);
    card->memory.size = size;
    if (!card->memory.data || !(card->memory.bus = busAddress(card, card->memory.data, size))) {
        goto failed;
    }

    return TRUE;

failed:
    closeHardware(card);
    return FALSE;
}
