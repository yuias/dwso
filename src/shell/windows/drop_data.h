#ifndef DWSO_SHELL_WINDOWS_DROP_DATA_H_
#define DWSO_SHELL_WINDOWS_DROP_DATA_H_

#include <windows.h>

#include <objidl.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "contract/intent.h"

// What another program drags, read into UTF-8. It comes from outside, so every length, offset and count is checked, and
// a text may lack its terminator.

namespace dwso {

// The most that is read of one format. A larger one is counted and left out.
inline constexpr size_t kMaxDropBytes = 1024 * 1024;
// The most paths that one drop hands over; the rest is counted.
inline constexpr size_t kMaxDropPaths = 64;

// UTF-16LE up to its terminator, or all of it. An odd last byte is left out.
std::string wideDropText(std::string_view bytes);
// Text of the code page up to its terminator, or all of it.
std::string narrowDropText(std::string_view bytes, UINT code_page);
// The paths of a CF_HDROP block, of either form. A name that the block ends in is left out, because it may be cut.
std::vector<std::filesystem::path> droppedPaths(std::string_view bytes, UINT code_page);

// Whether the data object offers a format that readDrop() reads; no data is fetched for this.
bool offersDrop(IDataObject& data);
// `code_page` is that of the narrow formats, which for a drop is the one of Windows. Nothing is changed or moved.
DroppedData readDrop(IDataObject& data, UINT code_page);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_DROP_DATA_H_
