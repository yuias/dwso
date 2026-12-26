#ifndef DWSO_SHELL_WINDOWS_D2D_CANVAS_H_
#define DWSO_SHELL_WINDOWS_D2D_CANVAS_H_

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <wil/com.h>

#include <cstdint>
#include <filesystem>
#include <vector>

#include "ui/canvas.h"
#include "ui/geometry.h"
#include "ui/text_layout.h"

namespace dwso {

// Software is WARP. Only the user chooses between the two.
enum class Renderer { Software, Hardware };

// Draws with Direct2D into a bitmap: one off screen, or the back buffer of a SwapChain. It owns the devices that the
// bitmaps belong to. Text layouts must come from DWriteTextSystem.
class D2DCanvas final : public Canvas {
public:
    explicit D2DCanvas(Renderer renderer);

    // A bitmap to draw into off screen, with its size in pixels.
    wil::com_ptr<ID2D1Bitmap1> createBitmap(UINT width, UINT height);
    // As 0xFFRRGGBB, row by row from the top.
    std::vector<uint32_t> readPixels(ID2D1Bitmap1* bitmap);

    // All drawing happens between these two. Lengths are scaled by dpi / 96.
    void beginDraw(ID2D1Bitmap1* target, float dpi, const Color& background);
    void endDraw();

    void fillRect(const Rect& rect, const Color& color, float radius = 0) override;
    void strokeRect(const Rect& rect, const Color& color, float width, float radius = 0) override;
    void pushClip(const Rect& rect) override;
    void popClip() override;
    void drawText(const TextLayout& layout, Point top_left, const Color& color) override;

    ID3D11Device* device() const { return device_.get(); }
    ID2D1DeviceContext* context() const { return context_.get(); }

private:
    // The rectangle with each edge on the nearest device pixel, so that rectangles that touch still do.
    D2D1_RECT_F snap(const Rect& rect) const;

    wil::com_ptr<ID3D11Device> device_;
    wil::com_ptr<ID2D1DeviceContext> context_;
    wil::com_ptr<ID2D1SolidColorBrush> brush_;
    float scale_ = 1;  // device pixels for one unit of length
};

// A flip-model swap chain for a window. A lost device is not recovered: present throws.
class SwapChain {
public:
    // The size is in pixels.
    SwapChain(D2DCanvas& canvas, HWND window, UINT width, UINT height);

    ID2D1Bitmap1* backBuffer() const { return back_buffer_.get(); }
    void present();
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
