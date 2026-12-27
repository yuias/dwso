#include "front/selection.h"

#include <algorithm>

namespace dwso {
namespace {

std::optional<size_t> indexOf(std::span<const Uuid> rows, const std::optional<Uuid>& id) {
    if (!id) return std::nullopt;
    const auto found = std::ranges::find(rows, *id);
    if (found == rows.end()) return std::nullopt;
    return static_cast<size_t>(found - rows.begin());
}

}  // namespace

std::vector<Uuid> Selection::targets(std::span<const Uuid> rows) const {
    std::vector<Uuid> out;
    for (const Uuid& id : rows) {
        if (selected_.contains(id)) out.push_back(id);
    }
    return out;
}

std::optional<std::optional<Uuid>> Selection::takeFocusChange() {
    if (focus_ == reported_) return std::nullopt;
    reported_ = focus_;
    return focus_;
}

void Selection::focusOn(std::span<const Uuid> rows, size_t index) {
    focus_ = rows[index];
    focus_index_ = index;
}

void Selection::click(std::span<const Uuid> rows, const Uuid& id) {
    const auto index = indexOf(rows, id);
    if (!index) return;
    selected_ = {id};
    anchor_ = id;
    focusOn(rows, *index);
}

void Selection::toggle(std::span<const Uuid> rows, const Uuid& id) {
    const auto index = indexOf(rows, id);
    if (!index) return;
    if (selected_.erase(id) == 0) selected_.insert(id);
    anchor_ = id;
    focusOn(rows, *index);
}

void Selection::extendTo(std::span<const Uuid> rows, const Uuid& id) {
    const auto index = indexOf(rows, id);
    if (!index) return;
    const size_t from = indexOf(rows, anchor_).value_or(indexOf(rows, focus_).value_or(*index));
    if (!anchor_) anchor_ = rows[from];
    selected_.clear();
    for (size_t i = std::min(from, *index); i <= std::max(from, *index); ++i) selected_.insert(rows[i]);
    focusOn(rows, *index);
}

void Selection::rightClick(std::span<const Uuid> rows, const Uuid& id) {
    if (!selected_.contains(id)) {
        click(rows, id);
    } else if (const auto index = indexOf(rows, id)) {
        focusOn(rows, *index);
    }
}

void Selection::selectAll(std::span<const Uuid> rows) {
    if (rows.empty()) return;
    selected_ = {rows.begin(), rows.end()};
    if (!indexOf(rows, focus_)) focusOn(rows, 0);
    if (!anchor_) anchor_ = rows.front();
}

size_t Selection::targetOf(std::span<const Uuid> rows, Step to) const {
    const auto last = static_cast<ptrdiff_t>(rows.size()) - 1;
    const auto current = indexOf(rows, focus_);
    ptrdiff_t target = 0;
    if (to.kind == Step::Kind::Last) {
        target = last;
    } else if (to.kind == Step::Kind::Rows) {
        // Without a focus a step down starts at the top and a step up at the end.
        if (!current) {
            target = to.rows >= 0 ? 0 : last;
        } else {
            target = std::clamp<ptrdiff_t>(static_cast<ptrdiff_t>(*current) + to.rows, 0, last);
        }
    }
    return static_cast<size_t>(target);
}

void Selection::step(std::span<const Uuid> rows, Step to, bool extend) {
    if (rows.empty()) return;
    const Uuid id = rows[targetOf(rows, to)];
    if (extend) {
        extendTo(rows, id);
    } else {
        click(rows, id);
    }
}

void Selection::moveFocus(std::span<const Uuid> rows, Step to) {
    if (!rows.empty()) focusOn(rows, targetOf(rows, to));
}

void Selection::focusRow(std::span<const Uuid> rows, const Uuid& id) {
    if (const auto index = indexOf(rows, id)) focusOn(rows, *index);
}

Selection Selection::orFocus() const {
    if (focus_ && selected_.contains(*focus_)) return *this;
    Selection out;
    if (!focus_) return out;
    out.selected_ = {*focus_};
    out.focus_ = focus_;
    out.focus_index_ = focus_index_;
    out.anchor_ = focus_;
    return out;
}

void Selection::reconcile(std::span<const Uuid> rows) {
    if (!selected_.empty()) {
        const std::set<Uuid> present(rows.begin(), rows.end());
        std::erase_if(selected_, [&present](const Uuid& id) { return !present.contains(id); });
    }
    if (rows.empty()) {
        focus_.reset();
        anchor_.reset();
        focus_index_ = 0;
        return;
    }
    if (focus_) {
        if (const auto index = indexOf(rows, focus_)) {
            focus_index_ = *index;
        } else {
            focusOn(rows, std::min(focus_index_, rows.size() - 1));
        }
    }
    if (anchor_ && !indexOf(rows, anchor_)) anchor_ = focus_;
}

void Selection::reset() {
    selected_.clear();
    focus_.reset();
    anchor_.reset();
    focus_index_ = 0;
}

}  // namespace dwso
