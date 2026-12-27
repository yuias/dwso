#ifndef DWSO_TESTS_SUPPORT_MOCK_DATA_H_
#define DWSO_TESTS_SUPPORT_MOCK_DATA_H_

#include <string>
#include <vector>

#include "contract/snapshot.h"
#include "model/config.h"

// The made-up data of design/mock/main.html, for the tests and for dwso_ui_trial.

namespace dwso {

// The folders "Movies", "Music" and "default" with the ids "k1" to "k3", and History. The font size is that of the
// mock, so the sizes of the window are those of tokens.css.
Snapshot mockSnapshot();
// The same folders without any download.
Snapshot emptyMockSnapshot();
// The settings that the pages of the mock show, with its three folders.
Config mockConfig();
// The script files that the pages of the mock list.
std::vector<std::string> mockScriptFiles();
// The task behind a row, as it comes for the focused one. The row with the error and the first of History have the
// details and the log that the page shows.
FocusedTask mockFocus(const Row& row);

}  // namespace dwso

#endif  // DWSO_TESTS_SUPPORT_MOCK_DATA_H_
