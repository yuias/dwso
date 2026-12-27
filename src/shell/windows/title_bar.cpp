#include "shell/windows/title_bar.h"

#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "ui/look_tokens.h"

namespace dwso {
namespace {

// What a hidden taskbar keeps of a maximised window. A window that covers the whole monitor would keep the pointer from
// calling the taskbar.
constexpr LONG kTaskbarStrip = 2;

}  // namespace

TitlePart hitTest(const TitleZones& zones, Point at, float edge, bool menu_open) {
    if (at.y < edge) return TitlePart::TopEdge;
    constexpr std::array<TitlePart, 3> kButtons = {TitlePart::Minimise, TitlePart::Maximise, TitlePart::Close};
    for (size_t i = 0; i < kButtons.size(); ++i) {
        if (contains(zones.buttons[i], at)) return kButtons[i];
    }
    if (menu_open || !contains(zones.bar, at)) return TitlePart::Client;
    if (contains(zones.icon, at)) return TitlePart::Icon;
    if (std::ranges::any_of(zones.items, [at](const Rect& item) { return contains(item, at); })) {
        return TitlePart::Client;
    }
    return TitlePart::Caption;
}

RECT clientRect(const RECT& proposed, const RECT& by_windows, bool maximised, int border,
                std::optional<Edge> hidden_taskbar) {
    RECT client = by_windows;
    client.top = proposed.top;
    if (!maximised) return client;
    // A maximised window reaches over the monitor by its borders.
    client.top += border;
    if (!hidden_taskbar) return client;
    switch (*hidden_taskbar) {
        case Edge::Left: client.left += kTaskbarStrip; break;
        case Edge::Top: client.top += kTaskbarStrip; break;
        case Edge::Right: client.right -= kTaskbarStrip; break;
        case Edge::Bottom: client.bottom -= kTaskbarStrip; break;
    }
    return client;
}

SIZE initialSize(std::optional<SIZE> saved, SIZE work_area, UINT dpi) {
    const tokens::Sizes& sizes = tokens::kComfortable;
    const SIZE wanted =
            saved.value_or(SIZE{.cx = static_cast<LONG>(sizes.page_width), .cy = static_cast<LONG>(sizes.page_height)});
    const auto fit = [dpi](LONG length, LONG room_pixels, float least) {
        const int room = ::MulDiv(room_pixels, USER_DEFAULT_SCREEN_DPI, static_cast<int>(dpi));
        return std::max(std::min(length, static_cast<LONG>(room * 9 / 10)), static_cast<LONG>(least));
    };
    return {.cx = fit(wanted.cx, work_area.cx, sizes.window_min_width),
            .cy = fit(wanted.cy, work_area.cy, sizes.window_min_height)};
}

int resizeBorder(UINT dpi) {
    return ::GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

std::optional<Edge> hiddenTaskbar(HWND window) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!::GetMonitorInfoW(::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return std::nullopt;
    constexpr std::array<std::pair<UINT, Edge>, 4> kEdges = {
            {{ABE_BOTTOM, Edge::Bottom}, {ABE_TOP, Edge::Top}, {ABE_LEFT, Edge::Left}, {ABE_RIGHT, Edge::Right}}};
    for (const auto& [side, edge] : kEdges) {
        APPBARDATA data{};
        data.cbSize = sizeof(data);
        data.uEdge = side;
        data.rc = monitor.rcMonitor;
        if (::SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &data) != 0) return edge;
    }
    return std::nullopt;
}

void openSystemMenu(HWND window, POINT at) {
    const HMENU menu = ::GetSystemMenu(window, FALSE);
    if (menu == nullptr) return;
    const bool maximised = ::IsZoomed(window) != FALSE;
    const std::array<std::pair<UINT, bool>, 4> entries = {
            {{SC_RESTORE, maximised}, {SC_MOVE, !maximised}, {SC_SIZE, !maximised}, {SC_MAXIMIZE, !maximised}}};
    for (const auto& [command, enabled] : entries) {
        ::EnableMenuItem(menu, command, static_cast<UINT>(MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED)));
    }
    // A menu closes by a click elsewhere only for the window in front.
    ::SetForegroundWindow(window);
    const BOOL command = ::TrackPopupMenu(menu, TPM_RETURNCMD, at.x, at.y, 0, window, nullptr);
    if (command != 0) ::PostMessageW(window, WM_SYSCOMMAND, static_cast<WPARAM>(command), 0);
}

}  // namespace dwso
