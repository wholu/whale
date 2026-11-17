// AutomationSessionPie.cpp - PIE control, state and capture.
//
// Split out of engine/automation/src/AutomationSession.cpp by the module-layout split
// lane. The member definitions moved verbatim; the shared helpers now live in
// AutomationSessionSupport.h.

#include "whale/automation/AutomationSession.h"

#include "whale/automation/LightComponent.h"
#include "whale/core/Log.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/Components.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <system_error>
#include <utility>


#include "AutomationSessionSupport.h"

namespace whale::automation {

bool AutomationSession::pie_control(const std::string& method, const Json& params, Json& result,
                                    CommandError& error) {
    WriteContext context;
    if (!check_write(params, context, error)) {
        return false;
    }
    if (play_ == nullptr) {
        error.numeric = -32000;
        error.code = "pie_unavailable";
        error.message = "this endpoint has no play session; run the live editor host";
        return false;
    }
    if (context.dry_run) {
        // A probe must not start/advance/stop the human's session.
        result = Json::object();
        result.set("applied", false);
        result.set("dry_run", true);
        result.set("would_change", true);
        result.set("action", method.substr(4));
        result.set("revision", Json(revision_));
        return true;
    }

    bool applied = true;
    if (method == "pie.play") {
        if (play_->active()) {
            play_->resume();
        } else {
            play_->play();
        }
    } else if (method == "pie.pause") {
        if (play_->playing()) {
            play_->pause();
        } else {
            applied = false;
        }
    } else if (method == "pie.step") {
        play_->step();
    } else if (method == "pie.stop") {
        if (play_->active()) {
            play_->stop();
        } else {
            applied = false;
        }
    } else {
        error.numeric = -32601;
        error.code = "method_not_found";
        error.message = "unknown PIE method";
        return false;
    }

    // Play/step/stop change what the edit scene reports (play previews transforms
    // into it; stop restores the authored snapshot). Bump so a client cannot apply
    // a write derived from the previous preview under a stale revision.
    if (applied && (method == "pie.play" || method == "pie.step" || method == "pie.stop")) {
        bump_revision();
        remember_undo_generation();
    }

    Json state;
    if (!pie_state(state, error)) {
        return false;
    }
    state.set("applied", Json(applied));
    state.set("action", method.substr(4));
    result = std::move(state);
    return true;
}

bool AutomationSession::pie_capture(const Json& params, Json& result, CommandError& error) {
    WriteContext context;
    if (!check_write(params, context, error)) {
        return false;
    }
    if (capture_ == nullptr) {
        error.numeric = -32000;
        error.code = "capture_unavailable";
        error.message = "this endpoint has no viewport capture hook; run the live editor host";
        return false;
    }
    if (last_capture_.pending) {
        error.numeric = -32000;
        error.code = "capture_pending";
        error.message = "a viewport capture is still waiting for the next rendered frame";
        return false;
    }

    std::filesystem::path target;
    if (const Json* value = params.find("path"); value != nullptr) {
        if (!value->is_string() || value->as_string().empty()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "path must be a non-empty string";
            error.data.set("field", "path");
            return false;
        }
        if (!resolve_path(value->as_string(), true, false, target, error)) {
            return false;
        }
    } else {
        const std::string name = "captures/pie-" + std::to_string(revision_) + ".png";
        if (!resolve_path(name, true, false, target, error)) {
            return false;
        }
    }

    std::string extension = target.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    if (extension != ".png") {
        error.numeric = -32000;
        error.code = "invalid_path";
        error.message = "pie.capture only writes .png files";
        error.data.set("field", "path");
        return false;
    }

    if (context.dry_run) {
        result = Json::object();
        result.set("applied", false);
        result.set("dry_run", true);
        result.set("would_capture", true);
        result.set("revision", Json(revision_));
        result.set("path", relative_path(target));
        result.set("resource", "whale://pie/capture");
        return true;
    }

    CaptureCompletion completion;
    std::string capture_error;
    const CaptureDisposition disposition = capture_(target, completion, capture_error);
    if (disposition == CaptureDisposition::Failed) {
        error.numeric = -32000;
        error.code = "capture_failed";
        error.message = capture_error.empty() ? "the viewport capture failed" : capture_error;
        error.data.set("path", relative_path(target));
        return false;
    }

    last_capture_ = CaptureRecord{};
    last_capture_.path = target;
    last_capture_.revision = revision_;
    if (disposition == CaptureDisposition::Captured) {
        note_capture_complete(target, completion.width, completion.height, completion.bytes);
    } else {
        last_capture_.pending = true;
    }

    result = Json::object();
    result.set("applied", true);
    result.set("captured", Json(disposition == CaptureDisposition::Captured));
    result.set("queued", Json(disposition == CaptureDisposition::Queued));
    result.set("revision", Json(revision_));
    result.set("path", relative_path(target));
    result.set("resource", "whale://pie/capture");
    return true;
}

bool AutomationSession::read_capture(Json& result, CommandError& error) const {
    if (!last_capture_.ready || last_capture_.path.empty()) {
        error.numeric = -32000;
        error.code = "not_found";
        error.message = "no viewport capture is ready";
        return false;
    }
    std::error_code code;
    const u64 size = static_cast<u64>(std::filesystem::file_size(last_capture_.path, code));
    if (code) {
        error.numeric = -32000;
        error.code = "io_error";
        error.message = "cannot read the capture file size";
        return false;
    }
    if (size > config_.limits.max_asset_read_bytes) {
        error.numeric = -32000;
        error.code = "too_large";
        error.message = "capture exceeds max_asset_read_bytes";
        error.data.set("size", Json(size));
        error.data.set("max_bytes", Json(static_cast<u64>(config_.limits.max_asset_read_bytes)));
        return false;
    }
    std::vector<u8> contents;
    std::string read_error;
    if (!load_contents(last_capture_.path, contents, &read_error)) {
        error.numeric = -32000;
        error.code = "io_error";
        error.message = read_error;
        return false;
    }
    result = Json::object();
    result.set("revision", Json(revision_));
    result.set("path", relative_path(last_capture_.path));
    result.set("resource", "whale://pie/capture");
    result.set("width", Json(static_cast<u64>(last_capture_.width)));
    result.set("height", Json(static_cast<u64>(last_capture_.height)));
    result.set("size", Json(size));
    result.set("encoding", "base64");
    result.set("data", base64_encode(contents));
    return true;
}

} // namespace whale::automation
