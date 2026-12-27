#include "ui/dialogs/add.h"

#include <iterator>

#include "base/utf.h"
#include "contract/intent.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "model/naming.h"
#include "model/text.h"
#include "model/url.h"

namespace dwso {
namespace {

constexpr size_t kCancelButton = 0;
constexpr size_t kAddButton = 1;
constexpr size_t kRangeButton = 2;

// The name that the list shows for a new download of this URL.
std::string nameOf(const std::string& url) { return sanitizeFilename(filenameFromUrl(url)); }

}  // namespace

AddDialog::AddDialog(FieldHost& host, std::string folder, std::string folder_name)
    : folder_(std::move(folder)), folder_name_(std::move(folder_name)), url_(host), referrer_(host) {
    // A message goes with the next edit.
    url_.setOnChange([this] {
        problem_.reset();
        readRange();
    });
    referrer_.setOnChange([this] { problem_.reset(); });
}

void AddDialog::setStyle(const Look& look) {
    url_.setStyle(look.body);
    referrer_.setStyle(look.body);
}

void AddDialog::readRange() {
    const std::string url(trimWhiteSpace(url_.text()));
    const std::vector<std::string> urls = expandUrl(url);
    if (urls.size() == 1 && urls.front() == url) {
        range_.reset();
    } else if (urls.empty()) {
        range_ = Range{};
    } else {
        range_ = Range{.count = urls.size(), .first = nameOf(urls.front()), .last = nameOf(urls.back())};
    }
}

std::vector<Block> AddDialog::fields(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    std::string message;
    if (problem_ == Problem::Url) message = t.text("dialog-add-download-invalid-url");
    if (problem_ == Problem::Range) message = t.text("dialog-add-download-invalid-range");
    std::string hint;
    if (range_ && range_->count > 0) {
        hint = t.text("gui-add-range-hint",
                      {{"count", std::to_string(range_->count)}, {"first", range_->first}, {"last", range_->last}});
    }
    std::vector<Block> blocks = fieldBlocks(frame, width,
                                            {.id = {.kind = "add-url"},
                                             .label = t.text("dialog-add-download-url"),
                                             .field = &url_,
                                             .message = std::move(message),
                                             .hint = std::move(hint)});
    std::vector<Block> referrer = fieldBlocks(
            frame, width,
            {.id = {.kind = "add-referrer"}, .label = t.text("dialog-add-download-referrer"), .field = &referrer_});
    blocks.insert(blocks.end(), std::make_move_iterator(referrer.begin()), std::make_move_iterator(referrer.end()));
    return blocks;
}

std::vector<Block> AddDialog::preview(Frame& frame, float width) const {
    const Translator& t = *frame.snapshot.translator;
    std::vector<Block> blocks{fact(frame, "url", t.text("dialog-add-download-url"), asked_->url)};
    if (!asked_->answer) {
        blocks.push_back(paragraph(frame, width, t.text("preview-loading"), true));
    } else if (!*asked_->answer) {
        blocks.push_back(note(frame, width, t.text("preview-failed")));
    } else if (const PreviewInfo& info = **asked_->answer; info.status >= 400) {
        blocks.push_back(note(frame, width, t.text("gui-preview-http", {{"status", std::to_string(info.status)}})));
    } else {
        // A name of the server is shown as the download would take it.
        const std::string name = info.filename ? sanitizeFilename(*info.filename) : nameOf(asked_->url);
        const std::string size = info.size ? formatSize(*info.size) : t.text("preview-size-unknown");
        blocks.push_back(fact(frame, "name", t.text("gui-column-name"), name));
        blocks.push_back(fact(frame, "size", t.text("gui-column-size"), size));
        blocks.push_back(fact(frame, "resume", t.text("gui-preview-resume"),
                              t.text(info.resume_supported ? "dialog-choice-yes" : "dialog-choice-no")));
        if (info.last_modified) {
            blocks.push_back(fact(frame, "modified", t.text("gui-preview-modified"), *info.last_modified));
        }
        if (info.etag) blocks.push_back(fact(frame, "etag", t.text("gui-preview-etag"), *info.etag));
    }
    return blocks;
}

DialogView AddDialog::view(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    // A URL with a range makes "Add as range" the default; "Add" takes the URL as it is.
    const bool ranged = !asked_ && range_;
    DialogView view{.title = asked_ ? t.text("gui-preview-title") : t.text("gui-add-title", {{"folder", folder_name_}}),
                    .body = asked_ ? preview(frame, width) : fields(frame, width),
                    .buttons = {{.label = t.text("dialog-choice-cancel")},
                                {.label = t.text("dialog-choice-add"), .primary = !ranged}},
                    .default_button = kAddButton};
    if (ranged) {
        view.buttons.push_back({.label = t.text("gui-add-range"), .primary = true});
        view.default_button = kRangeButton;
    }
    return view;
}

After AddDialog::press(size_t button, DialogContext& context) {
    if (button == kCancelButton) return After::Close;
    if (asked_) {
        // What was asked for, whether or not it has been answered.
        context.host.send(intent::Add{.url = asked_->url, .referrer = asked_->referrer, .folder = folder_});
        return After::Close;
    }
    const bool expand = button == kRangeButton;
    const std::string url(trimWhiteSpace(url_.text()));
    const std::string referrer(trimWhiteSpace(referrer_.text()));
    // The referrer needs no check: a field takes no control character.
    problem_.reset();
    if (!isDownloadUrl(url)) {
        problem_ = Problem::Url;
    } else if (expand && expandUrl(url).empty()) {
        problem_ = Problem::Range;
    }
    if (problem_) {
        wanted_ = ElementId{.kind = "add-url"};
        return After::Stay;
    }
    // A range is not previewed URL by URL.
    if (!expand && !context.snapshot.skip_preview) {
        asked_ = Asked{.request = ++context.requests, .url = url, .referrer = referrer};
        bodyScroll() = {};
        context.host.send(
                intent::Preview{.request = asked_->request, .url = url, .referrer = referrer, .folder = folder_});
        return After::Stay;
    }
    context.host.send(intent::Add{.url = url, .referrer = referrer, .expand = expand, .folder = folder_});
    return After::Close;
}

After AddDialog::onEvent(const UiEvent& event, DialogContext& /*context*/) {
    const auto* const answer = std::get_if<ui_event::Previewed>(&event);
    if (answer != nullptr && asked_ && answer->request == asked_->request) asked_->answer = answer->result;
    return After::Stay;
}

}  // namespace dwso
