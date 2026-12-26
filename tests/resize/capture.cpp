// Observe the composed edge of the benchmark window. Only timings and edge coordinates
// are saved. No screen image, application text or non-test pixel values are recorded.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>

using Microsoft::WRL::ComPtr;
namespace {
constexpr POINT origin{24, 260}; // Same scanline as driver.cs and the historical samples.
constexpr unsigned backdrop = 0x192029;
int rightEdge(const unsigned* pixels, int width) {
    if ((pixels[width-24] & 0xffffff) != backdrop) return -1;
    for (int x = width-25; x >= 20; --x) {
        const unsigned c = pixels[x] & 0xffffff;
        if ((c & 255) + ((c >> 8) & 255) + ((c >> 16) & 255) > 525)
            return origin.x + x;
    }
    return -1;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) return 1;
    const unsigned width = wcstoul(argv[4], nullptr, 10);
    if (width < 128 || width > 8192 || !SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        return 2;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 3;
    const auto target = MonitorFromPoint(origin, MONITOR_DEFAULTTONULL);
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_OUTPUT_DESC monitor{};
    for (UINT i = 0; !output && SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
        for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, &output)); ++j) {
            if (SUCCEEDED(output->GetDesc(&monitor)) && monitor.Monitor == target) break;
            output.Reset();
        }
        if (!output) adapter.Reset();
    }
    if (!output) return 4;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, &context))) return 5;
    ComPtr<IDXGIOutput1> source;
    if (FAILED(output.As(&source))) return 6;
    ComPtr<IDXGIOutputDuplication> mirror;
    if (FAILED(source->DuplicateOutput(device.Get(), &mirror))) return 7;
    DXGI_OUTDUPL_DESC desc{};
    mirror->GetDesc(&desc);
    if (desc.Rotation != DXGI_MODE_ROTATION_IDENTITY || desc.ModeDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return 8;
    const unsigned left = origin.x - monitor.DesktopCoordinates.left, top = origin.y - monitor.DesktopCoordinates.top;
    if (left + width > desc.ModeDesc.Width || top >= desc.ModeDesc.Height) return 9;
    D3D11_TEXTURE2D_DESC strip{width, 1, 1, 1, desc.ModeDesc.Format, {1,0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    ComPtr<ID3D11Texture2D> copy;
    if (FAILED(device->CreateTexture2D(&strip, nullptr, &copy))) return 10;
    auto file = _wfopen(argv[1], L"wb");
    if (!file) return 11;
    std::fprintf(file, "present,receive,edge,backdrop,accumulated\n");
    auto ready = _wfopen(argv[2], L"wb");
    if (!ready) { std::fclose(file); return 12; }
    std::fclose(ready);
    int result = 0;
    const auto deadline = GetTickCount64() + 60000;
    while (GetFileAttributesW(argv[3]) == INVALID_FILE_ATTRIBUTES) {
        if (GetTickCount64() >= deadline) { result = 13; break; }
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        auto hr = mirror->AcquireNextFrame(60, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) { result = 14; break; }
        if (info.LastPresentTime.QuadPart) {
            ComPtr<ID3D11Texture2D> frame;
            if (SUCCEEDED(resource.As(&frame))) {
                D3D11_BOX area{left, top, 0, left+width, top+1, 1};
                context->CopySubresourceRegion(copy.Get(), 0, 0, 0, 0, frame.Get(), 0, &area);
                D3D11_MAPPED_SUBRESOURCE map{};
                if (SUCCEEDED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                    const auto edge = rightEdge(static_cast<const unsigned*>(map.pData), width);
                    LARGE_INTEGER receive;
                    QueryPerformanceCounter(&receive);
                    std::fprintf(file, "%lld,%lld,%d,%u,%u\n", info.LastPresentTime.QuadPart, receive.QuadPart,
                                 edge, edge >= 0 ? backdrop : 0, info.AccumulatedFrames);
                    context->Unmap(copy.Get(), 0);
                }
            }
        }
        if (FAILED(mirror->ReleaseFrame())) { result = 15; break; }
    }
    if (std::fclose(file)) return 16;
    return result;
}
