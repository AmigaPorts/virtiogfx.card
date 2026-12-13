/* SPDX-License-Identifier: MPL-2.0 */
#include "os4/dma.h"

#include <exec/execbase.h>
#include <interfaces/exec.h>

bool publishGpuDma(void* context, const struct GpuBuffer* memory)
{
    struct GpuDma* dma = context;
    ULONG flags = memory->data == dma->gpu->queue.data ? 0 : DMAF_ReadFromRAM;

    return dma->exec->StartDMA(memory->data, memory->size, flags) != 0;
}

bool collectGpuDma(void* context, const struct GpuBuffer* memory)
{
    struct GpuDma* dma = context;

    dma->exec->CacheClearE(memory->data, memory->size, CACRF_InvalidateD);
    return true;
}

void finishGpuDma(void* context, const struct GpuBuffer* memory)
{
    struct GpuDma* dma = context;
    ULONG flags = memory->data == dma->gpu->queue.data ? 0 : DMAF_NoModify;

    dma->exec->EndDMA(memory->data, memory->size, flags);
}
