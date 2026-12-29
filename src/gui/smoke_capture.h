#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <new>
#include <string>

namespace bsi_gui {

// Smoke tests only. Call on the render thread after drawing and before Present.
// Only copy buffer zero of the supplied swap chain, including when its window is hidden.
inline bool CaptureSmokeFrame(IDXGISwapChain* swap, const std::wstring& path) {
    if (!swap || path.empty()) return false;
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(back.GetAddressOf()))) || !back) return false;

    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    if (!desc.Width || !desc.Height || desc.SampleDesc.Count != 1 || desc.ArraySize != 1 ||
        desc.MipLevels != 1 || (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
                               desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return false;

    ComPtr<ID3D11Device> device;
    back->GetDevice(device.GetAddressOf());
    if (!device) return false;
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(context.GetAddressOf());
    if (!context) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = 0;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()))) return false;

    constexpr DWORD offset = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    const uint64_t size = uint64_t{desc.Width} * desc.Height * 4;
    if (size > MAXDWORD - offset) return false;
    const DWORD bytes = static_cast<DWORD>(size);
    const DWORD stride = desc.Width * 4;
    std::unique_ptr<BYTE[]> pixels(new (std::nothrow) BYTE[bytes]);
    if (!pixels) return false;

    context->CopyResource(staging.Get(), back.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const bool readable = mapped.pData && mapped.RowPitch >= stride;
    if (readable) {
        for (UINT y = 0; y < desc.Height; ++y) {
            const auto* src = static_cast<const BYTE*>(mapped.pData) + y * mapped.RowPitch;
            auto* dst = pixels.get() + y * stride;
            for (UINT x = 0; x < stride; x += 4) {
                dst[x] = src[x + 2]; // D3D RGBA -> BMP BGRX
                dst[x + 1] = src[x + 1];
                dst[x + 2] = src[x];
                dst[x + 3] = 255;
            }
        }
    }
    context->Unmap(staging.Get(), 0);
    if (!readable) return false;

    BITMAPFILEHEADER header{};
    header.bfType = 0x4D42;
    header.bfOffBits = offset;
    header.bfSize = offset + bytes;
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = static_cast<LONG>(desc.Width);
    info.biHeight = -static_cast<LONG>(desc.Height); // top-down, as rendered
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = bytes;

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const auto write = [file](const void* data, DWORD length) {
        DWORD written = 0;
        return WriteFile(file, data, length, &written, nullptr) && written == length;
    };
    const bool ok = write(&header, sizeof(header)) && write(&info, sizeof(info)) && write(pixels.get(), bytes);
    const bool closed = CloseHandle(file) != FALSE;
    return ok && closed;
}

} // namespace bsi_gui
