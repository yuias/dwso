#include "tui/look.h"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <utility>

namespace dwso::look {

// The colours are made while drawing: making one asks FTXUI what the terminal can show.

ftxui::Element muted(ftxui::Element element) { return ftxui::dim(std::move(element)); }

ftxui::Element error(ftxui::Element element) { return ftxui::color(ftxui::Color::Red, std::move(element)); }

ftxui::Element title(ftxui::Element element, bool keys) {
    if (!keys) return element;
    return ftxui::bold(ftxui::color(ftxui::Color::Cyan, std::move(element)));
}

ftxui::Element cursor(ftxui::Element element, bool keys) {
    return keys ? ftxui::inverted(std::move(element)) : ftxui::underlined(std::move(element));
}

ftxui::Element status(ftxui::Element element, DownloadStatus status) {
    switch (status) {
        case DownloadStatus::Downloading: return ftxui::color(ftxui::Color::Blue, std::move(element));
        case DownloadStatus::Completed: return ftxui::color(ftxui::Color::Green, std::move(element));
        case DownloadStatus::Error: return error(std::move(element));
        case DownloadStatus::Paused:
        case DownloadStatus::Deleted: return muted(std::move(element));
        case DownloadStatus::Pending: break;
    }
    return element;
}

}  // namespace dwso::look
