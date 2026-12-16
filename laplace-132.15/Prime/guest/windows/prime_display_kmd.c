/* REVERSE Prime C08 display-only miniport. This package is an alternative to
 * ReversePrimeRender and ReversePrimeGpu for the same PCI function. Windows
 * renders through its software adapter; this miniport presents that surface
 * through an independently owned C08 scanout and never claims 3D acceleration.
 */
#include <ntddk.h>
#include <dispmprt.h>
#include "gpu_pci_registers.h"
#include "prime_display_blit.h"
#include "prime_display_dma.h"

/* Opt in only after building/testing this package with the Windows WDK. */
#ifndef PRIME_DISPLAY_DMA_PRESENT
#define PRIME_DISPLAY_DMA_PRESENT 0
#endif

#define PRIME_DISPLAY_TAG 'dPwR'
#define PRIME_DISPLAY_METADATA_LIMIT (1024u * 1024u)

typedef struct PrimeDisplayAdapter {
    DXGKRNL_INTERFACE dxgk;
    KMUTEX lock;
    PUCHAR bar, framebuffer;
    DXGK_DISPLAY_INFORMATION display;
    PrimeDisplaySurface shadow;
#if PRIME_DISPLAY_DMA_PRESENT
    PMDL shadow_mdl, present_mdl;
    PUCHAR present_dma;
    UINT64 present_physical;
    PrimeDisplayDamage damage;
#endif
    BOOLEAN owned, started, powered, monitor_powered, path_powered, visible, committed, full_frame, system_display;
} PrimeDisplayAdapter;

static VOID prime_display_lock(PrimeDisplayAdapter* gpu) {
    KeWaitForSingleObject(&gpu->lock, Executive, KernelMode, FALSE, NULL);
}
static VOID prime_display_unlock(PrimeDisplayAdapter* gpu) { KeReleaseMutex(&gpu->lock, FALSE); }

static VOID prime_display_write_row(void* context, uint32_t x, uint32_t y,
                                    const uint8_t* pixels, uint32_t bytes) {
    PrimeDisplayAdapter* gpu = context;
    WRITE_REGISTER_BUFFER_ULONG((volatile ULONG*)(gpu->framebuffer + (SIZE_T)y * gpu->display.Pitch + (SIZE_T)x * 4),
                                (PULONG)pixels, bytes / sizeof(ULONG));
}
#if PRIME_DISPLAY_DMA_PRESENT
static VOID prime_display_dma_release(PrimeDisplayAdapter* gpu) {
    /* All submissions complete synchronously while the adapter lock is held;
     * release cannot race a host read of either MDL's backing pages. */
    if (gpu->present_mdl) IoFreeMdl(gpu->present_mdl);
    if (gpu->shadow_mdl) IoFreeMdl(gpu->shadow_mdl);
    if (gpu->present_dma) MmFreeContiguousMemory(gpu->present_dma);
    gpu->present_mdl = gpu->shadow_mdl = NULL;
    gpu->present_dma = NULL;
    gpu->present_physical = 0;
}
static VOID prime_display_dma_initialize(PrimeDisplayAdapter* gpu) {
    if (gpu->present_dma || !gpu->owned || !gpu->bar || !gpu->shadow.pixels ||
        PAGE_SIZE != RWGPU_PAGE_BYTES || !prime_display_surface_valid(&gpu->shadow) ||
        gpu->shadow.bytes > RWGPU_SCANOUT_BAR_BYTES ||
        !(rwgpu_read(gpu->bar, RWGPU_REG_CAPS) & RWGPU_CAP_PRESENT_RAM) ||
        !rwgpu_read(gpu->bar, RWGPU_REG_BUS_MASTER)) return;
    const ULONG pages = (ULONG)ADDRESS_AND_SIZE_TO_SPAN_PAGES(gpu->shadow.pixels, gpu->shadow.bytes);
    const ULONG descriptor_bytes = rwgpu_present_ram_descriptor_bytes(pages, RWGPU_PRESENT_RAM_MAX_RECTS);
    if (!descriptor_bytes || descriptor_bytes > RWGPU_PRESENT_RAM_DESCRIPTOR_BYTES) return;
    /* This virtual C08 command accepts guest physical page numbers, not DMA
     * addresses from an arbitrary PCI/IOMMU adapter. Nonpaged MDLs describe
     * stable driver-owned shadow/descriptor storage; the shadow is scattered. */
    gpu->shadow_mdl = IoAllocateMdl(gpu->shadow.pixels, (ULONG)gpu->shadow.bytes, FALSE, FALSE, NULL);
    if (!gpu->shadow_mdl) goto failed;
    MmBuildMdlForNonPagedPool(gpu->shadow_mdl);
    PHYSICAL_ADDRESS low = {0}, high, boundary = {0};
    high.QuadPart = MAXLONGLONG;
    gpu->present_dma = MmAllocateContiguousMemorySpecifyCache(descriptor_bytes,
        low, high, boundary, MmCached);
    if (!gpu->present_dma) goto failed;
    RtlZeroMemory(gpu->present_dma, descriptor_bytes);
    gpu->present_mdl = IoAllocateMdl(gpu->present_dma, descriptor_bytes, FALSE, FALSE, NULL);
    if (!gpu->present_mdl) goto failed;
    MmBuildMdlForNonPagedPool(gpu->present_mdl);
    gpu->present_physical = ((UINT64)MmGetMdlPfnArray(gpu->present_mdl)[0] << PAGE_SHIFT) +
        MmGetMdlByteOffset(gpu->present_mdl);
    RwGpuPresentRam* job = (RwGpuPresentRam*)gpu->present_dma;
    job->version = RWGPU_PRESENT_RAM_VERSION;
    job->width = gpu->shadow.width; job->height = gpu->shadow.height; job->pitch = gpu->shadow.pitch;
    job->surface_bytes = (ULONG)gpu->shadow.bytes;
    job->first_page_offset = MmGetMdlByteOffset(gpu->shadow_mdl);
    job->pages = pages;
    UINT64* addresses = (UINT64*)(job + 1);
    for (ULONG i = 0; i < job->pages; ++i)
        addresses[i] = (UINT64)MmGetMdlPfnArray(gpu->shadow_mdl)[i] << PAGE_SHIFT;
    return;
failed:
    prime_display_dma_release(gpu);
}
static BOOLEAN prime_display_dma_flush(PrimeDisplayAdapter* gpu) {
    RwGpuPresentRam* job = (RwGpuPresentRam*)gpu->present_dma;
    RwGpuPresentRect* rects = (RwGpuPresentRect*)(gpu->present_dma + sizeof(*job) + job->pages * sizeof(UINT64));
    job->rects = prime_display_damage_rectangles(&gpu->damage, gpu->shadow.height,
        rects, RWGPU_PRESENT_RAM_MAX_RECTS);
    if (!job->rects) return TRUE;
    const ULONG bytes = rwgpu_present_ram_descriptor_bytes(job->pages, job->rects);
    if (!bytes) return FALSE;
    /* The ticket's MMIO completion is the lifetime fence. Neither the
     * descriptor nor shadow may be reused by another present before it. */
    KeMemoryBarrier();
    NTSTATUS status = rwgpu_submit(gpu->bar, RWGPU_PRESENT_RAM, gpu->present_physical, 0, bytes);
    KeMemoryBarrier();
    return NT_SUCCESS(status);
}
#endif

static VOID prime_display_black(PrimeDisplayAdapter* gpu) {
    if (!gpu->framebuffer || !gpu->shadow.pixels) return;
    RtlZeroMemory(gpu->shadow.pixels, gpu->shadow.bytes);
    const PrimeDisplayRect all = {0, 0, (int32_t)gpu->display.Width, (int32_t)gpu->display.Height};
    prime_display_flush_rect(&gpu->shadow, &all, prime_display_write_row, gpu);
    gpu->full_frame = TRUE;
}
/* The aperture stays mapped in full so a POST handoff can describe and clear
 * the active GOP mode even when it changed while C08 owned its private display. */
static NTSTATUS prime_display_read_mode(PrimeDisplayAdapter* gpu, PDXGK_DISPLAY_INFORMATION out,
                                        BOOLEAN require_supported) {
    const UINT width = rwgpu_read(gpu->bar, RWGPU_REG_MODE_WIDTH);
    const UINT height = rwgpu_read(gpu->bar, RWGPU_REG_MODE_HEIGHT);
    const UINT pitch = rwgpu_read(gpu->bar, RWGPU_REG_MODE_PITCH);
    const UINT format = rwgpu_read(gpu->bar, RWGPU_REG_SCANOUT_FORMAT);
    if (!width || !height || width > UINT32_MAX / 4 || pitch < width * 4 || (pitch & 3) ||
        (UINT64)pitch * height > RWGPU_SCANOUT_BAR_BYTES || format != RWGPU_SCANOUT_BGRX8888 ||
        (require_supported && (width > RWGPU_MAX_WIDTH || height > RWGPU_MAX_HEIGHT)))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    RtlZeroMemory(out, sizeof(*out));
    out->Width = width; out->Height = height; out->Pitch = pitch;
    out->ColorFormat = D3DDDIFMT_A8R8G8B8;
    out->PhysicAddress = gpu->display.PhysicAddress;
    out->TargetId = 0;
    return STATUS_SUCCESS;
}
static VOID prime_display_black_mode(PrimeDisplayAdapter* gpu, const DXGK_DISPLAY_INFORMATION* mode) {
    ULONG zero[64] = {0};
    for (UINT y = 0; y < mode->Height; ++y) {
        for (UINT x = 0; x < mode->Width;) {
            const UINT remaining = mode->Width - x;
            const UINT columns = remaining < (UINT)RTL_NUMBER_OF(zero) ? remaining : (UINT)RTL_NUMBER_OF(zero);
            WRITE_REGISTER_BUFFER_ULONG((volatile ULONG*)(gpu->framebuffer + (SIZE_T)y * mode->Pitch + (SIZE_T)x * 4),
                                        zero, columns);
            x += columns;
        }
    }
}
static VOID prime_display_release(PrimeDisplayAdapter* gpu) {
    gpu->started = gpu->committed = gpu->visible = gpu->system_display = FALSE;
    if (gpu->framebuffer) {
        gpu->dxgk.DxgkCbUnmapMemory(gpu->dxgk.DeviceHandle, gpu->framebuffer);
        gpu->framebuffer = NULL;
    }
    if (gpu->owned && gpu->bar) {
        (void)rwgpu_submit(gpu->bar, RWGPU_DISPLAY_RELEASE, 0, 0, 0);
        gpu->owned = FALSE;
    }
    if (gpu->bar) {
        gpu->dxgk.DxgkCbUnmapMemory(gpu->dxgk.DeviceHandle, gpu->bar);
        gpu->bar = NULL;
    }
#if PRIME_DISPLAY_DMA_PRESENT
    prime_display_dma_release(gpu);
#endif
    if (gpu->shadow.pixels) ExFreePoolWithTag(gpu->shadow.pixels, PRIME_DISPLAY_TAG);
    RtlZeroMemory(&gpu->shadow, sizeof(gpu->shadow));
    gpu->powered = gpu->monitor_powered = gpu->path_powered = FALSE;
}
static NTSTATUS prime_display_add(PDEVICE_OBJECT physical, PVOID* context) {
    UNREFERENCED_PARAMETER(physical);
    if (!context) return STATUS_INVALID_PARAMETER;
    PrimeDisplayAdapter* gpu = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*gpu), PRIME_DISPLAY_TAG);
    if (!gpu) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(gpu, sizeof(*gpu));
    KeInitializeMutex(&gpu->lock, 0);
    *context = gpu;
    return STATUS_SUCCESS;
}
static NTSTATUS prime_display_map(PrimeDisplayAdapter* gpu, PCM_RESOURCE_LIST resources) {
    if (!resources || resources->Count != 1) return STATUS_DEVICE_CONFIGURATION_ERROR;
    const CM_PARTIAL_RESOURCE_LIST* list = &resources->List[0].PartialResourceList;
    const CM_PARTIAL_RESOURCE_DESCRIPTOR* control = NULL;
    const CM_PARTIAL_RESOURCE_DESCRIPTOR* scanout = NULL;
    for (ULONG i = 0; i < list->Count; ++i) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR* r = list->PartialDescriptors + i;
        if (r->Type != CmResourceTypeMemory) continue;
        if (r->u.Memory.Length == RWGPU_BAR_BYTES) {
            if (control) return STATUS_DEVICE_CONFIGURATION_ERROR;
            control = r;
        }
        if (r->u.Memory.Length == RWGPU_SCANOUT_BAR_BYTES) {
            if (scanout) return STATUS_DEVICE_CONFIGURATION_ERROR;
            scanout = r;
        }
    }
    if (!control || !scanout) return STATUS_DEVICE_CONFIGURATION_ERROR;
    PVOID mapped = NULL;
    NTSTATUS status = gpu->dxgk.DxgkCbMapMemory(gpu->dxgk.DeviceHandle, control->u.Memory.Start,
        control->u.Memory.Length, FALSE, FALSE, MmNonCached, &mapped);
    if (!NT_SUCCESS(status)) return status;
    gpu->bar = mapped;
    if (!gpu->bar || rwgpu_read(gpu->bar, RWGPU_REG_MAGIC) != RWGPU_MAGIC ||
        rwgpu_read(gpu->bar, RWGPU_REG_ABI) != RWGPU_ABI ||
        !(rwgpu_read(gpu->bar, RWGPU_REG_CAPS) & RWGPU_CAP_SCANOUT))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* Query the POST handoff when available, but do not draw through its
     * address: C08 can be a non-POST adapter. DISPLAY_ACQUIRE allocates a
     * separate scanout, so BasicDisplay's GOP memory remains independent. */
    DXGK_DISPLAY_INFORMATION post = {0};
    if (gpu->dxgk.DxgkCbAcquirePostDisplayOwnership)
        (void)gpu->dxgk.DxgkCbAcquirePostDisplayOwnership(gpu->dxgk.DeviceHandle, &post);
    status = rwgpu_submit(gpu->bar, RWGPU_DISPLAY_ACQUIRE, 0, 0, 0);
    gpu->owned = rwgpu_read(gpu->bar, RWGPU_REG_DISPLAY_OWNED) == 1;
    if (!NT_SUCCESS(status)) return status;
    if (!gpu->owned) return STATUS_DEVICE_DATA_ERROR;
    gpu->display.PhysicAddress = scanout->u.Memory.Start;
    DXGK_DISPLAY_INFORMATION mode;
    status = prime_display_read_mode(gpu, &mode, TRUE);
    if (!NT_SUCCESS(status)) return status;
    gpu->display = mode;
    gpu->shadow.width = mode.Width;
    gpu->shadow.height = mode.Height;
    gpu->shadow.pitch = mode.Pitch;
    gpu->shadow.bytes = (SIZE_T)mode.Pitch * mode.Height;
    gpu->shadow.pixels = ExAllocatePoolWithTag(NonPagedPoolNx, gpu->shadow.bytes, PRIME_DISPLAY_TAG);
    if (!gpu->shadow.pixels) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(gpu->shadow.pixels, gpu->shadow.bytes);
    mapped = NULL;
    status = gpu->dxgk.DxgkCbMapMemory(gpu->dxgk.DeviceHandle, scanout->u.Memory.Start,
        RWGPU_SCANOUT_BAR_BYTES, FALSE, FALSE, MmNonCached, &mapped);
    if (!NT_SUCCESS(status)) return status;
    gpu->framebuffer = mapped;
#if PRIME_DISPLAY_DMA_PRESENT
    if (gpu->framebuffer) prime_display_dma_initialize(gpu);
#endif
    return gpu->framebuffer ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}
static NTSTATUS prime_display_start(PVOID context, PDXGK_START_INFO start, PDXGKRNL_INTERFACE dxgk,
                                     PULONG sources, PULONG children) {
    UNREFERENCED_PARAMETER(start);
    if (!dxgk || !sources || !children) return STATUS_INVALID_PARAMETER;
    *sources = *children = 0;
    PrimeDisplayAdapter* gpu = context;
    DXGK_DEVICE_INFO info = {0};
    NTSTATUS status = dxgk->DxgkCbGetDeviceInformation(dxgk->DeviceHandle, &info);
    if (!NT_SUCCESS(status)) return status;
    prime_display_lock(gpu);
    if (gpu->started) { prime_display_unlock(gpu); return STATUS_INVALID_DEVICE_STATE; }
    gpu->dxgk = *dxgk;
    status = prime_display_map(gpu, info.TranslatedResourceList);
    if (NT_SUCCESS(status)) {
        gpu->started = gpu->powered = gpu->monitor_powered = gpu->path_powered = gpu->visible = TRUE;
        gpu->full_frame = TRUE;
        *sources = *children = 1;
    } else {
        prime_display_release(gpu);
    }
    prime_display_unlock(gpu);
    return status;
}
static NTSTATUS prime_display_stop(PVOID context) {
    PrimeDisplayAdapter* gpu = context;
    prime_display_lock(gpu);
    prime_display_release(gpu);
    prime_display_unlock(gpu);
    return STATUS_SUCCESS;
}
static NTSTATUS prime_display_remove(PVOID context) {
    prime_display_stop(context);
    ExFreePoolWithTag(context, PRIME_DISPLAY_TAG);
    return STATUS_SUCCESS;
}
static NTSTATUS prime_display_power(PVOID context, ULONG uid, DEVICE_POWER_STATE state, POWER_ACTION action) {
    UNREFERENCED_PARAMETER(action);
    if (uid != 0 && uid != DISPLAY_ADAPTER_HW_ID) return STATUS_INVALID_PARAMETER;
    if (state < PowerDeviceD0 || state > PowerDeviceD3) return STATUS_INVALID_PARAMETER;
    PrimeDisplayAdapter* gpu = context;
    prime_display_lock(gpu);
    NTSTATUS status = STATUS_SUCCESS;
    if (uid == DISPLAY_ADAPTER_HW_ID && state == PowerDeviceD0) {
        /* A VM/device reset can destroy host ownership while this structure
         * remains resident. A Windows POST query alone cannot reacquire C08. */
        gpu->powered = FALSE;
        if (!gpu->started || !gpu->bar || !gpu->framebuffer) status = STATUS_DEVICE_NOT_READY;
        else {
            DXGK_DISPLAY_INFORMATION post = {0}, mode = {0};
            if (gpu->dxgk.DxgkCbAcquirePostDisplayOwnership)
                (void)gpu->dxgk.DxgkCbAcquirePostDisplayOwnership(gpu->dxgk.DeviceHandle, &post);
            status = rwgpu_submit(gpu->bar, RWGPU_DISPLAY_ACQUIRE, 0, 0, 0);
            gpu->owned = rwgpu_read(gpu->bar, RWGPU_REG_DISPLAY_OWNED) == 1;
            if (NT_SUCCESS(status) && !gpu->owned) status = STATUS_DEVICE_DATA_ERROR;
            if (NT_SUCCESS(status)) status = prime_display_read_mode(gpu, &mode, TRUE);
            if (NT_SUCCESS(status) && (mode.Width != gpu->display.Width || mode.Height != gpu->display.Height ||
                                      mode.Pitch != gpu->display.Pitch || mode.ColorFormat != gpu->display.ColorFormat))
                status = STATUS_DEVICE_CONFIGURATION_ERROR;
            if (NT_SUCCESS(status)) {
                gpu->powered = TRUE;
#if PRIME_DISPLAY_DMA_PRESENT
                /* A prior allocation failure, disabled bus master or device
                 * reset may have selected BAR presentation. Retry once when
                 * ownership has been reacquired, not on every frame. */
                prime_display_dma_initialize(gpu);
#endif
                /* Acquisition may have initialized a new surface from GOP.
                 * Do not expose those pixels when the active path is off. */
                if (!gpu->monitor_powered || !gpu->path_powered || !gpu->visible || !gpu->committed)
                    prime_display_black(gpu);
            }
            else if (gpu->owned) {
                (void)rwgpu_submit(gpu->bar, RWGPU_DISPLAY_RELEASE, 0, 0, 0);
                gpu->owned = FALSE;
            }
        }
    } else if (uid == DISPLAY_ADAPTER_HW_ID) {
        gpu->powered = FALSE;
    } else {
        gpu->monitor_powered = state == PowerDeviceD0;
    }
    if (state != PowerDeviceD0 && gpu->owned) prime_display_black(gpu);
    gpu->full_frame = TRUE;
    prime_display_unlock(gpu);
    return status;
}

static NTSTATUS prime_display_children(PVOID context, PDXGK_CHILD_DESCRIPTOR children, ULONG bytes) {
    UNREFERENCED_PARAMETER(context);
    if (!children || bytes < 2 * sizeof(*children)) return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(children, bytes);
    children[0].ChildDeviceType = TypeVideoOutput;
    children[0].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
    children[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_OTHER;
    children[0].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
    children[0].ChildUid = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS prime_display_child_status(PVOID context, PDXGK_CHILD_STATUS child, BOOLEAN nondestructive) {
    UNREFERENCED_PARAMETER(nondestructive);
    if (!child || child->ChildUid) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    if (child->Type != StatusConnection) return STATUS_NOT_SUPPORTED;
    child->HotPlug.Connected = ((PrimeDisplayAdapter*)context)->started;
    return STATUS_SUCCESS;
}
static NTSTATUS prime_display_descriptor(PVOID context, ULONG child, PDXGK_DEVICE_DESCRIPTOR descriptor) {
    UNREFERENCED_PARAMETER(context); UNREFERENCED_PARAMETER(descriptor);
    return child ? STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET : STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
}
static NTSTATUS prime_display_io(PVOID context, ULONG source, PVIDEO_REQUEST_PACKET packet) {
    UNREFERENCED_PARAMETER(context); UNREFERENCED_PARAMETER(source); UNREFERENCED_PARAMETER(packet);
    return STATUS_NOT_SUPPORTED;
}
static BOOLEAN prime_display_interrupt(PVOID context, ULONG message) {
    UNREFERENCED_PARAMETER(context); UNREFERENCED_PARAMETER(message);
    return FALSE; /* All display-only presents are synchronous; no fake IRQ. */
}
static VOID prime_display_dpc(PVOID context) { UNREFERENCED_PARAMETER(context); }
static VOID prime_display_reset(PVOID context) {
    PrimeDisplayAdapter* gpu = context;
    gpu->system_display = FALSE;
    gpu->full_frame = TRUE;
}
static VOID prime_display_unload(VOID) {}
static NTSTATUS APIENTRY prime_display_query(HANDLE context, const DXGKARG_QUERYADAPTERINFO* args) {
    UNREFERENCED_PARAMETER(context);
    if (args->Type != DXGKQAITYPE_DRIVERCAPS) return STATUS_NOT_SUPPORTED;
    if (!args->pOutputData || args->OutputDataSize < sizeof(DXGK_DRIVERCAPS)) return STATUS_BUFFER_TOO_SMALL;
    DXGK_DRIVERCAPS* caps = args->pOutputData;
    RtlZeroMemory(caps, sizeof(*caps));
    caps->WDDMVersion = DXGKDDI_WDDMv1_3;
    caps->HighestAcceptableAddress.QuadPart = MAXLONGLONG;
    caps->SupportNonVGA = TRUE;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY prime_display_pointer_position(HANDLE context, const DXGKARG_SETPOINTERPOSITION* args) {
    UNREFERENCED_PARAMETER(context);
    if (args->VidPnSourceId) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    return args->Flags.Visible ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS;
}
static NTSTATUS APIENTRY prime_display_pointer_shape(HANDLE context, const DXGKARG_SETPOINTERSHAPE* args) {
    UNREFERENCED_PARAMETER(context); UNREFERENCED_PARAMETER(args);
    return STATUS_NOT_SUPPORTED;
}
static NTSTATUS APIENTRY prime_display_visibility(HANDLE context, const DXGKARG_SETVIDPNSOURCEVISIBILITY* args) {
    if (args->VidPnSourceId != 0 && args->VidPnSourceId != D3DDDI_ID_ALL)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    PrimeDisplayAdapter* gpu = context;
    prime_display_lock(gpu);
    gpu->visible = args->Visible;
    gpu->full_frame = TRUE;
    if (!args->Visible) prime_display_black(gpu);
    prime_display_unlock(gpu);
    return STATUS_SUCCESS;
}
#include "prime_display_modes.h"

static NTSTATUS APIENTRY prime_display_present_only(HANDLE context, const DXGKARG_PRESENT_DISPLAYONLY* args) {
    if (!args || args->VidPnSourceId) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    if (args->BytesPerPixel != 4 || args->Pitch <= 0) return STATUS_NOT_SUPPORTED;
    if ((args->NumMoves && !args->pMoves) || (args->NumDirtyRects && !args->pDirtyRect)) return STATUS_INVALID_PARAMETER;
    const UINT64 metadata_bytes = (UINT64)args->NumMoves * sizeof(PrimeDisplayMove) +
                                  (UINT64)args->NumDirtyRects * sizeof(PrimeDisplayRect);
    if (metadata_bytes > PRIME_DISPLAY_METADATA_LIMIT) return STATUS_INSUFFICIENT_RESOURCES;
    PVOID metadata = metadata_bytes ? ExAllocatePoolWithTag(NonPagedPoolNx, (SIZE_T)metadata_bytes, PRIME_DISPLAY_TAG) : NULL;
    if (metadata_bytes && !metadata) return STATUS_INSUFFICIENT_RESOURCES;
    PrimeDisplayMove* moves = metadata;
    PrimeDisplayRect* dirty = metadata ? (PrimeDisplayRect*)((PUCHAR)metadata + args->NumMoves * sizeof(PrimeDisplayMove)) : NULL;
    PrimeDisplayAdapter* gpu = context;
    NTSTATUS status = STATUS_SUCCESS;
    prime_display_lock(gpu);
    if (!gpu->started || !gpu->framebuffer || !gpu->owned) status = STATUS_DEVICE_NOT_READY;
    else if (!gpu->powered || !gpu->monitor_powered || !gpu->path_powered || !gpu->visible || !gpu->committed) {
        gpu->full_frame = TRUE;
    } else {
        __try {
            /* Copy metadata before the portable routine validates it; do not
             * reinterpret distinct C structures or keep OS pointers alive. */
            for (ULONG i = 0; i < args->NumMoves; ++i) {
                D3DKMT_MOVE_RECT m;
                RtlCopyMemory(&m, args->pMoves + i, sizeof(m));
                moves[i].x = m.SourcePoint.x; moves[i].y = m.SourcePoint.y;
                moves[i].destination = (PrimeDisplayRect){m.DestRect.left, m.DestRect.top, m.DestRect.right, m.DestRect.bottom};
            }
            for (ULONG i = 0; i < args->NumDirtyRects; ++i) {
                RECT r;
                RtlCopyMemory(&r, args->pDirtyRect + i, sizeof(r));
                dirty[i] = (PrimeDisplayRect){r.left, r.top, r.right, r.bottom};
            }
            const SIZE_T source_bytes = (SIZE_T)(ULONG)args->Pitch * gpu->display.Height;
            PrimeDisplayWriteRow writer = prime_display_write_row;
            void* writer_context = gpu;
#if PRIME_DISPLAY_DMA_PRESENT
            if (gpu->present_dma) {
                prime_display_damage_reset(&gpu->damage);
                writer = prime_display_damage_row;
                writer_context = &gpu->damage;
            }
#endif
            if (!prime_display_present(&gpu->shadow, args->pSource, (ULONG)args->Pitch, source_bytes,
                    moves, args->NumMoves, dirty, args->NumDirtyRects, gpu->full_frame,
                    writer, writer_context)) status = STATUS_INVALID_PARAMETER;
            else {
#if PRIME_DISPLAY_DMA_PRESENT
                if (gpu->present_dma && !prime_display_dma_flush(gpu)) {
                    /* A failed synchronous command publishes no pixels. Keep
                     * the existing BAR route as a compatible fallback. */
                    const PrimeDisplayRect all = {0, 0, (int32_t)gpu->shadow.width, (int32_t)gpu->shadow.height};
                    prime_display_flush_rect(&gpu->shadow, &all, prime_display_write_row, gpu);
                    prime_display_dma_release(gpu);
                }
#endif
                gpu->full_frame = FALSE;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            gpu->full_frame = TRUE;
            status = (NTSTATUS)GetExceptionCode();
        }
    }
    prime_display_unlock(gpu);
    if (metadata) ExFreePoolWithTag(metadata, PRIME_DISPLAY_TAG);
    return status;
}
static NTSTATUS prime_display_stop_and_release(PVOID context, D3DDDI_VIDEO_PRESENT_TARGET_ID target,
                                               PDXGK_DISPLAY_INFORMATION info) {
    if (target != 0 && target != D3DDDI_ID_UNINITIALIZED) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    if (!info) return STATUS_INVALID_PARAMETER;
    PrimeDisplayAdapter* gpu = context;
    prime_display_lock(gpu);
    if (!gpu->started) { prime_display_unlock(gpu); return STATUS_DEVICE_NOT_READY; }
    /* Switch the aperture while it is still mapped, then read and clear the
     * mode that the next owner will actually receive. GOP may have changed
     * while C08 scanned out its independent pixels. */
    NTSTATUS status = rwgpu_submit(gpu->bar, RWGPU_DISPLAY_RELEASE, 0, 0, 0);
    if (NT_SUCCESS(status) && rwgpu_read(gpu->bar, RWGPU_REG_DISPLAY_OWNED) != 0)
        status = STATUS_DEVICE_DATA_ERROR;
    if (!NT_SUCCESS(status)) { prime_display_unlock(gpu); return status; }
    gpu->owned = FALSE;
    DXGK_DISPLAY_INFORMATION active;
    status = prime_display_read_mode(gpu, &active, FALSE);
    if (NT_SUCCESS(status)) {
        prime_display_black_mode(gpu, &active);
        *info = active;
    } else {
        RtlZeroMemory(info, sizeof(*info));
    }
    prime_display_release(gpu);
    prime_display_unlock(gpu);
    return status;
}

static NTSTATUS APIENTRY prime_display_system_enable(PVOID context, D3DDDI_VIDEO_PRESENT_TARGET_ID target,
        PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS flags, UINT* width, UINT* height, D3DDDIFORMAT* format) {
    UNREFERENCED_PARAMETER(flags);
    PrimeDisplayAdapter* gpu = context;
    if ((target != 0 && target != D3DDDI_ID_UNINITIALIZED) || !width || !height || !format)
        return STATUS_INVALID_PARAMETER;
    if (!gpu->framebuffer || !gpu->owned) return STATUS_DEVICE_NOT_READY;
    gpu->system_display = TRUE;
    *width = gpu->display.Width; *height = gpu->display.Height; *format = gpu->display.ColorFormat;
    return STATUS_SUCCESS;
}
static VOID APIENTRY prime_display_system_write(PVOID context, PVOID source, UINT width, UINT height,
                                                UINT stride, UINT x, UINT y) {
    PrimeDisplayAdapter* gpu = context;
    if (!gpu->system_display || !gpu->framebuffer || !source || !width || !height ||
        width > UINT32_MAX / 4 || stride < width * 4 || x >= gpu->display.Width || y >= gpu->display.Height) return;
    const UINT columns = width < gpu->display.Width - x ? width : gpu->display.Width - x;
    const UINT rows = height < gpu->display.Height - y ? height : gpu->display.Height - y;
    /* Bugcheck/hibernation path: no locks, allocations, pageable code, or
     * dependency on a worker that may have been stopped by the OS. */
    for (UINT row = 0; row < rows; ++row)
        prime_display_write_row(gpu, x, y + row, (const uint8_t*)source + (SIZE_T)row * stride, columns * 4);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry) {
    KMDDOD_INITIALIZATION_DATA ddi = {0};
    ddi.Version = DXGKDDI_INTERFACE_VERSION_WDDM1_3;
    ddi.DxgkDdiAddDevice = prime_display_add;
    ddi.DxgkDdiStartDevice = prime_display_start;
    ddi.DxgkDdiStopDevice = prime_display_stop;
    ddi.DxgkDdiRemoveDevice = prime_display_remove;
    ddi.DxgkDdiDispatchIoRequest = prime_display_io;
    ddi.DxgkDdiInterruptRoutine = prime_display_interrupt;
    ddi.DxgkDdiDpcRoutine = prime_display_dpc;
    ddi.DxgkDdiQueryChildRelations = prime_display_children;
    ddi.DxgkDdiQueryChildStatus = prime_display_child_status;
    ddi.DxgkDdiQueryDeviceDescriptor = prime_display_descriptor;
    ddi.DxgkDdiSetPowerState = prime_display_power;
    ddi.DxgkDdiResetDevice = prime_display_reset;
    ddi.DxgkDdiUnload = prime_display_unload;
    ddi.DxgkDdiQueryAdapterInfo = prime_display_query;
    ddi.DxgkDdiSetPointerPosition = prime_display_pointer_position;
    ddi.DxgkDdiSetPointerShape = prime_display_pointer_shape;
    ddi.DxgkDdiIsSupportedVidPn = prime_display_supported;
    ddi.DxgkDdiRecommendFunctionalVidPn = prime_display_recommend;
    ddi.DxgkDdiEnumVidPnCofuncModality = prime_display_enum_modes;
    ddi.DxgkDdiSetVidPnSourceVisibility = prime_display_visibility;
    ddi.DxgkDdiCommitVidPn = prime_display_commit;
    ddi.DxgkDdiUpdateActiveVidPnPresentPath = prime_display_update_path;
    ddi.DxgkDdiRecommendMonitorModes = prime_display_monitor_modes;
    ddi.DxgkDdiQueryVidPnHWCapability = prime_display_hw_capability;
    ddi.DxgkDdiPresentDisplayOnly = prime_display_present_only;
    ddi.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = prime_display_stop_and_release;
    ddi.DxgkDdiSystemDisplayEnable = prime_display_system_enable;
    ddi.DxgkDdiSystemDisplayWrite = prime_display_system_write;
    return DxgkInitializeDisplayOnlyDriver(driver, registry, &ddi);
}
