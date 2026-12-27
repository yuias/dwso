#include "shell/windows/d2d_canvas.h"

#include <objbase.h>
#include <wincodec.h>
#include <wil/com.h>
#include <wil/result.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <numbers>
#include <utility>

#include "shell/windows/dwrite_text.h"

namespace dwso {
namespace {

// Fills up to this thickness are lines: the caret and the underlines of a composition.
constexpr float kThickestLine = 2;
// Icons are drawn in a square of this many units.
constexpr float kIconSize = 16;
// Sizes of shadows that are kept. A window has few popups and dialogs, but their size can change with the window.
constexpr size_t kMaxShadowMasks = 8;

D2D1_COLOR_F toD2D(const Color& color) { return D2D1::ColorF(color.r, color.g, color.b, color.a); }

// The thickness of a line in device pixels, rounded down as browsers do for borders: the design is made in one.
float linePixels(float width, float scale) { return std::max(1.0F, std::floor(width * scale)); }

// The same for both kinds of target, so that an off-screen picture shows what a window shows.
D2D1_BITMAP_PROPERTIES1 bitmapProperties(D2D1_BITMAP_OPTIONS options) {
    return D2D1::BitmapProperties1(options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
}

FrameResult frameResult(HRESULT result) {
    if (isDeviceLost(result)) return FrameResult::DeviceLost;
    THROW_IF_FAILED(result);
    return FrameResult::Shown;
}

}  // namespace

bool isDeviceLost(HRESULT error) {
    return error == D2DERR_RECREATE_TARGET || error == DXGI_ERROR_DEVICE_REMOVED || error == DXGI_ERROR_DEVICE_RESET;
}

D2DCanvas::~D2DCanvas() {
    wil::com_ptr<ID3D11DeviceContext> immediate;
    device_->GetImmediateContext(immediate.put());
    // Everything that holds the device, or a target of it, goes first.
    brush_.reset();
    prefix_brush_.reset();
    shadow_masks_.clear();
    context_.reset();
    // Direct3D destroys a released swap chain only later, and until then the window takes no other flip-model chain.
    immediate->ClearState();
    immediate->Flush();
}

D2DCanvas::D2DCanvas(Renderer renderer) {
    THROW_IF_FAILED(::D3D11CreateDevice(
            nullptr, renderer == Renderer::Software ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS, nullptr, 0,
            D3D11_SDK_VERSION, device_.put(), nullptr, nullptr));
    THROW_IF_FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.put()));
    wil::com_ptr<ID2D1Device> device;
    THROW_IF_FAILED(factory_->CreateDevice(device_.query<IDXGIDevice>().get(), device.put()));
    THROW_IF_FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context_.put()));
    THROW_IF_FAILED(context_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), brush_.put()));
    THROW_IF_FAILED(context_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), prefix_brush_.put()));

    D2D1_STROKE_STYLE_PROPERTIES round = D2D1::StrokeStyleProperties();
    round.startCap = D2D1_CAP_STYLE_ROUND;
    round.endCap = D2D1_CAP_STYLE_ROUND;
    round.lineJoin = D2D1_LINE_JOIN_ROUND;
    THROW_IF_FAILED(factory_->CreateStrokeStyle(round, nullptr, 0, icon_stroke_.put()));
    D2D1_STROKE_STYLE_PROPERTIES dashed = D2D1::StrokeStyleProperties();
    dashed.dashStyle = D2D1_DASH_STYLE_CUSTOM;
    dashed.dashCap = D2D1_CAP_STYLE_FLAT;
    // In widths of the line.
    constexpr float kDashes[] = {2, 1};
    THROW_IF_FAILED(factory_->CreateStrokeStyle(dashed, kDashes, 2, dash_stroke_.put()));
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

FrameResult D2DCanvas::endDraw() {
    const HRESULT result = context_->EndDraw();
    // The context would keep the target alive.
    context_->SetTarget(nullptr);
    return frameResult(result);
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

void D2DCanvas::drawIcon(const Icon& icon, const Rect& rect, const Color& color) {
    brush_->SetColor(toD2D(color));
    // The origin is on a device pixel, so that an icon looks the same wherever it is.
    const D2D1_RECT_F area = snap(rect);
    context_->SetTransform(D2D1::Matrix3x2F::Scale(rect.width / kIconSize, rect.height / kIconSize) *
                           D2D1::Matrix3x2F::Translation(area.left, area.top));
    for (const IconPath& path : icon.paths) {
        wil::com_ptr<ID2D1PathGeometry> geometry;
        THROW_IF_FAILED(factory_->CreatePathGeometry(geometry.put()));
        wil::com_ptr<ID2D1GeometrySink> sink;
        THROW_IF_FAILED(geometry->Open(sink.put()));
        const Point* next = path.points.data();
        const auto take = [&next] {
            const Point point = *next++;
            return D2D1::Point2F(point.x, point.y);
        };
        bool open = false;
        for (const PathStep step : path.steps) {
            switch (step) {
                case PathStep::Move:
                    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    sink->BeginFigure(take(), D2D1_FIGURE_BEGIN_HOLLOW);
                    open = true;
                    break;
                case PathStep::Line: sink->AddLine(take()); break;
                case PathStep::Cubic: {
                    // The order of the arguments of a call is not fixed.
                    const D2D1_POINT_2F first = take();
                    const D2D1_POINT_2F second = take();
                    const D2D1_POINT_2F end = take();
                    sink->AddBezier(D2D1::BezierSegment(first, second, end));
                    break;
                }
                case PathStep::Close:
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    open = false;
                    break;
            }
        }
        if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
        THROW_IF_FAILED(sink->Close());
        context_->DrawGeometry(geometry.get(), brush_.get(), path.line, icon_stroke_.get());
    }
    context_->SetTransform(D2D1::Matrix3x2F::Identity());
}

void D2DCanvas::dashRect(const Rect& rect, const Color& color, float width) {
    const float line = linePixels(width, scale_) / scale_;
    D2D1_RECT_F path = snap(rect);
    path.left += line / 2;
    path.top += line / 2;
    path.right -= line / 2;
    path.bottom -= line / 2;
    brush_->SetColor(toD2D(color));
    context_->DrawRectangle(path, brush_.get(), line, dash_stroke_.get());
}

void D2DCanvas::dropShadow(const Rect& rect, float radius, const Shadow& shadow) {
    const D2D1_RECT_F area =
            snap({.x = rect.x + shadow.x, .y = rect.y + shadow.y, .width = rect.width, .height = rect.height});
    const float blur = std::max(1.0F, std::round(shadow.blur * scale_));
    const float width = std::round((area.right - area.left) * scale_);
    const float height = std::round((area.bottom - area.top) * scale_);
    if (width <= 0 || height <= 0) return;
    ID2D1Bitmap1* const mask =
            shadowMask(static_cast<UINT>(width), static_cast<UINT>(height), std::round(radius * scale_), blur);
    const D2D1_SIZE_U size = mask->GetPixelSize();
    const float out = blur / scale_;
    const D2D1_RECT_F target = D2D1::RectF(area.left - out, area.top - out, area.right + out, area.bottom + out);
    const D2D1_RECT_F source = D2D1::RectF(0, 0, static_cast<float>(size.width), static_cast<float>(size.height));
    brush_->SetColor(toD2D(shadow.color));
    // Direct2D fills a mask only without antialiasing.
    const D2D1_ANTIALIAS_MODE antialias = context_->GetAntialiasMode();
    context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    context_->FillOpacityMask(mask, brush_.get(), target, source);
    context_->SetAntialiasMode(antialias);
}

ID2D1Bitmap1* D2DCanvas::shadowMask(UINT width, UINT height, float radius, float blur) {
    const auto kept = std::ranges::find_if(shadow_masks_, [&](const ShadowMask& mask) {
        return mask.width == width && mask.height == height && mask.radius == radius && mask.blur == blur;
    });
    if (kept != shadow_masks_.end()) {
        std::rotate(kept, kept + 1, shadow_masks_.end());
        return shadow_masks_.back().bitmap.get();
    }

    // As CSS blurs a shadow: a Gaussian whose standard deviation is half the blur. It is cut off at the blur distance,
    // where it would still be 2 % of the colour, and stretched to begin and end exactly there.
    const float deviation = blur / 2;
    const auto gaussian = [deviation](float distance) {
        return 0.5F * std::erfc(distance / (deviation * std::numbers::sqrt2_v<float>));
    };
    const float low = gaussian(blur);
    const float range = gaussian(-blur) - low;

    const auto reach = static_cast<UINT>(blur);
    const UINT columns = width + 2 * reach;
    const UINT rows = height + 2 * reach;
    const float half_width = static_cast<float>(width) / 2;
    const float half_height = static_cast<float>(height) / 2;
    const float corner = std::min({radius, half_width, half_height});
    std::vector<uint8_t> pixels(size_t{columns} * rows);
    for (UINT row = 0; row < rows; ++row) {
        const float y = std::abs(static_cast<float>(row) + 0.5F - static_cast<float>(reach) - half_height) -
                        half_height + corner;
        for (UINT column = 0; column < columns; ++column) {
            const float x = std::abs(static_cast<float>(column) + 0.5F - static_cast<float>(reach) - half_width) -
                            half_width + corner;
            // The distance to the edge of the rounded rectangle, negative inside.
            const float distance =
                    std::hypot(std::max(x, 0.0F), std::max(y, 0.0F)) + std::min(std::max(x, y), 0.0F) - corner;
            const float share = std::clamp((gaussian(distance) - low) / range, 0.0F, 1.0F);
            pixels[size_t{row} * columns + column] = static_cast<uint8_t>(std::lround(share * 255));
        }
    }

    const D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ShadowMask mask{.width = width, .height = height, .radius = radius, .blur = blur, .bitmap = nullptr};
    THROW_IF_FAILED(
            context_->CreateBitmap(D2D1::SizeU(columns, rows), pixels.data(), columns, properties, mask.bitmap.put()));
    if (shadow_masks_.size() == kMaxShadowMasks) shadow_masks_.erase(shadow_masks_.begin());
    shadow_masks_.push_back(std::move(mask));
    return shadow_masks_.back().bitmap.get();
}

void D2DCanvas::drawText(const TextLayout& layout, Point top_left, const Color& color, std::optional<Color> prefix) {
    const auto& text = static_cast<const DWriteTextLayout&>(layout);
    brush_->SetColor(toD2D(color));
    const DWRITE_TEXT_RANGE start{0, text.strongPrefix()};
    const bool coloured = prefix && start.length > 0;
    if (coloured) {
        prefix_brush_->SetColor(toD2D(*prefix));
        THROW_IF_FAILED(text.get()->SetDrawingEffect(prefix_brush_.get(), start));
    }
    context_->DrawTextLayout(D2D1::Point2F(top_left.x, top_left.y), text.get(), brush_.get(),
                             D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    // The layout is kept for later frames, which may draw it without a prefix colour or with another canvas.
    if (coloured) THROW_IF_FAILED(text.get()->SetDrawingEffect(nullptr, start));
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

FrameResult SwapChain::present() { return frameResult(chain_->Present(0, 0)); }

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
