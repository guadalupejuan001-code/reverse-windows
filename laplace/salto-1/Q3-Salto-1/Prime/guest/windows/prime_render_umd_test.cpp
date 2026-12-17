#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#pragma warning(pop)
#include "../../src/c08_gpu_dma.h"
#include "../../src/c08_wddm_protocol.h"
#include "gpu_scene_shaders.h"
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
constexpr UINT width = 16, height = 16, clear = 0x7f1e140a;
constexpr UINT color_bytes = width * height * 4;
constexpr UINT rgba = 0x90785634, bgra = 0x90345678;
RwGpuVertex geometry[]{{-1.f,-1.f,.5f,1.f,0x800000ff},{1.f,-1.f,.5f,1.f,0x8000ff00},
    {0.f,1.f,.5f,1.f,0x80ff0000},{-.5f,-.5f,.25f,1.f,0x400000ff},
    {.5f,-.5f,.25f,1.f,0x4000ff00},{0.f,.5f,.25f,1.f,0x40ff0000}};

struct Runtime {
    struct Buffer {
        std::array<std::uint8_t, 1024> command{};
        D3DDDI_ALLOCATIONLIST allocation{};
        D3DDDI_PATCHLOCATIONLIST patch{};
    };
    HRESULT error = S_OK;
    unsigned draws = 0, contexts = 0, reads = 0, current = 0;
    bool complete = true, allocated = false, locked = false;
    std::vector<RwGpuVertex> expected{std::begin(geometry), std::end(geometry)};
    std::array<Buffer, 2> buffers{};
    std::array<std::uint32_t, width * height> pixels{};
};
constexpr D3DKMT_HANDLE allocation_handle = 27;

HRESULT APIENTRY query(HANDLE, const D3DDDICB_QUERYADAPTERINFO* info) {
    if (info->PrivateDriverDataSize != sizeof(RwGpuWddmAdapter)) return E_INVALIDARG;
    const RwGpuWddmAdapter out{{RWGPU_WDDM_MAGIC, RWGPU_WDDM_ABI, RWGPU_WDDM_QUERY, sizeof(out)},
        RWGPU_LOGICAL_BYTES, (RWGPU_DEVICE_ID << 16) | RWGPU_VENDOR_ID,
        RWGPU_CAP_WDDM_SCHEDULER, RWGPU_MAX_WIDTH, RWGPU_MAX_HEIGHT, 0, 0};
    std::memcpy(info->pPrivateDriverData, &out, sizeof(out));
    return S_OK;
}

HRESULT APIENTRY create_context(HANDLE device, D3DDDICB_CREATECONTEXT* context) {
    auto& rt = *static_cast<Runtime*>(device);
    if (rt.contexts || context->NodeOrdinal || context->PrivateDriverDataSize) return E_INVALIDARG;
    context->hContext = &rt.contexts;
    auto& buffer = rt.buffers[0];
    context->pCommandBuffer = buffer.command.data();
    context->CommandBufferSize = static_cast<UINT>(buffer.command.size());
    context->pAllocationList = &buffer.allocation;
    context->AllocationListSize = 1;
    context->pPatchLocationList = &buffer.patch;
    context->PatchLocationListSize = 1;
    ++rt.contexts;
    return S_OK;
}

HRESULT APIENTRY destroy_context(HANDLE device, const D3DDDICB_DESTROYCONTEXT* context) {
    auto& rt = *static_cast<Runtime*>(device);
    if (rt.contexts != 1 || context->hContext != &rt.contexts) return E_INVALIDARG;
    --rt.contexts;
    return S_OK;
}

void APIENTRY set_error(D3D10DDI_HRTCORELAYER core, HRESULT error) {
    static_cast<Runtime*>(core.handle)->error = error;
}

HRESULT APIENTRY allocate(HANDLE device, D3DDDICB_ALLOCATE* request) {
    auto& rt = *static_cast<Runtime*>(device);
    const auto* info = request->pAllocationInfo;
    if (rt.allocated || request->NumAllocations != 1 || !info ||
        info->PrivateDriverDataSize != sizeof(RwGpuWddmAllocation) || !info->pPrivateDriverData)
        return E_INVALIDARG;
    const auto& desc = *static_cast<const RwGpuWddmAllocation*>(info->pPrivateDriverData);
    if (desc.magic != RWGPU_WDDM_MAGIC || desc.version != RWGPU_WDDM_ABI ||
        desc.width != width || desc.height != height) return E_INVALIDARG;
    rt.allocated = true;
    request->pAllocationInfo->hAllocation = allocation_handle;
    return S_OK;
}

HRESULT APIENTRY deallocate(HANDLE device, const D3DDDICB_DEALLOCATE* request) {
    auto& rt = *static_cast<Runtime*>(device);
    if (!rt.allocated || rt.locked || request->hResource || request->NumAllocations != 1 ||
        !request->HandleList || *request->HandleList != allocation_handle) return E_INVALIDARG;
    rt.allocated = false;
    return S_OK;
}

HRESULT APIENTRY schedule(HANDLE device, D3DDDICB_RENDER* request) {
    auto& rt = *static_cast<Runtime*>(device);
    if (!rt.allocated || request->hContext != &rt.contexts || request->CommandOffset ||
        request->CommandLength != sizeof(RwGpuWddmRender) + rt.expected.size() * sizeof(RwGpuVertex) ||
        request->NumAllocations != 1 || request->NumPatchLocations != 1)
        return E_INVALIDARG;
    auto& current = rt.buffers[rt.current];
    const auto* data = current.command.data();
    RwGpuWddmRender frame{};
    std::memcpy(&frame, data, sizeof(frame));
    if (frame.header.magic != RWGPU_WDDM_MAGIC || frame.header.version != RWGPU_WDDM_ABI ||
        frame.header.command != RWGPU_WDDM_RENDER || frame.header.bytes != request->CommandLength ||
        frame.width != width || frame.height != height || frame.clear_rgba != clear ||
        frame.vertices != rt.expected.size() || current.allocation.hAllocation != allocation_handle ||
        !current.allocation.WriteOperation || current.patch.AllocationIndex || current.patch.AllocationOffset ||
        current.patch.PatchOffset != offsetof(RwGpuDmaDraw, destination) ||
        (!rt.expected.empty() && std::memcmp(data + sizeof(frame), rt.expected.data(),
                                           rt.expected.size() * sizeof(RwGpuVertex)))) return E_INVALIDARG;
    ++rt.draws;
    rt.current ^= 1;
    auto& next = rt.buffers[rt.current];
    request->pNewCommandBuffer = next.command.data();
    request->NewCommandBufferSize = static_cast<UINT>(next.command.size());
    request->pNewAllocationList = &next.allocation;
    request->NewAllocationListSize = 1;
    request->pNewPatchLocationList = &next.patch;
    request->NewPatchLocationListSize = 1;
    return S_OK;
}

HRESULT APIENTRY lock_target(HANDLE device, D3DDDICB_LOCK* args) {
    auto& rt = *static_cast<Runtime*>(device);
    if (!rt.allocated || rt.locked || !rt.draws || args->hAllocation != allocation_handle ||
        !args->Flags.ReadOnly || !args->Flags.LockEntire || args->Flags.IgnoreSync) return E_INVALIDARG;
    if (!rt.complete) return DXGI_ERROR_DEVICE_REMOVED;
    rt.locked = true;
    ++rt.reads;
    rt.pixels.fill(rt.expected.empty() ? 0x7f0a141e : bgra);
    args->pData = rt.pixels.data();
    return S_OK;
}

HRESULT APIENTRY unlock_target(HANDLE device, const D3DDDICB_UNLOCK* args) {
    auto& rt = *static_cast<Runtime*>(device);
    if (!rt.locked || args->NumAllocations != 1 || *args->phAllocations != allocation_handle)
        return E_INVALIDARG;
    rt.locked = false;
    return S_OK;
}

void require(bool condition, const char* operation) {
    if (!condition) throw std::runtime_error(operation);
}

void check(HRESULT hr, const char* operation) {
    if (SUCCEEDED(hr)) return;
    std::fprintf(stderr, "%s: 0x%08lx\n", operation, static_cast<unsigned long>(hr));
    throw std::runtime_error(operation);
}

std::vector<UINT> compile(const char* hlsl, const char* profile) {
    Microsoft::WRL::ComPtr<ID3DBlob> shader, errors;
    const HRESULT hr = D3DCompile(hlsl, std::strlen(hlsl), nullptr, nullptr, nullptr, "main", profile,
        D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
    if (errors) std::fwrite(errors->GetBufferPointer(), 1, errors->GetBufferSize(), stderr);
    check(hr, profile);
    const auto* bytes = static_cast<const std::uint8_t*>(shader->GetBufferPointer());
    const auto size = shader->GetBufferSize();
    const auto read = [&](std::size_t offset) {
        require(offset <= size && size - offset >= sizeof(UINT), "short DXBC container");
        UINT value;
        std::memcpy(&value, bytes + offset, sizeof(value));
        return value;
    };
    require(read(0) == 0x43425844, "invalid DXBC container magic");
    const UINT chunks = read(28);
    require(chunks <= (size - 32) / 4, "short DXBC index");
    for (UINT i = 0; i < chunks; ++i) {
        const auto offset = std::size_t(read(32 + 4 * i));
        const UINT kind = read(offset);
        if (kind != 0x52444853 && kind != 0x58454853) continue;
        const UINT length = read(offset + 4);
        require(length >= 8 && length % 4 == 0 && length <= size - offset - 8 &&
            read(offset + 12) == length / 4, "invalid DXBC shader length");
        std::vector<UINT> code(length / 4);
        std::memcpy(code.data(), bytes + offset + 8, length);
        return code;
    }
    throw std::runtime_error("tokenized shader chunk not found");
}

template<class Handle>
struct Storage {
    std::vector<std::max_align_t> bytes;
    Handle value;
    explicit Storage(SIZE_T size) : bytes((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t)),
        value{bytes.data()} { require(size != 0, "missing UMD object size"); }
};

void exercise(PFND3D10DDI_OPENADAPTER open) {
    Runtime runtime;
    D3DDDI_ADAPTERCALLBACKS host{};
    host.pfnQueryAdapterInfoCb = query;
    D3D10_2DDI_ADAPTERFUNCS api{};
    D3D10DDIARG_OPENADAPTER adapter{};
    adapter.hRTAdapter.handle = &runtime;
    adapter.pAdapterCallbacks = &host;
    adapter.pAdapterFuncs_2 = &api;
    adapter.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    check(open(&adapter), "OpenAdapter10_2");
    const auto a = adapter.hAdapter;
    D3DDDI_DEVICECALLBACKS kernel{};
    kernel.pfnAllocateCb = allocate;
    kernel.pfnDeallocateCb = deallocate;
    kernel.pfnRenderCb = schedule;
    kernel.pfnLockCb = lock_target;
    kernel.pfnUnlockCb = unlock_target;
    kernel.pfnCreateContextCb = create_context;
    kernel.pfnDestroyContextCb = destroy_context;
    D3D11DDI_CORELAYER_DEVICECALLBACKS user{};
    user.pfnSetErrorCb = set_error;
    D3DWDDM1_3DDI_DEVICEFUNCS f{};
    DXGI1_3_DDI_BASE_FUNCTIONS dxgi{};
    Storage<D3D10DDI_HDEVICE> storage(api.pfnCalcPrivateDeviceSize(a, nullptr));
    const auto d = storage.value;
    D3D10DDIARG_CREATEDEVICE device{};
    device.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    device.Flags = D3D11_1DDI_3DPIPELINELEVEL_9_1 << D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT;
    device.hRTDevice.handle = device.hRTCoreLayer.handle = &runtime;
    device.hDrvDevice = d;
    device.pKTCallbacks = &kernel;
    device.p11UMCallbacks = &user;
    device.pWDDM1_3DeviceFuncs = &f;
    device.DXGIBaseDDI.pDXGIDDIBaseFunctions4 = &dxgi;
    check(api.pfnCreateDevice(a, &device), "CreateDevice");

    const auto vs = compile(scene_vs, "vs_4_0_level_9_1");
    const auto ps = compile(scene_ps, "ps_4_0_level_9_1");
    const auto inverted = compile("float4 main(float4 c : COLOR0) : SV_Target0 {return c.bgra;}",
        "ps_4_0_level_9_1");
    D3D11_1DDIARG_STAGE_IO_SIGNATURES signature{};
    Storage<D3D10DDI_HSHADER> vertex(f.pfnCalcPrivateShaderSize(d, vs.data(), &signature));
    Storage<D3D10DDI_HSHADER> pixel(f.pfnCalcPrivateShaderSize(d, ps.data(), &signature));
    Storage<D3D10DDI_HSHADER> rejected(f.pfnCalcPrivateShaderSize(d, inverted.data(), &signature));
    f.pfnCreateVertexShader(d, vs.data(), vertex.value, {}, &signature);
    check(runtime.error, "vertex passthrough");
    f.pfnCreatePixelShader(d, ps.data(), pixel.value, {}, &signature);
    check(runtime.error, "pixel passthrough");
    f.pfnCreatePixelShader(d, inverted.data(), rejected.value, {}, &signature);
    require(runtime.error == DXGI_ERROR_UNSUPPORTED, "swizzled shader must be rejected");
    runtime.error = S_OK;

    D3D10DDI_MIPINFO dims{sizeof(geometry), 1, 1, sizeof(geometry), 1, 1};
    const D3D10_DDIARG_SUBRESOURCE_UP vertices{geometry, sizeof(geometry), sizeof(geometry)};
    D3D11DDIARG_CREATERESOURCE res{};
    res.pMipInfoList = &dims;
    res.pInitialDataUP = &vertices;
    res.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    res.Usage = D3D10_DDI_USAGE_IMMUTABLE;
    res.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER;
    res.SampleDesc.Count = res.MipLevels = res.ArraySize = 1;
    Storage<D3D10DDI_HRESOURCE> buffer(f.pfnCalcPrivateResourceSize(d, &res));
    f.pfnCreateResource(d, &res, buffer.value, {});
    check(runtime.error, "vertex buffer");
    dims = {width, height, 1, width, height, 1};
    res.pInitialDataUP = nullptr;
    res.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    res.Usage = D3D10_DDI_USAGE_DEFAULT;
    res.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    res.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    Storage<D3D10DDI_HRESOURCE> color(f.pfnCalcPrivateResourceSize(d, &res));
    f.pfnCreateResource(d, &res, color.value, {});
    D3D10DDIARG_CREATERENDERTARGETVIEW color_args{};
    color_args.hDrvResource = color.value;
    color_args.ResourceDimension = res.ResourceDimension;
    color_args.Format = res.Format;
    color_args.Tex2D.ArraySize = 1;
    Storage<D3D10DDI_HRENDERTARGETVIEW> color_view(f.pfnCalcPrivateRenderTargetViewSize(d, &color_args));
    f.pfnCreateRenderTargetView(d, &color_args, color_view.value, {});
    res.BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL;
    res.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    Storage<D3D10DDI_HRESOURCE> depth(f.pfnCalcPrivateResourceSize(d, &res));
    f.pfnCreateResource(d, &res, depth.value, {});
    D3D11DDIARG_CREATEDEPTHSTENCILVIEW depth_args{};
    depth_args.hDrvResource = depth.value;
    depth_args.ResourceDimension = res.ResourceDimension;
    depth_args.Format = res.Format;
    depth_args.Tex2D.ArraySize = 1;
    Storage<D3D10DDI_HDEPTHSTENCILVIEW> depth_view(f.pfnCalcPrivateDepthStencilViewSize(d, &depth_args));
    f.pfnCreateDepthStencilView(d, &depth_args, depth_view.value, {});
    res.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    res.Usage = D3D10_DDI_USAGE_STAGING;
    res.BindFlags = 0;
    res.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    Storage<D3D10DDI_HRESOURCE> output(f.pfnCalcPrivateResourceSize(d, &res));
    f.pfnCreateResource(d, &res, output.value, {});
    check(runtime.error, "offscreen resources and views");

    D3D10DDIARG_INPUT_ELEMENT_DESC input[2]{};
    input[0].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    input[1].Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    input[1].InputRegister = 1;
    input[1].AlignedByteOffset = 16;
    const D3D10DDIARG_CREATEELEMENTLAYOUT elements{input, 2};
    Storage<D3D10DDI_HELEMENTLAYOUT> layout(f.pfnCalcPrivateElementLayoutSize(d, &elements));
    f.pfnCreateElementLayout(d, &elements, layout.value, {});
    D3D11_1_DDI_RASTERIZER_DESC raster{};
    raster.FillMode = D3D10_DDI_FILL_SOLID;
    raster.CullMode = D3D10_DDI_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    Storage<D3D10DDI_HRASTERIZERSTATE> state(f.pfnCalcPrivateRasterizerStateSize(d, &raster));
    f.pfnCreateRasterizerState(d, &raster, state.value, {});
    const D3D10_DDI_VIEWPORT viewport{0, 0, width, height, 0, 1};
    const UINT stride = sizeof(RwGpuVertex), offset = 0;
    f.pfnIaSetInputLayout(d, layout.value);
    f.pfnIaSetVertexBuffers(d, 0, 1, &buffer.value, &stride, &offset);
    f.pfnIaSetTopology(d, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    f.pfnSetRasterizerState(d, state.value);
    f.pfnSetViewports(d, 1, 0, &viewport);
    f.pfnSetRenderTargets(d, &color_view.value, 1, 0, depth_view.value, nullptr, nullptr, 0, 0, 0, 0);
    f.pfnVsSetShader(d, vertex.value);
    f.pfnPsSetShader(d, pixel.value);

    FLOAT background[]{10 / 255.f, 20 / 255.f, 30 / 255.f, 127 / 255.f};
    const auto render = [&] {
        f.pfnClearRenderTargetView(d, color_view.value, background);
        f.pfnClearDepthStencilView(d, depth_view.value, D3D10_DDI_CLEAR_DEPTH, 1.f, 0);
        f.pfnDraw(d, 3, 0);
        f.pfnDraw(d, 3, 3);
        check(runtime.error, "draw state and geometry");
    };
    render();
    require(!runtime.draws, "draws should be grouped until readback");
    require(f.pfnFlush(d, 0) && runtime.draws == 1 && runtime.reads == 0, "Flush must enqueue without a CPU lock");
    f.pfnResourceCopy(d, output.value, color.value);
    check(runtime.error, "submit and copy");
    D3D10DDI_MAPPED_SUBRESOURCE mapped{};
    f.pfnStagingResourceMap(d, output.value, 0, D3D10_DDI_MAP_READ, 0, &mapped);
    check(runtime.error, "map readback");
    UINT value = 0;
    require(mapped.pData && mapped.RowPitch == width * 4 && mapped.DepthPitch == color_bytes, "readback pitch");
    std::memcpy(&value, mapped.pData, sizeof(value));
    require(value == rgba && runtime.draws == 1 && runtime.reads == 1, "expected one submission and RGBA bytes");
    f.pfnStagingResourceUnmap(d, output.value, 0);
    f.pfnResourceCopy(d, output.value, color.value);
    check(runtime.error, "reuse completed render");
    require(runtime.draws == 1 && runtime.reads == 1, "completed color target was sent or locked again");

    // The DDI declares pSysMem as void*. Keep the backing fixtures mutable so
    // their initial-data pointers match that ABI without casting away const.
    const auto make_buffer = [&](void* data, UINT byte_count, UINT bind) {
        D3D10DDI_MIPINFO dimensions{byte_count, 1, 1, byte_count, 1, 1};
        const D3D10_DDIARG_SUBRESOURCE_UP contents{data, byte_count, byte_count};
        D3D11DDIARG_CREATERESOURCE definition{};
        definition.pMipInfoList = &dimensions;
        definition.pInitialDataUP = &contents;
        definition.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
        definition.Usage = D3D10_DDI_USAGE_IMMUTABLE;
        definition.BindFlags = bind;
        definition.SampleDesc.Count = definition.MipLevels = definition.ArraySize = 1;
        Storage<D3D10DDI_HRESOURCE> created(f.pfnCalcPrivateResourceSize(d, &definition));
        f.pfnCreateResource(d, &definition, created.value, {});
        check(runtime.error, "additional IA buffer");
        return created;
    };
    std::array<std::uint16_t, 7> index16_data{{99, 8, 9, 10, 11, 12, 13}};
    std::array<std::uint32_t, 7> index32_data{{99, 2, 0, 1, 5, 3, 4}};
    std::array<std::uint16_t, 3> bad_index_data{{0, 1, 6}};
    std::array<std::uint32_t, 4> instance_data{{0, 0x10203040, 0x50607080, 0x90a0b0c0}};
    auto index16 = make_buffer(index16_data.data(), sizeof(index16_data), D3D10_DDI_BIND_INDEX_BUFFER);
    auto index32 = make_buffer(index32_data.data(), sizeof(index32_data), D3D10_DDI_BIND_INDEX_BUFFER);
    auto bad_index = make_buffer(bad_index_data.data(), sizeof(bad_index_data), D3D10_DDI_BIND_INDEX_BUFFER);
    auto instance = make_buffer(instance_data.data(), sizeof(instance_data), D3D10_DDI_BIND_VERTEX_BUFFER);
    const auto begin_frame = [&] {
        f.pfnClearRenderTargetView(d, color_view.value, background);
        f.pfnClearDepthStencilView(d, depth_view.value, D3D10_DDI_CLEAR_DEPTH, 1.f, 0);
        check(runtime.error, "clear new frame");
    };
    const auto expect_frame = [&](std::vector<RwGpuVertex> expected, const char* operation) {
        runtime.expected = std::move(expected);
        check(runtime.error, operation);
        const auto before = runtime.draws;
        require(f.pfnFlush(d, 0) && runtime.draws == before + 1, operation);
        check(runtime.error, operation);
    };
    begin_frame();
    f.pfnIaSetIndexBuffer(d, index16.value, DXGI_FORMAT_R16_UINT, 2);
    f.pfnDrawIndexed(d, 6, 0, -8);
    expect_frame({std::begin(geometry), std::end(geometry)}, "R16 indexed negative base");

    begin_frame();
    f.pfnIaSetIndexBuffer(d, index32.value, DXGI_FORMAT_R32_UINT, 0);
    f.pfnDrawIndexed(d, 6, 1, 0);
    expect_frame({geometry[2], geometry[0], geometry[1], geometry[5], geometry[3], geometry[4]},
                 "R32 indexed first index");

    begin_frame();
    f.pfnDrawInstanced(d, 3, 2, 3, 0);
    expect_frame({geometry[3], geometry[4], geometry[5], geometry[3], geometry[4], geometry[5]},
                 "nonindexed instanced callback");

    begin_frame();
    f.pfnDrawIndexedInstanced(d, 3, 2, 1, 0, 0);
    expect_frame({geometry[2], geometry[0], geometry[1], geometry[2], geometry[0], geometry[1]},
                 "indexed instanced callback");

    // A malformed final index must not alter the previously batched Draw.
    begin_frame();
    f.pfnDraw(d, 3, 0);
    f.pfnIaSetIndexBuffer(d, bad_index.value, DXGI_FORMAT_R16_UINT, 0);
    f.pfnDrawIndexed(d, 3, 0, 0);
    require(runtime.error == E_INVALIDARG, "out-of-range final index was accepted");
    runtime.error = S_OK;
    expect_frame({geometry[0], geometry[1], geometry[2]}, "indexed rejection must preserve batch");

    // Failed index bindings retain the last valid binding; zero-count draws
    // are harmless even when their other values are outside the usual range.
    begin_frame();
    f.pfnIaSetIndexBuffer(d, index16.value, DXGI_FORMAT_R16_UINT, 2);
    f.pfnIaSetIndexBuffer(d, index32.value, DXGI_FORMAT_R32_UINT, 1);
    require(runtime.error == E_INVALIDARG, "misaligned index binding was accepted");
    runtime.error = S_OK;
    f.pfnDrawIndexedInstanced(d, 0, UINT32_MAX, UINT32_MAX, INT32_MIN, UINT32_MAX);
    f.pfnDrawInstanced(d, UINT32_MAX, 0, UINT32_MAX, UINT32_MAX);
    f.pfnDrawIndexed(d, 6, 0, -8);
    expect_frame({std::begin(geometry), std::end(geometry)}, "atomic index binding and zero count");

    D3D10DDIARG_INPUT_ELEMENT_DESC instance_input[2]{input[0], input[1]};
    instance_input[1].InputSlot = 7;
    instance_input[1].AlignedByteOffset = 0;
    instance_input[1].InputSlotClass = D3D10_DDI_INPUT_PER_INSTANCE_DATA;
    instance_input[1].InstanceDataStepRate = 2;
    const D3D10DDIARG_CREATEELEMENTLAYOUT instance_elements{instance_input, 2};
    Storage<D3D10DDI_HELEMENTLAYOUT> instance_layout(f.pfnCalcPrivateElementLayoutSize(d, &instance_elements));
    f.pfnCreateElementLayout(d, &instance_elements, instance_layout.value, {});
    f.pfnIaSetInputLayout(d, instance_layout.value);
    const UINT instance_stride = sizeof(std::uint32_t);
    f.pfnIaSetVertexBuffers(d, 7, 1, &instance.value, &instance_stride, &offset);
    begin_frame();
    f.pfnDrawInstanced(d, 3, 3, 0, 1);
    std::vector<RwGpuVertex> expected_instances;
    for (auto instance_color : {instance_data[1], instance_data[1], instance_data[2]}) {
        for (UINT i = 0; i < 3; ++i) {
            auto v = geometry[i];
            v.rgba = instance_color;
            expected_instances.push_back(v);
        }
    }
    expect_frame(expected_instances, "separate stream with instance step rate two");
    f.pfnIaSetInputLayout(d, layout.value);

    // Clearing an already-submitted resource must issue a zero-vertex render
    // before readback; otherwise its old GPU allocation wins over the clear.
    begin_frame();
    expect_frame({}, "clear without draw must update the GPU allocation");
    const auto clear_submissions = runtime.draws;
    f.pfnResourceCopy(d, output.value, color.value);
    check(runtime.error, "readback after clear");
    require(runtime.draws == clear_submissions, "clear submitted twice");
    f.pfnStagingResourceMap(d, output.value, 0, D3D10_DDI_MAP_READ, 0, &mapped);
    check(runtime.error, "map clear-only readback");
    std::memcpy(&value, mapped.pData, sizeof(value));
    require(value == clear, "clear-only readback returned stale image bytes");
    f.pfnStagingResourceUnmap(d, output.value, 0);

    runtime.expected.assign(std::begin(geometry), std::end(geometry));
    const auto draws_before_failure = runtime.draws;
    const auto reads_before_failure = runtime.reads;
    runtime.complete = false;
    render();
    f.pfnResourceCopy(d, output.value, color.value);
    require(runtime.error == DXGI_ERROR_DEVICE_REMOVED && runtime.draws == draws_before_failure + 1 &&
            runtime.reads == reads_before_failure,
            "a draw without a lockable completed result was accepted");
    f.pfnDestroyElementLayout(d, instance_layout.value);
    for (auto r : {index16.value, index32.value, bad_index.value, instance.value}) f.pfnDestroyResource(d, r);
    f.pfnDestroyRasterizerState(d, state.value);
    f.pfnDestroyElementLayout(d, layout.value);
    f.pfnDestroyDepthStencilView(d, depth_view.value);
    f.pfnDestroyRenderTargetView(d, color_view.value);
    for (auto r : {output.value, depth.value, color.value, buffer.value}) f.pfnDestroyResource(d, r);
    for (auto s : {rejected.value, pixel.value, vertex.value}) f.pfnDestroyShader(d, s);
    f.pfnDestroyDevice(d);
    require(runtime.contexts == 0 && !runtime.allocated && !runtime.locked, "UMD context or allocation leaked");
    check(api.pfnCloseAdapter(a), "CloseAdapter");
}
}

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: prime_render_umd_test path-to-umd.dll");
        const HMODULE umd = LoadLibraryA(argv[1]);
        require(umd != nullptr, "load UMD DLL");
        const auto proc = GetProcAddress(umd, "OpenAdapter10_2");
        require(proc != nullptr, "load OpenAdapter10_2");
        PFND3D10DDI_OPENADAPTER open{};
        static_assert(sizeof(open) == sizeof(proc));
        std::memcpy(&open, &proc, sizeof(open));
        exercise(open);
        FreeLibrary(umd);
        std::puts("PRIME_C08_UMD_CALLBACKS_PASS shaders=FXC indexed=16,32 instanced=1 clear_only=1 mode=callback-test");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
