#include "Screenshot.h"

#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

bool SavePngBgr24(const std::wstring& path, UINT width, UINT height, const std::vector<uint8_t>& pixels,
                  std::wstring& errorMessage)
{
    auto fail = [&errorMessage](const wchar_t* step, HRESULT hr)
    {
        wchar_t buffer[256];
        swprintf_s(buffer, L"%s に失敗しました (HRESULT = 0x%08X)", step, static_cast<unsigned int>(hr));
        errorMessage = buffer;
        return false;
    };

    if (pixels.size() < static_cast<size_t>(width) * height * 3)
    {
        errorMessage = L"画像のデータが足りません";
        return false;
    }

    // WIC を使うには COM の初期化（CoInitializeEx）が必要（main.cpp で行っている）
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return fail(L"WIC ファクトリの作成", hr);

    ComPtr<IWICStream> stream;
    hr = factory->CreateStream(&stream);
    if (FAILED(hr)) return fail(L"ストリームの作成", hr);
    hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) return fail(L"ファイルを開く処理", hr);

    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (FAILED(hr)) return fail(L"PNG エンコーダーの作成", hr);
    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) return fail(L"エンコーダーの初期化", hr);

    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> properties;
    hr = encoder->CreateNewFrame(&frame, &properties);
    if (FAILED(hr)) return fail(L"フレームの作成", hr);
    hr = frame->Initialize(properties.Get());
    if (FAILED(hr)) return fail(L"フレームの初期化", hr);
    hr = frame->SetSize(width, height);
    if (FAILED(hr)) return fail(L"画像サイズの設定", hr);

    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    hr = frame->SetPixelFormat(&format);
    if (FAILED(hr)) return fail(L"ピクセル形式の設定", hr);
    if (format != GUID_WICPixelFormat24bppBGR)
    {
        errorMessage = L"PNG エンコーダーが 24bit BGR に対応していません";
        return false;
    }

    hr = frame->WritePixels(height, width * 3, static_cast<UINT>(pixels.size()), const_cast<BYTE*>(pixels.data()));
    if (FAILED(hr)) return fail(L"ピクセルの書き込み", hr);
    hr = frame->Commit();
    if (FAILED(hr)) return fail(L"フレームの確定", hr);
    hr = encoder->Commit();
    if (FAILED(hr)) return fail(L"ファイルの書き込み", hr);
    return true;
}
