#ifndef DWSO_SHELL_WINDOWS_D2D_CANVAS_H_
#define DWSO_SHELL_WINDOWS_D2D_CANVAS_H_

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <wil/com.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

#include "ui/canvas.h"
#include "ui/geometry.h"
#include "ui/text_layout.h"

namespace dwso {

// Software is WARP. Only the user chooses between the two.
enum class Renderer { Software, Hardware };

// Whether what was drawn reached its target. DeviceLost: the graphics device is gone, and with it the canvas and every
// swap chain of it, which have to be made again.
enum class FrameResult { Shown, DeviceLost };

// Whether an error of Direct2D, Direct3D or DXGI means that the graphics device is gone.
bool isDeviceLost(HRESULT error);

// Draws with Direct2D into a bitmap: one off screen, or the back buffer of a SwapChain. It owns the devices that the
// bitmaps belong to. Text layouts must come from DWriteTextSystem.
class D2DCanvas final : public Canvas {
public:
    explicit D2DCanvas(Renderer renderer);
    // Destroys the device at once, so that another swap chain can be made for the window of a chain of this canvas.
    ~D2DCanvas() override;
    D2DCanvas(const D2DCanvas&) = delete;
    D2DCanvas& operator=(const D2DCanvas&) = delete;

    // A bitmap to draw into off screen, with its size in pixels.
    wil::com_ptr<ID2D1Bitmap1> createBitmap(UINT width, UINT height);
    // As 0xFFRRGGBB, row by row from the top.
    std::vector<uint32_t> readPixels(ID2D1Bitmap1* bitmap);

    // All drawing happens between these two. Lengths are scaled by dpi / 96.
    void beginDraw(ID2D1Bitmap1* target, float dpi, const Color& background);
    // Throws for every failure but a lost device.
    FrameResult endDraw();

    void fillRect(const Rect& rect, const Color& color, float radius = 0) override;
    void strokeRect(const Rect& rect, const Color& color, float width, float radius = 0) override;
    void pushClip(const Rect& rect) override;
    void popClip() override;
    void drawIcon(const Icon& icon, const Rect& rect, const Color& color) override;
    void dashRect(const Rect& rect, const Color& color, float width) override;
    void dropShadow(const Rect& rect, float radius, const Shadow& shadow) override;
    void drawText(const TextLayout& layout, Point top_left, const Color& color,
                  std::optional<Color> prefix = {}) override;

    ID3D11Device* device() const { return device_.get(); }
    ID2D1DeviceContext* context() const { return context_.get(); }

private:
    // How opaque a shadow is at each pixel. Lengths are in device pixels, and the bitmap is wider than the rectangle
    // by the blur on each side.
    struct ShadowMask {
        UINT width;
        UINT height;
        float radius;
        float blur;
        wil::com_ptr<ID2D1Bitmap1> bitmap;
    };

    // The rectangle with each edge on the nearest device pixel, so that rectangles that touch still do.
    D2D1_RECT_F snap(const Rect& rect) const;
    ID2D1Bitmap1* shadowMask(UINT width, UINT height, float radius, float blur);

    wil::com_ptr<ID3D11Device> device_;
    wil::com_ptr<ID2D1Factory1> factory_;
    wil::com_ptr<ID2D1DeviceContext> context_;
    wil::com_ptr<ID2D1SolidColorBrush> brush_;
    wil::com_ptr<ID2D1SolidColorBrush> prefix_brush_;
    wil::com_ptr<ID2D1StrokeStyle> icon_stroke_;
    wil::com_ptr<ID2D1StrokeStyle> dash_stroke_;
    std::vector<ShadowMask> shadow_masks_;  // the one used last is at the end
    float scale_ = 1;                       // device pixels for one unit of length
};

// A flip-model swap chain for a window.
class SwapChain {
public:
    // The size is in pixels.
    SwapChain(D2DCanvas& canvas, HWND window, UINT width, UINT height);

    ID2D1Bitmap1* backBuffer() const { return back_buffer_.get(); }
    // Throws for every failure but a lost device.
    FrameResult present();
    // The size is in pixels, and the canvas is the one the chain was made with. Not between beginDraw and endDraw.
    void resize(D2DCanvas& canvas, UINT width, UINT height);

private:
    void createBackBuffer(D2DCanvas& canvas);

    wil::com_ptr<IDXGISwapChain1> chain_;
    wil::com_ptr<ID2D1Bitmap1> back_buffer_;
};

// Takes pixels as readPixels gives them. COM must be initialised.
void writePng(const std::filesystem::path& file, UINT width, UINT height, std::vector<uint32_t> pixels);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_D2D_CANVAS_H_
