#include "ui/closing.h"

#include <string>

#include "contract/translator.h"
#include "model/task.h"

namespace dwso {

size_t inFlight(const Snapshot& snapshot) {
    size_t count = 0;
    for (const FolderEntry& folder : snapshot.folders) {
        for (const Row& row : folder.rows) count += row.in_flight ? 1 : 0;
    }
    return count;
}

CloseAction closeAction(OnClose on_close, size_t in_flight, CloseSource source, bool tray_ready) {
    if (on_close == OnClose::Exit) return CloseAction::Quit;
    if (on_close == OnClose::Tray) {
        if (source == CloseSource::QuitCommand) return CloseAction::Quit;
        // Without an icon there would be no way back to a hidden window, so it closes as with the setting `ask`.
        if (tray_ready) return CloseAction::Hide;
    }
    return in_flight > 0 ? CloseAction::Ask : CloseAction::Quit;
}

std::optional<TrayContent> trayWanted(const Snapshot& snapshot, bool dark) {
    // The icon is there also while the window is shown, so that the user sees where closing it leads.
    if (snapshot.gui.onCloseChoice() != OnClose::Tray) return std::nullopt;
    const Translator& t = *snapshot.translator;
    // What downloads now; a download that waits for a slot does not.
    size_t downloading = 0;
    for (const FolderEntry& folder : snapshot.folders) {
        for (const Row& row : folder.rows) downloading += row.shownStatus() == DownloadStatus::Downloading ? 1 : 0;
    }
    return TrayContent{
            .tip = downloading == 0 ? "dwso" : t.text("gui-tray-tip", {{"count", std::to_string(downloading)}}),
            .labels = {t.text("gui-tray-open"), t.text("gui-cmd-resume-all"), t.text("gui-cmd-pause-all"),
                       t.text("gui-cmd-quit")},
            .dark = dark};
}

}  // namespace dwso
