#ifndef DWSO_TESTS_UI_FRAME_FIXTURE_H_
#define DWSO_TESTS_UI_FRAME_FIXTURE_H_

#include <vector>

#include "contract/snapshot.h"
#include "fakes.h"
#include "ui/frame.h"
#include "ui/look.h"
#include "ui/text_cache.h"

namespace dwso {

// A frame that draws into a fake canvas with the dark look of the default settings.
struct FrameFixture {
    FakeCanvas canvas;
    FakeTextSystem text_system;
    TextCache text{text_system};
    Look look = makeLook(Gui{}, true);
    Snapshot snapshot;
    Pointer pointer;
    Frame frame{canvas, text, look, snapshot, pointer};

    std::vector<DrawCall> callsOf(DrawCall::Type type) const {
        std::vector<DrawCall> found;
        for (const DrawCall& call : canvas.calls) {
            if (call.type == type) found.push_back(call);
        }
        return found;
    }
};

}  // namespace dwso

#endif  // DWSO_TESTS_UI_FRAME_FIXTURE_H_
