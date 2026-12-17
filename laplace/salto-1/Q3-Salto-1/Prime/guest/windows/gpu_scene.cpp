#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include "gpu_transport.h"
#include "gpu_scene_shaders.h"
#include "prime_wddm_adapter.h"
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
constexpr unsigned width = 640, height = 480;
constexpr std::uint32_t clear = 0xff1e140a, red = 0xff0000ff, green = 0xff00ff00, blue = 0xffff0000;
constexpr std::array<RwGpuVertex, 9> scene{{
    {-.7f,-.55f,.2f,1,red}, {.7f,-.55f,.2f,1,red}, {0,.65f,.2f,1,red},
    {-.85f,-.7f,.8f,1,green}, {.85f,-.7f,.8f,1,green}, {0,.85f,.8f,1,green},
    {-.65f,.4f,.3f,1,blue}, {-1.3f,.65f,.3f,1,blue}, {-.7f,.95f,.3f,1,blue}
}};
constexpr std::array<std::array<unsigned, 3>, 4> checks{{
    {320, 240, red}, {320, 63, green}, {34, 81, blue}, {639, 479, clear}
}};

void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(result));
        throw std::runtime_error(operation);
    }
}

ComPtr<ID3DBlob> compile(const char* program, const char* target) {
    ComPtr<ID3DBlob> shader, errors;
    const auto hr = D3DCompile(program, std::strlen(program), nullptr, nullptr, nullptr,
                               "main", target, D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
    if (errors) std::fwrite(errors->GetBufferPointer(), 1, errors->GetBufferSize(), stderr);
    check(hr, target);
    return shader;
}

std::array<std::uint32_t, checks.size()> render_d3d11(IDXGIAdapter1* adapter = nullptr,
                                                    std::uint32_t* display = nullptr) {
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> c;
    const auto type = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_WARP;
    constexpr D3D_FEATURE_LEVEL feature = D3D_FEATURE_LEVEL_9_1;
    check(D3D11CreateDevice(adapter, type, nullptr, 0, adapter ? &feature : nullptr, adapter ? 1 : 0,
                            D3D11_SDK_VERSION,
                            &d, nullptr, &c), "D3D11 device");
    auto vs = compile(scene_vs, adapter ? "vs_4_0_level_9_1" : "vs_4_0");
    auto ps = compile(scene_ps, adapter ? "ps_4_0_level_9_1" : "ps_4_0");
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    check(d->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex), "vertex shader");
    check(d->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel), "pixel shader");
    D3D11_INPUT_ELEMENT_DESC elements[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0}
    };
    ComPtr<ID3D11InputLayout> layout;
    check(d->CreateInputLayout(elements, 2, vs->GetBufferPointer(), vs->GetBufferSize(), &layout), "layout");
    D3D11_BUFFER_DESC vbo{};
    vbo.ByteWidth = sizeof(scene);
    vbo.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbo.Usage = D3D11_USAGE_IMMUTABLE;
    D3D11_SUBRESOURCE_DATA data{};
    data.pSysMem = scene.data();
    ComPtr<ID3D11Buffer> positions;
    check(d->CreateBuffer(&vbo, &data, &positions), "vertices");

    D3D11_TEXTURE2D_DESC image{};
    image.Width = width; image.Height = height;
    image.MipLevels = 1; image.ArraySize = 1; image.SampleDesc.Count = 1;
    image.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    image.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, depth, output;
    check(d->CreateTexture2D(&image, nullptr, &target), "D3D render target");
    image.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    image.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    check(d->CreateTexture2D(&image, nullptr, &depth), "D3D depth target");
    image.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    image.BindFlags = 0;
    image.Usage = D3D11_USAGE_STAGING;
    image.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(d->CreateTexture2D(&image, nullptr, &output), "D3D staging");
    ComPtr<ID3D11RenderTargetView> color_view;
    ComPtr<ID3D11DepthStencilView> depth_view;
    check(d->CreateRenderTargetView(target.Get(), nullptr, &color_view), "D3D target view");
    check(d->CreateDepthStencilView(depth.Get(), nullptr, &depth_view), "D3D depth view");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> state;
    check(d->CreateRasterizerState(&raster, &state), "D3D rasterizer");
    D3D11_DEPTH_STENCIL_DESC depth_options{};
    depth_options.DepthEnable = TRUE;
    depth_options.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    depth_options.DepthFunc = D3D11_COMPARISON_LESS;
    ComPtr<ID3D11DepthStencilState> depth_state;
    check(d->CreateDepthStencilState(&depth_options, &depth_state), "D3D depth test");
    const D3D11_VIEWPORT viewport{0, 0, width, height, 0, 1};
    c->RSSetState(state.Get());
    c->RSSetViewports(1, &viewport);
    ID3D11RenderTargetView* views[]{color_view.Get()};
    c->OMSetRenderTargets(1, views, depth_view.Get());
    c->OMSetDepthStencilState(depth_state.Get(), 0);
    const float background[]{10 / 255.f, 20 / 255.f, 30 / 255.f, 1};
    c->ClearRenderTargetView(color_view.Get(), background);
    c->ClearDepthStencilView(depth_view.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    const UINT stride = sizeof(RwGpuVertex), offset = 0;
    ID3D11Buffer* buffers[]{positions.Get()};
    c->IASetInputLayout(layout.Get());
    c->IASetVertexBuffers(0, 1, buffers, &stride, &offset);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vertex.Get(), nullptr, 0);
    c->PSSetShader(pixel.Get(), nullptr, 0);
    c->Draw(static_cast<UINT>(scene.size()), 0);
    c->CopyResource(output.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(c->Map(output.Get(), 0, D3D11_MAP_READ, 0, &mapped), "D3D readback");
    std::array<std::uint32_t, checks.size()> pixels{};
    for (std::size_t i = 0; i < checks.size(); ++i) {
        const auto* sample = static_cast<const std::uint8_t*>(mapped.pData) +
                             checks[i][1] * mapped.RowPitch + checks[i][0] * 4;
        std::memcpy(&pixels[i], sample, sizeof(pixels[i]));
    }
    if (display) {
        for (unsigned y = 0; y < height; ++y) {
            const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch;
            for (unsigned x = 0; x < width; ++x) {
                const auto* rgba = row + x * 4;
                display[y * width + x] = (std::uint32_t(rgba[0]) << 16) |
                                        (std::uint32_t(rgba[1]) << 8) | rgba[2];
            }
        }
    }
    c->Unmap(output.Get(), 0);
    check(d->GetDeviceRemovedReason(), "D3D device status after readback");
    return pixels;
}

struct SceneWindow {
    const std::uint32_t* bgrx;
    bool presented = false;
};

LRESULT CALLBACK paint_scene(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    } else if (message == WM_PAINT) {
        auto* scene_window = reinterpret_cast<SceneWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -static_cast<LONG>(height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        const auto result = SetDIBitsToDevice(dc, 0, 0, width, height, 0, 0, 0, height,
                                               scene_window->bgrx, &info, DIB_RGB_COLORS);
        scene_window->presented |= result == static_cast<int>(height);
        EndPaint(window, &paint);
        return 0;
    } else if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void show_scene(const std::uint32_t* pixels) {
    SceneWindow scene_window{pixels};
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = paint_scene;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"ReversePrimeScene";
    if (!RegisterClassW(&window_class)) throw std::runtime_error("Register graphics test window");
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT bounds{0, 0, width, height};
    if (!AdjustWindowRect(&bounds, style, FALSE)) throw std::runtime_error("Size graphics test window");
    const HWND window = CreateWindowExW(0, window_class.lpszClassName, L"REVERSE PrimeVGC", style,
        CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
        nullptr, nullptr, window_class.hInstance, &scene_window);
    if (!window) throw std::runtime_error("Open graphics test window");
    ShowWindow(window, SW_SHOWNORMAL);
    UpdateWindow(window);
    if (!scene_window.presented) {
        DestroyWindow(window);
        throw std::runtime_error("Windows did not paint the PrimeVGC image");
    }
    std::puts("PRIME_C08_WDDM_PRESENT_PASS output=windows-window");
    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (result < 0) {
        DestroyWindow(window);
        throw std::runtime_error("Read graphics test window events");
    }
}

class GuestGpu {
public:
    GuestGpu() {
        device_ = CreateFileW(RWGPU_DEVICE_PATH, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (device_ != INVALID_HANDLE_VALUE) return;
        std::fprintf(stderr, "REVERSE Prime PCI transport failed to open (Win32 %lu)\n", GetLastError());
        throw std::runtime_error("PCI transport unavailable");
    }
    ~GuestGpu() { CloseHandle(device_); }
    GuestGpu(const GuestGpu&) = delete;
    GuestGpu& operator=(const GuestGpu&) = delete;

    void cmd(DWORD op, void* input, DWORD input_bytes, void* data, DWORD bytes, DWORD expected) {
        DWORD written = 0;
        if (DeviceIoControl(device_, op, input, input_bytes, data, bytes, &written, nullptr) &&
            written == expected) return;
        std::fprintf(stderr, "REVERSE Prime command 0x%lx failed (Win32 %lu, %lu bytes)\n",
                     op, GetLastError(), written);
        throw std::runtime_error("PCI command failed");
    }

    void transfer(DWORD op, std::uint64_t offset, std::uint8_t* bytes, DWORD size) {
        RwGpuVramTransfer transfer{offset, RWGPU_ABI, size};
        cmd(op, &transfer, sizeof(transfer), bytes, size, op == RWGPU_IOCTL_UPLOAD ? 0 : size);
    }

private:
    HANDLE device_;
};

void verify_effects(std::uint64_t population) {
    GuestGpu device;
    const auto count = static_cast<unsigned>(population < 1024 ? population : 1024);
    const RwGpuEffectsRequest request{width, height, clear, 0,
        {RWGPU_EFFECTS_ABI, count, population, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}};
    std::vector<std::uint8_t> packet(sizeof(request) + count * sizeof(RwGpuEffectAnchor));
    std::memcpy(packet.data(), &request, sizeof(request));
    constexpr std::array<std::uint32_t, 4> tint{0x00ff9050, 0x0064d9ff, 0x00f468c8, 0x0076ff89};
    for (unsigned i = 0; i < count; ++i) {
        const auto slot = i / 2;
        const auto color = tint[slot % tint.size()] | ((slot % 7 ? 9U : 180U) << 24);
        const RwGpuEffectAnchor anchor{population / count + (i < population % count),
            ((slot % 32) + .5f) / 16 - 1, ((slot / 32) + .5f) / 8 - 1,
            0.f, (slot % 7 ? 9.f : 15.f) / height, color, 0};
        std::memcpy(packet.data() + sizeof(request) + i * sizeof(anchor), &anchor, sizeof(anchor));
    }
    static_assert(sizeof(RwGpuEffectsResult) == 2 * sizeof(std::uint32_t));
    std::vector<std::uint32_t> frame(width * height + 2);
    const auto output = static_cast<DWORD>(frame.size() * sizeof(frame[0]));
    device.cmd(RWGPU_IOCTL_DRAW_EFFECTS, packet.data(), static_cast<DWORD>(packet.size()),
               frame.data(), output, output);
    RwGpuEffectsResult result{};
    std::memcpy(&result, frame.data(), sizeof(result));
    if (!result.submitted || result.submitted > count || result.merged > count - result.submitted)
        throw std::runtime_error("Invalid PrimeVGC effect counts");
    std::printf("PRIME_C08_WINDOWS_EFFECTS_PASS logical=%llu anchors=%u submitted=%u merged=%u\n",
                static_cast<unsigned long long>(population), count, result.submitted, result.merged);
    show_scene(frame.data() + 2);
}

// Round-trip the last byte and restore its original basis state. A
// non-basis value is returned by the driver as unavailable before any store.
void verify_quantum() {
    GuestGpu gpu;
    RwGpuQuantumRequest load{RWGPU_LOGICAL_BYTES - 1, 0, RWGPU_ABI, RWGPU_QUANTUM_LOAD, 1, 0};
    std::uint8_t original = 0, actual = 0;
    gpu.cmd(RWGPU_IOCTL_QUANTUM, &load, sizeof(load), &original, 1, 1);
    const auto store = [&](std::uint8_t value) {
        std::array<std::uint8_t, sizeof(RwGpuQuantumRequest) + 1> packet{};
        auto request = load;
        request.operation = RWGPU_QUANTUM_STORE;
        std::memcpy(packet.data(), &request, sizeof(request));
        packet.back() = value;
        gpu.cmd(RWGPU_IOCTL_QUANTUM, packet.data(), DWORD(packet.size()), nullptr, 0, 0);
    };
    const auto expected = std::uint8_t(original ^ 0x5a);
    store(expected);
    try { gpu.cmd(RWGPU_IOCTL_QUANTUM, &load, sizeof(load), &actual, 1, 1); }
    catch (...) { store(original); throw; }
    store(original);
    if (actual != expected) throw std::runtime_error("Quantum VRAM readback mismatch");
    std::puts("PRIME_QUANTUM_WINDOWS_PASS last_byte=119999999999");
}

void verify_pixels(const std::vector<std::uint8_t>& result,
                   const std::array<std::uint32_t, checks.size()>& expected) {
    for (std::size_t i = 0; i < checks.size(); ++i) {
        const auto* p = result.data() + (checks[i][1] * width + checks[i][0]) * 4;
        const auto color = 0xff000000U | (std::uint32_t(p[0]) << 16) | (std::uint32_t(p[1]) << 8) | p[2];
        if (color != expected[i]) {
            std::fprintf(stderr, "PCI color (%u,%u) %08x expected %08x\n",
                         checks[i][0], checks[i][1], color, expected[i]);
            throw std::runtime_error("REgraphics differs from Direct3D oracle");
        }
    }
}

void verify_guest(const std::array<std::uint32_t, checks.size()>& expected) {
    GuestGpu device;
    struct Packet {
        RwGpuDrawRequest request;
        std::array<RwGpuVertex, scene.size()> vertices;
    } packet{{RWGPU_ABI, width, height, clear, static_cast<std::uint32_t>(scene.size())}, scene};
    static_assert(sizeof(Packet) == sizeof(RwGpuDrawRequest) + sizeof(scene));
    std::vector<std::uint8_t> result(width * height * 4);
    const auto bytes = static_cast<DWORD>(result.size());
    auto start = std::chrono::steady_clock::now();
    device.cmd(RWGPU_IOCTL_DRAW, &packet, sizeof(packet), result.data(), bytes, bytes);
    verify_pixels(result, expected);
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("PRIME_C08_WINDOWS_PCI_SCENE_PASS oracle=D3D11-WARP compared_pixels=%zu roundtrip_us=%lld\n",
                checks.size(), static_cast<long long>(elapsed));
}

void verify_primevgc(const std::array<std::uint32_t, checks.size()>& expected) {
    GuestGpu device;
    RwGpuDmaInfo info{};
    device.cmd(RWGPU_IOCTL_GET_DMA, nullptr, 0, &info, sizeof(info), sizeof(info));
    constexpr std::uint64_t offset = 108ULL << 30;
    constexpr unsigned caps = RWGPU_CAP_DIRECT_VRAM | RWGPU_CAP_DRAW_VRAM | RWGPU_CAP_COLOR_DMA;
    if (info.logical_bytes != RWGPU_LOGICAL_BYTES || (info.capabilities & caps) != caps ||
        info.transfer_bytes < sizeof(scene) || info.transfer_bytes > RWGPU_DIRECT_TRANSFER_BYTES)
        throw std::runtime_error("PrimeVGC DMA capabilities do not match this fixture");
    const auto size = info.transfer_bytes;
    std::vector<std::uint8_t> original(size), payload(size), returned(size), color(width * height * 4);
    device.transfer(RWGPU_IOCTL_DOWNLOAD, offset, original.data(), size);
    std::uint32_t random = 0xd32f405a;
    for (auto& byte : payload) {
        random ^= random << 13; random ^= random >> 17; random ^= random << 5;
        byte = static_cast<std::uint8_t>(random);
    }
    std::memcpy(payload.data(), scene.data(), sizeof(scene));
    const auto run = [&] {
        device.transfer(RWGPU_IOCTL_UPLOAD, offset, payload.data(), size);
        device.transfer(RWGPU_IOCTL_DOWNLOAD, offset, returned.data(), size);
        if (returned != payload) throw std::runtime_error("PrimeVGC PCI DMA payload changed");
        RwGpuDrawVramRequest request{offset, {RWGPU_ABI, width, height, clear,
                                            static_cast<std::uint32_t>(scene.size())}, 0};
        const auto bytes = static_cast<DWORD>(color.size());
        device.cmd(RWGPU_IOCTL_DRAW_VRAM, &request, sizeof(request), color.data(), bytes, bytes);
        verify_pixels(color, expected);
    };
    const auto start = std::chrono::steady_clock::now();
    try { run(); }
    catch (...) {
        device.transfer(RWGPU_IOCTL_UPLOAD, offset, original.data(), size);
        throw;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count();
    device.transfer(RWGPU_IOCTL_UPLOAD, offset, original.data(), size);
    std::printf("PRIME_C08_WINDOWS_PRIMEVGC_PASS bytes=%lu pixels=%zu roundtrip_and_draw_us=%lld\n",
                static_cast<unsigned long>(size), checks.size(), static_cast<long long>(elapsed));
}

void verify_ether_mask() {
    GuestGpu device;
    constexpr std::uint64_t offset = RWGPU_LOGICAL_BYTES - 1;
    RwGpuQuantumRequest load{offset, 0, RWGPU_ABI, RWGPU_QUANTUM_LOAD, 1, 0};
    std::uint8_t original;
    device.cmd(RWGPU_IOCTL_QUANTUM, &load, sizeof(load), &original, 1, 1);
    const auto write_mask = [&](std::uint8_t value) {
        struct { RwGpuQuantumRequest header; std::uint8_t byte; } packet{
            {offset, 0, RWGPU_ABI, RWGPU_QUANTUM_STORE, 1, 0}, value};
        device.cmd(RWGPU_IOCTL_QUANTUM, &packet, sizeof(packet.header) + 1, nullptr, 0, 0);
    };
    const DWORD bytes = width * height * 4;
    std::vector<std::uint8_t> reference(bytes), actual(bytes);
    struct { RwGpuDrawRequest header; std::array<RwGpuVertex, 6> vertices; } selected{
        {RWGPU_ABI, width, height, clear, 6}, {}};
    std::memcpy(selected.vertices.data(), scene.data() + 3, sizeof(selected.vertices));
    device.cmd(RWGPU_IOCTL_DRAW, &selected, sizeof(selected), reference.data(), bytes, bytes);
    struct { RwGpuDrawVramRequest header; decltype(scene) vertices; } full{
        {offset, {RWGPU_ABI, width, height, clear, static_cast<unsigned>(scene.size())}, 0}, scene};
    write_mask(6); // Preserve triangle order, omit the foreground red triangle.
    try {
        device.cmd(RWGPU_IOCTL_DRAW_ETHER_MASK, &full, sizeof(full.header) + sizeof(scene),
                   actual.data(), bytes, bytes);
        if (actual != reference) throw std::runtime_error("Ether mask changed the reference pixels");
    } catch (...) {
        write_mask(original);
        throw;
    }
    write_mask(original);
    std::puts("PRIME_C08_WINDOWS_ETHER_MASK_PASS input_triangles=3 selected=2 exact_pixels=307200");
}

void verify_reference(const std::array<std::uint32_t, checks.size()>& samples) {
    for (std::size_t i = 0; i < checks.size(); ++i) {
        if (samples[i] != checks[i][2]) {
            std::fprintf(stderr, "D3D11 color (%u,%u) %08x expected %08x\n",
                         checks[i][0], checks[i][1], samples[i], checks[i][2]);
            throw std::runtime_error("Direct3D fixture differs from pixel oracle");
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--effects") {
            std::uint64_t population = 369'000'000'000;
            if (argc == 3) {
                const std::string_view value(argv[2]);
                const auto end = value.data() + value.size();
                const auto parsed = std::from_chars(value.data(), end, population);
                if (parsed.ec != std::errc{} || parsed.ptr != end || !population)
                    throw std::invalid_argument("Effects population must be a positive 64-bit integer");
            }
            verify_effects(population);
            return 0;
        }
        if (argc == 2 && (std::string_view(argv[1]) == "--quantum-checkpoint" ||
                          std::string_view(argv[1]) == "--quantum-restore")) {
            const bool save = std::string_view(argv[1]) == "--quantum-checkpoint";
            GuestGpu gpu;
            RwGpuQuantumRequest cmd{0, 0, RWGPU_ABI,
                save ? unsigned(RWGPU_QUANTUM_CHECKPOINT_STATE) : unsigned(RWGPU_QUANTUM_RESTORE_STATE), 0, 0};
            gpu.cmd(RWGPU_IOCTL_QUANTUM, &cmd, sizeof(cmd), nullptr, 0, 0);
            std::puts(save ? "Shared Ether state saved to qSSD" : "Shared Ether state restored from qSSD");
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--ether-mask") {
            verify_ether_mask();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--quantum") {
            verify_quantum();
            return 0;
        }
        const bool present = argc == 2 && std::string_view(argv[1]) == "--wddm-present";
        if (present || (argc == 2 && std::string_view(argv[1]) == "--wddm")) {
            const auto adapter = prime_wddm::find_adapter();
            if (!adapter) {
                std::fprintf(stderr, "PRIME_C08_WDDM_ADAPTER_ABSENT pci=1b36:c083\n");
                return 3;
            }
            const prime_wddm::Adapter transport(*adapter.Get());
            const auto before = transport.query();
            std::vector<std::uint32_t> display(present ? width * height : 0);
            const auto actual = render_d3d11(adapter.Get(), present ? display.data() : nullptr);
            const auto after = transport.query();
            if (!after.last_scheduled_draw_ticket ||
                before.last_scheduled_draw_ticket == after.last_scheduled_draw_ticket ||
                after.last_draw_ticket != after.last_scheduled_draw_ticket)
                throw std::runtime_error("Direct3D did not retire a new Dxgkrnl submission on PrimeVGC");
            const auto reference = render_d3d11();
            verify_reference(reference);
            if (actual != reference)
                throw std::runtime_error("WDDM rendering differs from the Direct3D oracle");
            std::printf("PRIME_C08_WDDM_SCENE_PASS pci=1b36:c083 ticket=%u samples=%zu scheduler=dxgkrnl\n",
                        after.last_scheduled_draw_ticket, checks.size());
            if (present) show_scene(display.data());
            return 0;
        }
        const auto samples = render_d3d11();
        verify_reference(samples);
        std::printf("PRIME_C08_DIRECT3D_REFERENCE_PASS pixels=%zu device=WARP\n", checks.size());
        if (argc == 2 && std::string_view(argv[1]) == "--reference") return 0;
        if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--primevgc"))
            verify_primevgc(samples);
        else if (argc == 2 && std::string_view(argv[1]) == "--staged") verify_guest(samples);
        else throw std::runtime_error("Usage: prime_gpu_scene [--reference | --primevgc | --staged | --wddm | --wddm-present | --effects [population] | --ether-mask | --quantum | --quantum-checkpoint | --quantum-restore]");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
