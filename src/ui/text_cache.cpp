#include "ui/text_cache.h"

namespace dwso {

const TextLayout& TextCache::get(std::string_view text, const TextStyle& style, const TextLimit& limit) {
    Entry& entry = entries_[{std::string(text), style.font, style.size, style.strong, style.strong_prefix, limit.kind,
                             limit.width}];
    if (!entry.layout) entry.layout = text_.createLayout(text, style, limit);
    entry.used = true;
    return *entry.layout;
}

void TextCache::endFrame() {
    std::erase_if(entries_, [](const auto& item) { return !item.second.used; });
    for (auto& [key, entry] : entries_) entry.used = false;
}

}  // namespace dwso
