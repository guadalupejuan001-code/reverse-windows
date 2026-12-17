#pragma once
/* Fixed native scanout mode. No rotation, scaling, clone, synthetic refresh
 * frequency, or modes the C08 device cannot actually scan out are advertised.
 * VidPN interfaces and their ownership rules follow Microsoft's WDK contract:
 * https://learn.microsoft.com/windows-hardware/drivers/display/vidpn-objects-and-interfaces
 */
static NTSTATUS prime_display_path_valid(const D3DKMDT_VIDPN_PRESENT_PATH* path, BOOLEAN unpinned) {
    if (path->VidPnSourceId) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    if (path->VidPnTargetId) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    if (path->GammaRamp.Type != D3DDDI_GAMMARAMP_DEFAULT) return STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED;
    const D3DKMDT_VIDPN_PRESENT_PATH_SCALING scale = path->ContentTransformation.Scaling;
    const D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rotation = path->ContentTransformation.Rotation;
    if (scale != D3DKMDT_VPPS_IDENTITY && scale != D3DKMDT_VPPS_NOTSPECIFIED &&
        scale != D3DKMDT_VPPS_UNINITIALIZED && !(unpinned && scale == D3DKMDT_VPPS_UNPINNED))
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    if (rotation != D3DKMDT_VPPR_IDENTITY && rotation != D3DKMDT_VPPR_NOTSPECIFIED &&
        rotation != D3DKMDT_VPPR_UNINITIALIZED && !(unpinned && rotation == D3DKMDT_VPPR_UNPINNED))
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    if (path->VidPnTargetColorBasis != D3DKMDT_CB_SCRGB && path->VidPnTargetColorBasis != D3DKMDT_CB_UNINITIALIZED)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    return STATUS_SUCCESS;
}
static BOOLEAN prime_display_source_valid(const PrimeDisplayAdapter* gpu, const D3DKMDT_VIDPN_SOURCE_MODE* mode) {
    return mode && mode->Type == D3DKMDT_RMT_GRAPHICS &&
        mode->Format.Graphics.PrimSurfSize.cx == gpu->display.Width &&
        mode->Format.Graphics.PrimSurfSize.cy == gpu->display.Height &&
        mode->Format.Graphics.VisibleRegionSize.cx == gpu->display.Width &&
        mode->Format.Graphics.VisibleRegionSize.cy == gpu->display.Height &&
        mode->Format.Graphics.Stride == gpu->display.Pitch &&
        mode->Format.Graphics.PixelFormat == D3DDDIFMT_A8R8G8B8 &&
        (mode->Format.Graphics.ColorBasis == D3DKMDT_CB_SCRGB || mode->Format.Graphics.ColorBasis == D3DKMDT_CB_UNINITIALIZED) &&
        mode->Format.Graphics.PixelValueAccessMode == D3DKMDT_PVAM_DIRECT;
}
static BOOLEAN prime_display_target_valid(const PrimeDisplayAdapter* gpu, const D3DKMDT_VIDPN_TARGET_MODE* mode) {
    return mode && mode->VideoSignalInfo.ActiveSize.cx == gpu->display.Width &&
        mode->VideoSignalInfo.ActiveSize.cy == gpu->display.Height &&
        mode->VideoSignalInfo.TotalSize.cx == gpu->display.Width &&
        mode->VideoSignalInfo.TotalSize.cy == gpu->display.Height &&
        mode->VideoSignalInfo.ScanLineOrdering == D3DDDI_VSSLO_PROGRESSIVE;
}
static VOID prime_display_signal(const PrimeDisplayAdapter* gpu, D3DKMDT_VIDEO_SIGNAL_INFO* signal) {
    RtlZeroMemory(signal, sizeof(*signal));
    signal->VideoStandard = D3DKMDT_VSS_OTHER;
    signal->TotalSize.cx = gpu->display.Width;
    signal->TotalSize.cy = gpu->display.Height;
    signal->ActiveSize = signal->TotalSize;
    signal->VSyncFreq.Numerator = signal->VSyncFreq.Denominator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    signal->HSyncFreq.Numerator = signal->HSyncFreq.Denominator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    signal->PixelRate = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}
/* Assignment consumes a newly created set except on invalid-handle inputs.
 * Those inputs are never manufactured here; releases on an assignment error
 * would risk freeing an object already consumed by the VidPN manager. */
static NTSTATUS prime_display_source_modes(PrimeDisplayAdapter* gpu, D3DKMDT_HVIDPN vidpn,
        const DXGK_VIDPN_INTERFACE* v, BOOLEAN populate, BOOLEAN require_pinned) {
    D3DKMDT_HVIDPNSOURCEMODESET set = 0;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE* s = NULL;
    const D3DKMDT_VIDPN_SOURCE_MODE* pinned = NULL;
    NTSTATUS status = v->pfnAcquireSourceModeSet(vidpn, 0, &set, &s);
    if (!NT_SUCCESS(status)) return status;
    status = s->pfnAcquirePinnedModeInfo(set, &pinned);
    if (NT_SUCCESS(status) && pinned && !prime_display_source_valid(gpu, pinned))
        status = STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    if (NT_SUCCESS(status) && !pinned && require_pinned) status = STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    const BOOLEAN add = NT_SUCCESS(status) && !pinned && populate;
    if (pinned) {
        const NTSTATUS release = s->pfnReleaseModeInfo(set, pinned);
        if (NT_SUCCESS(status)) status = release;
    }
    const NTSTATUS release = v->pfnReleaseSourceModeSet(vidpn, set);
    if (NT_SUCCESS(status)) status = release;
    if (!NT_SUCCESS(status) || !add) return status;
    status = v->pfnCreateNewSourceModeSet(vidpn, 0, &set, &s);
    if (!NT_SUCCESS(status)) return status;
    D3DKMDT_VIDPN_SOURCE_MODE* mode = NULL;
    status = s->pfnCreateNewModeInfo(set, &mode);
    if (NT_SUCCESS(status)) {
        mode->Type = D3DKMDT_RMT_GRAPHICS;
        RtlZeroMemory(&mode->Format, sizeof(mode->Format));
        mode->Format.Graphics.PrimSurfSize.cx = gpu->display.Width;
        mode->Format.Graphics.PrimSurfSize.cy = gpu->display.Height;
        mode->Format.Graphics.VisibleRegionSize = mode->Format.Graphics.PrimSurfSize;
        mode->Format.Graphics.Stride = gpu->display.Pitch;
        mode->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
        mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
        status = s->pfnAddMode(set, mode);
        if (!NT_SUCCESS(status)) (void)s->pfnReleaseModeInfo(set, mode);
    }
    if (!NT_SUCCESS(status)) { (void)v->pfnReleaseSourceModeSet(vidpn, set); return status; }
    return v->pfnAssignSourceModeSet(vidpn, 0, set);
}
static NTSTATUS prime_display_target_modes(PrimeDisplayAdapter* gpu, D3DKMDT_HVIDPN vidpn,
        const DXGK_VIDPN_INTERFACE* v, BOOLEAN populate) {
    D3DKMDT_HVIDPNTARGETMODESET set = 0;
    const DXGK_VIDPNTARGETMODESET_INTERFACE* s = NULL;
    const D3DKMDT_VIDPN_TARGET_MODE* pinned = NULL;
    NTSTATUS status = v->pfnAcquireTargetModeSet(vidpn, 0, &set, &s);
    if (!NT_SUCCESS(status)) return status;
    status = s->pfnAcquirePinnedModeInfo(set, &pinned);
    if (NT_SUCCESS(status) && pinned && !prime_display_target_valid(gpu, pinned))
        status = STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
    const BOOLEAN add = NT_SUCCESS(status) && !pinned && populate;
    if (pinned) {
        const NTSTATUS release = s->pfnReleaseModeInfo(set, pinned);
        if (NT_SUCCESS(status)) status = release;
    }
    const NTSTATUS release = v->pfnReleaseTargetModeSet(vidpn, set);
    if (NT_SUCCESS(status)) status = release;
    if (!NT_SUCCESS(status) || !add) return status;
    status = v->pfnCreateNewTargetModeSet(vidpn, 0, &set, &s);
    if (!NT_SUCCESS(status)) return status;
    D3DKMDT_VIDPN_TARGET_MODE* mode = NULL;
    status = s->pfnCreateNewModeInfo(set, &mode);
    if (NT_SUCCESS(status)) {
        prime_display_signal(gpu, &mode->VideoSignalInfo);
        mode->Preference = D3DKMDT_MP_PREFERRED;
        status = s->pfnAddMode(set, mode);
        if (!NT_SUCCESS(status)) (void)s->pfnReleaseModeInfo(set, mode);
    }
    if (!NT_SUCCESS(status)) { (void)v->pfnReleaseTargetModeSet(vidpn, set); return status; }
    return v->pfnAssignTargetModeSet(vidpn, 0, set);
}
/* One path only, with IDs 0 -> 0. Copy it before releasing its descriptor. */
static NTSTATUS prime_display_topology(PrimeDisplayAdapter* gpu, D3DKMDT_HVIDPN vidpn,
        const DXGK_VIDPN_INTERFACE** v, D3DKMDT_HVIDPNTOPOLOGY* topology,
        const DXGK_VIDPNTOPOLOGY_INTERFACE** t, D3DKMDT_VIDPN_PRESENT_PATH* path, SIZE_T* count,
        BOOLEAN allow_unpinned) {
    NTSTATUS status = gpu->dxgk.DxgkCbQueryVidPnInterface(vidpn, DXGK_VIDPN_INTERFACE_VERSION_V1, v);
    if (!NT_SUCCESS(status)) return status;
    status = (*v)->pfnGetTopology(vidpn, topology, t);
    if (!NT_SUCCESS(status)) return status;
    status = (*t)->pfnGetNumPaths(*topology, count);
    if (!NT_SUCCESS(status) || !*count) return status;
    if (*count != 1) return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    const D3DKMDT_VIDPN_PRESENT_PATH* acquired = NULL;
    status = (*t)->pfnAcquireFirstPathInfo(*topology, &acquired);
    if (!NT_SUCCESS(status)) return status;
    if (!acquired) return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
    *path = *acquired;
    status = prime_display_path_valid(path, allow_unpinned);
    const NTSTATUS release = (*t)->pfnReleasePathInfo(*topology, acquired);
    return NT_SUCCESS(status) ? release : status;
}
static BOOLEAN prime_display_modality_error(NTSTATUS status) {
    return status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE ||
        status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET ||
        status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE ||
        status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE ||
        status == STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED ||
        status == STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
}
static NTSTATUS APIENTRY prime_display_supported(HANDLE adapter, DXGKARG_ISSUPPORTEDVIDPN* args) {
    PrimeDisplayAdapter* gpu = adapter;
    args->IsVidPnSupported = FALSE;
    if (!args->hDesiredVidPn) { args->IsVidPnSupported = TRUE; return STATUS_SUCCESS; }
    const DXGK_VIDPN_INTERFACE* v = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE* t = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topology = 0;
    D3DKMDT_VIDPN_PRESENT_PATH path;
    SIZE_T count = 0;
    NTSTATUS status = prime_display_topology(gpu, args->hDesiredVidPn, &v, &topology, &t, &path, &count, TRUE);
    if (NT_SUCCESS(status) && count) status = prime_display_source_modes(gpu, args->hDesiredVidPn, v, FALSE, FALSE);
    if (NT_SUCCESS(status) && count) status = prime_display_target_modes(gpu, args->hDesiredVidPn, v, FALSE);
    if (NT_SUCCESS(status)) args->IsVidPnSupported = TRUE;
    return prime_display_modality_error(status) ? STATUS_SUCCESS : status;
}
static NTSTATUS APIENTRY prime_display_recommend(HANDLE adapter, const DXGKARG_RECOMMENDFUNCTIONALVIDPN* args) {
    UNREFERENCED_PARAMETER(adapter); UNREFERENCED_PARAMETER(args);
    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}
static NTSTATUS APIENTRY prime_display_enum_modes(HANDLE adapter, const DXGKARG_ENUMVIDPNCOFUNCMODALITY* args) {
    PrimeDisplayAdapter* gpu = adapter;
    const DXGK_VIDPN_INTERFACE* v = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE* t = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topology = 0;
    D3DKMDT_VIDPN_PRESENT_PATH path;
    SIZE_T count = 0;
    NTSTATUS status = prime_display_topology(gpu, args->hConstrainingVidPn, &v, &topology, &t, &path, &count, TRUE);
    if (!NT_SUCCESS(status) || !count) return status;
    const BOOLEAN source_pivot = args->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && args->EnumPivot.VidPnSourceId == 0;
    const BOOLEAN target_pivot = args->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && args->EnumPivot.VidPnTargetId == 0;
    status = prime_display_source_modes(gpu, args->hConstrainingVidPn, v, !source_pivot, FALSE);
    if (!NT_SUCCESS(status)) return status;
    status = prime_display_target_modes(gpu, args->hConstrainingVidPn, v, !target_pivot);
    if (!NT_SUCCESS(status)) return status;
    BOOLEAN changed = FALSE;
    const BOOLEAN pair = args->EnumPivot.VidPnSourceId == 0 && args->EnumPivot.VidPnTargetId == 0;
    if (path.ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED && !(pair && args->EnumPivotType == D3DKMDT_EPT_SCALING)) {
        RtlZeroMemory(&path.ContentTransformation.ScalingSupport, sizeof(path.ContentTransformation.ScalingSupport));
        path.ContentTransformation.ScalingSupport.Identity = 1;
        changed = TRUE;
    }
    if (path.ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED && !(pair && args->EnumPivotType == D3DKMDT_EPT_ROTATION)) {
        RtlZeroMemory(&path.ContentTransformation.RotationSupport, sizeof(path.ContentTransformation.RotationSupport));
        /* WDDM 1.3 exposes the identity bit; rotation-offset bits belong to
         * later interface versions and are outside this driver's contract. */
        path.ContentTransformation.RotationSupport.Identity = 1;
        changed = TRUE;
    }
    return changed ? t->pfnUpdatePathSupportInfo(topology, &path) : STATUS_SUCCESS;
}
static NTSTATUS APIENTRY prime_display_commit(HANDLE adapter, const DXGKARG_COMMITVIDPN* args) {
    PrimeDisplayAdapter* gpu = adapter;
    if (args->AffectedVidPnSourceId != 0 && args->AffectedVidPnSourceId != D3DDDI_ID_ALL)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    const DXGK_VIDPN_INTERFACE* v = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE* t = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topology = 0;
    D3DKMDT_VIDPN_PRESENT_PATH path;
    SIZE_T count = 0;
    NTSTATUS status = prime_display_topology(gpu, args->hFunctionalVidPn, &v, &topology, &t, &path, &count, FALSE);
    if (!NT_SUCCESS(status)) return status;
    if (count) status = prime_display_source_modes(gpu, args->hFunctionalVidPn, v, FALSE, TRUE);
    if (NT_SUCCESS(status) && count) status = prime_display_target_modes(gpu, args->hFunctionalVidPn, v, FALSE);
    if (!NT_SUCCESS(status)) return status;
    prime_display_lock(gpu);
    /* A powered-off path still accepts the new topology. Keep its state
     * distinct from adapter/monitor D-states so Presents complete without
     * illuminating it until a later commit powers this path back on. */
    gpu->committed = count != 0;
    gpu->path_powered = !args->Flags.PathPoweredOff;
    gpu->full_frame = TRUE;
    if ((!count || !gpu->path_powered) && gpu->owned) prime_display_black(gpu);
    prime_display_unlock(gpu);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY prime_display_update_path(HANDLE adapter, const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH* args) {
    const NTSTATUS status = prime_display_path_valid(&args->VidPnPresentPathInfo, FALSE);
    if (!NT_SUCCESS(status)) return status;
    PrimeDisplayAdapter* gpu = adapter;
    prime_display_lock(gpu);
    gpu->full_frame = TRUE;
    prime_display_unlock(gpu);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY prime_display_monitor_modes(HANDLE adapter, const DXGKARG_RECOMMENDMONITORMODES* args) {
    if (args->VideoPresentTargetId) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    PrimeDisplayAdapter* gpu = adapter;
    const DXGK_MONITORSOURCEMODESET_INTERFACE* s = args->pMonitorSourceModeSetInterface;
    D3DKMDT_MONITOR_SOURCE_MODE* mode = NULL;
    NTSTATUS status = s->pfnCreateNewModeInfo(args->hMonitorSourceModeSet, &mode);
    if (!NT_SUCCESS(status)) return status;
    prime_display_signal(gpu, &mode->VideoSignalInfo);
    mode->Origin = D3DKMDT_MCO_DRIVER;
    mode->Preference = D3DKMDT_MP_PREFERRED;
    mode->ColorBasis = D3DKMDT_CB_SRGB;
    mode->ColorCoeffDynamicRanges.FirstChannel = 8;
    mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
    mode->ColorCoeffDynamicRanges.FourthChannel = 8;
    status = s->pfnAddMode(args->hMonitorSourceModeSet, mode);
    if (!NT_SUCCESS(status)) (void)s->pfnReleaseModeInfo(args->hMonitorSourceModeSet, mode);
    return status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET ? STATUS_SUCCESS : status;
}
static NTSTATUS APIENTRY prime_display_hw_capability(HANDLE adapter, DXGKARG_QUERYVIDPNHWCAPABILITY* args) {
    UNREFERENCED_PARAMETER(adapter);
    if (args->SourceId) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    if (args->TargetId) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    RtlZeroMemory(&args->VidPnHWCaps, sizeof(args->VidPnHWCaps));
    return STATUS_SUCCESS;
}
