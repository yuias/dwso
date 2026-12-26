#include "shell/windows/d2d_canvas.h"

#include <objbase.h>
#include <wincodec.h>
#include <wil/com.h>
#include <wil/result.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <utility>

#include "shell/windows/dwrite_text.h"

namespace dwso {
namespace {

// Fills up to this thickness are lines: the caret and the underlines of a composition.
constexpr float kThickestLine = 2;

D2D1_COLOR_F toD2D(const Color& color) { return D2D1::ColorF(color.r, color.g, color.b, color.a); }

// The thickness of a line in device pixels, rounded down as browsers do for borders: the design is made in one.
float linePixels(float width, float scale) { return std::max(1.0F, std::floor(width * scale)); }

// The same for both kinds of target, so that an off-screen picture shows what a window shows.
D2D1_BITMAP_PROPERTIES1 bitmapProperties(D2D1_BITMAP_OPTIONS options) {
    return D2D1::BitmapProperties1(options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
}

}  // namespace

D2DCanvas::D2DCanvas(Renderer renderer) {
    THROW_IF_FAILED(::D3D11CreateDevice(
            nullptr, renderer == Renderer::Software ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS, nullptr, 0,
            D3D11_SDK_VERSION, device_.put(), nullptr, nullptr));
    wil::com_ptr<ID2D1Factory1> factory;
    THROW_IF_FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.put()));
    wil::com_ptr<ID2D1Device> device;
    THROW_IF_FAILED(factory->CreateDevice(device_.query<IDXGIDevice>().get(), device.put()));
    THROW_IF_FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context_.put()));
    THROW_IF_FAILED(context_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), brush_.put()));
}

wil::com_ptr<ID2D1Bitmap1> D2DCanvas::createBitmap(UINT width, UINT height) {
    wil::com_ptr<ID2D1Bitmap1> bitmap;
    THROW_IF_FAILED(context_->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0,
                                           bitmapProperties(D2D1_BITMAP_OPTIONS_TARGET), bitmap.put()));
    return bitmap;
}

std::vector<uint32_t> D2DCanvas::readPixels(ID2D1Bitmap1* bitmap) {
    // A bitmap that can be drawn into cannot be mapped, so the pixels go through a copy.
    const D2D1_SIZE_U size = bitmap->GetPixelSize();
    wil::com_ptr<ID2D1Bitmap1> copy;
    THROW_IF_FAILED(context_->CreateBitmap(
            size, nullptr, 0, bitmapProperties(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW),
            copy.put()));
    THROW_IF_FAILED(copy->CopyFromBitmap(nullptr, bitmap, nullptr));

    std::vector<uint32_t> pixels(size_t{size.width} * size.height);
    D2D1_MAPPED_RECT mapped{};
    THROW_IF_FAILED(copy->Map(D2D1_MAP_OPTIONS_READ, &mapped));
    for (size_t row = 0; row < size.height; ++row) {
        std::memcpy(&pixels[row * size.width], mapped.bits + row * mapped.pitch, size_t{size.width} * 4);
    }
    THROW_IF_FAILED(copy->Unmap());
    // The targets ignore alpha, so what is in that byte means nothing.
    for (uint32_t& pixel : pixels) pixel |= 0xFF000000;
    return pixels;
}

void D2DCanvas::beginDraw(ID2D1Bitmap1* target, float dpi, const Color& background) {
    context_->SetTarget(target);
    context_->SetDpi(dpi, dpi);
    scale_ = dpi / 96;
    context_->BeginDraw();
    context_->Clear(toD2D(background));
}

void D2DCanvas::endDraw() {
    const HRESULT result = context_->EndDraw();
    // The context would keep the target alive.
    context_->SetTarget(nullptr);
    THROW_IF_FAILED(result);
}

void D2DCanvas::fillRect(const Rect& rect, const Color& color, float radius) {
    D2D1_RECT_F area = snap(rect);
    // Rounding both edges would make a line one pixel thicker or thinner depending on where it is. So the thickness of
    // a line is rounded by itself, and the line is centred where it was asked for, which keeps a caret that ends at a
    // clip edge inside the clip.
    const auto snapLine = [this](float position, float length, float& near_edge, float& far_edge) {
        const float pixels = linePixels(length, scale_);
        const float first = std::round((position + length / 2) * scale_ - pixels / 2);
        near_edge = first / scale_;
        far_edge = (first + pixels) / scale_;
    };
    if (rect.width > 0 && rect.width <= kThickestLine) snapLine(rect.x, rect.width, area.left, area.right);
    if (rect.height > 0 && rect.height <= kThickestLine) snapLine(rect.y, rect.height, area.top, area.bottom);
    brush_->SetColor(toD2D(color));
    if (radius > 0) {
        context_->FillRoundedRectangle(D2D1::RoundedRect(area, radius, radius), brush_.get());
    } else {
        context_->FillRectangle(area, brush_.get());
    }
}

void D2DCanvas::strokeRect(const Rect& rect, const Color& color, float width, float radius) {
    const float line = linePixels(width, scale_) / scale_;
    // Direct2D centres a line on its path, so the path lies half a line inside the rectangle.
    const float half = line / 2;
    D2D1_RECT_F path = snap(rect);
    path.left += half;
    path.top += half;
    path.right -= half;
    path.bottom -= half;
    const float corner = std::max(0.0F, radius - half);
    brush_->SetColor(toD2D(color));
    if (corner > 0) {
        context_->DrawRoundedRectangle(D2D1::RoundedRect(path, corner, corner), brush_.get(), line);
    } else {
        context_->DrawRectangle(path, brush_.get(), line);
    }
}

void D2DCanvas::pushClip(const Rect& rect) { context_->PushAxisAlignedClip(snap(rect), D2D1_ANTIALIAS_MODE_ALIASED); }

void D2DCanvas::popClip() { context_->PopAxisAlignedClip(); }

void D2DCanvas::drawText(const TextLayout& layout, Point top_left, const Color& color) {
    brush_->SetColor(toD2D(color));
    context_->DrawTextLayout(D2D1::Point2F(top_left.x, top_left.y), static_cast<const DWriteTextLayout&>(layout).get(),
                             brush_.get(), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

D2D1_RECT_F D2DCanvas::snap(const Rect& rect) const {
    const auto edge = [this](float length) { return std::round(length * scale_) / scale_; };
    return D2D1::RectF(edge(rect.x), edge(rect.y), edge(rect.x + rect.width), edge(rect.y + rect.height));
}

SwapChain::SwapChain(D2DCanvas& canvas, HWND window, UINT width, UINT height) {
    wil::com_ptr<IDXGIAdapter> adapter;
    THROW_IF_FAILED(wil::com_query<IDXGIDevice>(canvas.device())->GetAdapter(adapter.put()));
    wil::com_ptr<IDXGIFactory2> factory;
    // __uuidof is a Microsoft extension, which -Wpedantic reports outside system headers, also from IID_PPV_ARGS.
    THROW_IF_FAILED(adapter->GetParent(__extension__ __uuidof(IDXGIFactory2), factory.put_void()));

    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = width;
    description.Height = height;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    THROW_IF_FAILED(
            factory->CreateSwapChainForHwnd(canvas.device(), window, &description, nullptr, nullptr, chain_.put()));
    createBackBuffer(canvas);
}

void SwapChain::present() { THROW_IF_FAILED(chain_->Present(0, 0)); }

void SwapChain::resize(D2DCanvas& canvas, UINT width, UINT height) {
    // The buffers cannot change while something refers to them.
    back_buffer_.reset();
    THROW_IF_FAILED(chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0));
    createBackBuffer(canvas);
}

void SwapChain::createBackBuffer(D2DCanvas& canvas) {
    // With Direct3D 11, buffer 0 is always the one to draw into next.
    wil::com_ptr<IDXGISurface> surface;
    THROW_IF_FAILED(chain_->GetBuffer(0, __extension__ __uuidof(IDXGISurface), surface.put_void()));
    THROW_IF_FAILED(canvas.context()->CreateBitmapFromDxgiSurface(
            surface.get(), bitmapProperties(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW),
            back_buffer_.put()));
}

void writePng(const std::filesystem::path& file, UINT width, UINT height, std::vector<uint32_t> pixels) {
    const auto factory = wil::CoCreateInstance<IWICImagingFactory>(CLSID_WICImagingFactory, CLSCTX_INPROC_SERVER);
    wil::com_ptr<IWICStream> stream;
    THROW_IF_FAILED(factory->CreateStream(stream.put()));
    THROW_IF_FAILED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE));
    wil::com_ptr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    THROW_IF_FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    THROW_IF_FAILED(encoder->CreateNewFrame(frame.put(), nullptr));
    THROW_IF_FAILED(frame->Initialize(nullptr));
    THROW_IF_FAILED(frame->SetSize(width, height));
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    THROW_IF_FAILED(frame->WritePixels(height, width * 4, static_cast<UINT>(pixels.size() * 4),
                                       reinterpret_cast<BYTE*>(pixels.data())));
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
}

}  // namespace dwso
