#ifndef DWSO_TUI_FIT_H_
#define DWSO_TUI_FIT_H_

#include <string>
#include <string_view>

// A text cut to a number of columns of the terminal.

namespace dwso {

// The text without control characters and line separators, which take no room and are not drawn. A name that a server
// gave could otherwise send the terminal a sequence of its own.
std::string drawable(std::string_view text);

// What is drawn of the text in at most `columns` columns. An ellipsis marks a cut at the end.
std::string fitText(std::string_view text, int columns);

// The same for the name of a file, which keeps its extension: the cut is before it.
std::string fitName(std::string_view name, int columns);

}  // namespace dwso

#endif  // DWSO_TUI_FIT_H_
