#pragma once
#include <imgui.h>

namespace metahead {
// ImGui's backend returns void even if buffer allocation or Map failed.
// Its callback is reached only after the backend has uploaded the draw lists.
// This records command submission, not whether a postprocessor presented pixels.
struct StudioDrawReceipt {
    bool submitted=false;
    void append() {
        ImGui::GetForegroundDrawList()->AddCallback(
            [](const ImDrawList*, const ImDrawCmd* cmd) {
                static_cast<StudioDrawReceipt*>(cmd->UserCallbackData)->submitted=true;
            },this);
    }
};
}
