// AutomationSessionIo.cpp - Session lifecycle, path resolution and the write gate.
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
namespace {


// That change prompts on external changes watched through config
// files; Whale has no INI/config subsystem, so only the external-change *decision
// contract* is ported here: a content fingerprint of the whole scene snapshot,
// burst coalescing, suppression while the stack is applying or a test isolation
// guard is alive, and a fresh derived JSON snapshot on detection. FNV-1a over
// the snapshot bytes is sufficient because the value is compared only within a
// single session (no wire, asset, or cross-run representation is involved).
u64 snapshot_fingerprint(std::string_view snapshot) noexcept {
    constexpr u64 kOffsetBasis = 14695981039346656037ull;
    constexpr u64 kPrime = 1099511628211ull;
    u64 hash = kOffsetBasis;
    for (unsigned char byte : snapshot) {
        hash ^= static_cast<u64>(byte);
        hash *= kPrime;
    }
    return hash;
}

} // namespace

AutomationSession::AutomationSession(AutomationConfig config)
    : config_(std::move(config)), project_root_(canonical_root(config_.project_root)),
      owned_document_(owned_scene_, project_root_ / ".whale" / "automation-autosave.whalescene"),
      scene_(owned_scene_), document_(owned_document_), undo_(owned_undo_),
      selection_(owned_selection_) {
    initialize(true);
}

AutomationSession::AutomationSession(AutomationConfig config, AutomationBindings bindings)
    : config_(std::move(config)), project_root_(canonical_root(config_.project_root)),
      owned_document_(owned_scene_, project_root_ / ".whale" / "automation-autosave.whalescene"),
      scene_(bindings.scene != nullptr ? *bindings.scene : owned_scene_),
      document_(bindings.document != nullptr ? *bindings.document : owned_document_),
      undo_(bindings.undo != nullptr ? *bindings.undo : owned_undo_),
      selection_(bindings.selection != nullptr ? *bindings.selection : owned_selection_),
      play_(bindings.play), capture_(std::move(bindings.capture)), attached_(true) {
    // The live editor owns its document codecs, so only the shared scene gets
    // the authored light component used by the component tools.
    initialize(false);
    checkpoint();
    remember_undo_generation();
}

AutomationSession::~AutomationSession() = default;

void AutomationSession::initialize(bool install_owned_document_codecs) {
    if (config_.limits.max_snapshot_history == 0) {
        config_.limits.max_snapshot_history = 1;
    }
    if (config_.limits.max_asset_read_bytes == 0) {
        config_.limits.max_asset_read_bytes = 1;
    }
    register_light_component(scene_.components());

    if (install_owned_document_codecs) {
        // Editor material is an external codec, exactly as the ImGui editor wires
        // it, so scene.save keeps authored shading values without teaching the
        // scene module about editor-only components.
        SceneComponentCodec editor_material;
        editor_material.name = "EditorMaterialComponent";
        editor_material.version = 1;
        editor_material.save = [this](Entity entity, std::vector<u8>& payload) {
            const EditorMaterialComponent* material =
                scene_.registry().try_get<EditorMaterialComponent>(entity);
            if (material == nullptr) {
                return false;
            }
            payload.resize(sizeof(*material));
            std::memcpy(payload.data(), material, sizeof(*material));
            return true;
        };
        editor_material.load = [this](Entity entity, std::span<const u8> payload) {
            if (payload.size() != sizeof(EditorMaterialComponent) || !scene_.registry().valid(entity)) {
                return false;
            }
            EditorMaterialComponent& material =
                scene_.registry().emplace_or_replace<EditorMaterialComponent>(entity);
            std::memcpy(&material, payload.data(), payload.size());
            return true;
        };
        document_.set_external_components({std::move(editor_material)});
    }

    assets_.set_root(project_root_ / "assets");
    assets_.refresh();
}

bool AutomationSession::open_initial(std::string* error) {
    if (attached_) {
        if (error != nullptr) {
            *error = "open_initial is only available on a headless session";
        }
        return false;
    }
    if (config_.scene_path.empty()) {
        checkpoint();
        remember_undo_generation();
        return true;
    }
    CommandError path_error;
    std::filesystem::path scene_path;
    if (!resolve_path(config_.scene_path.string(), false, true, scene_path, path_error)) {
        if (error != nullptr) {
            *error = path_error.message;
        }
        return false;
    }
    std::string open_error;
    if (!document_.open(scene_path, &open_error)) {
        if (error != nullptr) {
            *error = open_error;
        }
        return false;
    }
    undo_.clear();
    selection_.clear();
    revision_ = 1;
    checkpoint();
    remember_undo_generation();
    return true;
}

void AutomationSession::note_external_edit() {
    bump_revision(); // checkpoint() stores a fresh JSON snapshot for the new revision
    // remember_undo_generation() also refreshes the content fingerprint when the
    // opt-in detector is enabled: the just-observed state is adopted immediately,
    // so a burst coalesces into this one bump and the same state cannot re-trigger.
    remember_undo_generation();
    WHALE_LOG_INFO("automation", "revision bumped to {} after an external edit", revision_);
}

bool AutomationSession::sync_external_edits() {
    const bool watch = config_.watch_external_content_edits;
    // Suppression is part of the opt-in contract: while an undo closure is being
    // applied or a session-created isolation guard owns a private undo buffer,
    // any observed change is self-induced, never an external edit. OFF skips this
    // entirely so v1 behavior stays byte-identical.
    if (watch && (undo_.applying() || undo_isolation_depth_ != 0u)) {
        return false;
    }
    // Fast path retained verbatim: a generation change is the v1 signal and is
    // checked before any hashing, so the normal undo path costs nothing extra.
    if (undo_.generation() != observed_undo_generation_) {
        note_external_edit(); // also re-bases both the generation and the fingerprint
        return true;
    }
    if (!watch || !snapshot_fingerprint_valid_) {
        return false;
    }
    // Generation is unchanged, so only a direct external mutation can have
    // altered the scene. Compare the whole derived document state at this seam.
    if (snapshot_fingerprint(document_.snapshot()) == observed_snapshot_fingerprint_) {
        return false;
    }
    note_external_edit();
    return true;
}

editor::ScopedUndoIsolation AutomationSession::isolate_undo() {
    // from (FScopedTestTransactionBuffer),

    // been restored, so the re-based generation is the user's, not the test's.
    if (undo_.applying()) {
        // install_isolation() will refuse; there is no guard to suppress or re-base.
        return editor::ScopedUndoIsolation(undo_, [this]() noexcept { remember_undo_generation(); });
    }
    ++undo_isolation_depth_;
    return editor::ScopedUndoIsolation(undo_, [this]() noexcept {
        // Restore hooks fire innermost-first, so a decrement matches the increment.
        if (undo_isolation_depth_ != 0u) {
            --undo_isolation_depth_;
        }
        // Re-base onto the user's restored scene so a test-induced state is not
        // reported as external at the next frame seam.
        remember_undo_generation();
    });
}

void AutomationSession::remember_undo_generation() noexcept {
    observed_undo_generation_ = undo_.generation();
    if (config_.watch_external_content_edits) {
        // Every baseline refresh -- own write, external bump/checkpoint, isolation
        // restore, undo/redo restore -- adopts the current scene. This is what
        // coalesces bursts and prevents a later identical state from re-triggering.
        observed_snapshot_fingerprint_ = snapshot_fingerprint(document_.snapshot());
        snapshot_fingerprint_valid_ = true;
    }
}

void AutomationSession::note_capture_complete(const std::filesystem::path& path, u32 width, u32 height,
                                              u64 bytes) {
    last_capture_.ready = true;
    last_capture_.pending = false;
    last_capture_.path = path;
    last_capture_.width = width;
    last_capture_.height = height;
    last_capture_.bytes = bytes;
    last_capture_.error.clear();
    last_capture_.revision = revision_;
    WHALE_LOG_INFO("automation", "viewport capture written: {} ({}x{}, {} bytes)",
                 relative_path(path), width, height, bytes);
}

void AutomationSession::note_capture_failed(const std::filesystem::path& path, std::string error) {
    last_capture_.ready = false;
    last_capture_.pending = false;
    last_capture_.path = path;
    last_capture_.width = 0;
    last_capture_.height = 0;
    last_capture_.bytes = 0;
    last_capture_.error = std::move(error);
    last_capture_.revision = revision_;
    WHALE_LOG_ERROR("automation", "viewport capture failed for {}: {}", relative_path(path),
                  last_capture_.error);
}

void AutomationSession::checkpoint() {
    const std::string snapshot = document_.snapshot();
    if (!snapshots_.empty() && snapshots_.back().revision == revision_) {
        snapshots_.back().json = snapshot;
    } else {
        snapshots_.push_back(SnapshotEntry{revision_, snapshot});
    }
    while (snapshots_.size() > config_.limits.max_snapshot_history) {
        snapshots_.pop_front();
    }
}

void AutomationSession::bump_revision() {
    ++revision_;
    checkpoint();
}

std::optional<std::string> AutomationSession::snapshot_at(u64 revision) const {
    if (revision == revision_) {
        return document_.snapshot();
    }
    for (auto iterator = snapshots_.rbegin(); iterator != snapshots_.rend(); ++iterator) {
        if (iterator->revision == revision) {
            return iterator->json;
        }
    }
    return std::nullopt;
}

std::string AutomationSession::handle_line(std::string_view line) {
    std::string parse_error;
    const Json request = Json::parse(line, &parse_error);
    if (!parse_error.empty()) {
        Json response = Json::object();
        response.set("jsonrpc", "2.0");
        response.set("id", Json());
        Json error = Json::object();
        error.set("code", -32700);
        error.set("message", "parse error");
        Json data = Json::object();
        data.set("code", "parse_error");
        data.set("message", parse_error);
        error.set("data", std::move(data));
        response.set("error", std::move(error));
        return response.dump();
    }
    Json response;
    if (!handle_request(request, response)) {
        return {};
    }
    return response.dump();
}

bool AutomationSession::handle_request(const Json& request, Json& response) {
    const Json* id = request.find("id");
    const bool notification = id == nullptr;

    const auto fail = [&](int numeric, std::string code, std::string message, Json data) {
        if (notification) {
            return false;
        }
        Json error = Json::object();
        error.set("code", numeric);
        error.set("message", message);
        data.set("code", std::move(code));
        data.set("message", message);
        error.set("data", std::move(data));
        response = Json::object();
        response.set("jsonrpc", "2.0");
        response.set("id", *id);
        response.set("error", std::move(error));
        return true;
    };

    if (!request.is_object()) {
        return fail(-32600, "invalid_request", "request must be a JSON object", Json::object());
    }
    if (const Json* version = request.find("jsonrpc");
        version != nullptr && (!version->is_string() || version->as_string() != "2.0")) {
        return fail(-32600, "invalid_request", "jsonrpc must be \"2.0\"", Json::object());
    }
    const Json* method = request.find("method");
    if (method == nullptr || !method->is_string() || method->as_string().empty()) {
        return fail(-32600, "invalid_request", "method must be a non-empty string", Json::object());
    }

    std::string token;
    if (const Json* top_token = request.find("token"); top_token != nullptr) {
        if (top_token->is_string()) {
            token = top_token->as_string();
        }
    }
    const Json* params_pointer = request.find("params");
    if (params_pointer != nullptr && !params_pointer->is_object()) {
        return fail(-32602, "invalid_params", "params must be an object", Json::object());
    }
    if (token.empty() && params_pointer != nullptr) {
        if (const Json* param_token = params_pointer->find("token");
            param_token != nullptr && param_token->is_string()) {
            token = param_token->as_string();
        }
    }
    if (config_.token.empty() || token != config_.token) {
        return fail(-32001, "unauthorized", "missing or invalid token", Json::object());
    }

    const Json empty_params = Json::object();
    const Json& params = params_pointer != nullptr ? *params_pointer : empty_params;
    Json result;
    CommandError command_error;
    if (!dispatch(method->as_string(), params, result, command_error)) {
        return fail(command_error.numeric, std::move(command_error.code), std::move(command_error.message),
                    std::move(command_error.data));
    }
    if (notification) {
        return false;
    }
    response = Json::object();
    response.set("jsonrpc", "2.0");
    response.set("id", *id);
    response.set("result", std::move(result));
    return true;
}

bool AutomationSession::resolve_path(std::string_view raw, bool for_write, bool require_exists,
                                     std::filesystem::path& out, CommandError& error) const {
    if (raw.empty() || raw.find('\0') != std::string_view::npos) {
        error.numeric = -32000;
        error.code = "invalid_path";
        error.message = "path must be a non-empty string without NUL bytes";
        return false;
    }
    const std::filesystem::path input{std::string(raw)};
    std::error_code code;
    const std::filesystem::path candidate = input.is_absolute() ? input : project_root_ / input;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(candidate, code);
    if (code) {
        error.numeric = -32000;
        error.code = "invalid_path";
        error.message = "cannot resolve path: " + code.message();
        error.data.set("path", std::string(raw));
        return false;
    }

    const std::filesystem::path relative = canonical.lexically_relative(project_root_);
    if (relative.empty() || relative == "." || relative.is_absolute()) {
        error.numeric = -32000;
        error.code = "invalid_path";
        error.message = "path escapes the project root";
        error.data.set("path", std::string(raw));
        return false;
    }
    for (const std::filesystem::path& part : relative) {
        if (part == "..") {
            error.numeric = -32000;
            error.code = "invalid_path";
            error.message = "path escapes the project root";
            error.data.set("path", std::string(raw));
            return false;
        }
    }
    if (for_write && is_protected_prefix(relative)) {
        error.numeric = -32003;
        error.code = "read_only_path";
        error.message = "assets/, resources/, and .git/ are read-only";
        error.data.set("path", std::string(raw));
        return false;
    }
    if (require_exists) {
        const bool exists = std::filesystem::exists(canonical, code);
        if (code || !exists || !std::filesystem::is_regular_file(canonical, code)) {
            error.numeric = -32000;
            error.code = "not_found";
            error.message = "file does not exist";
            error.data.set("path", std::string(raw));
            return false;
        }
    }
    out = canonical;
    return true;
}

std::string AutomationSession::relative_path(const std::filesystem::path& path) const {
    if (path.empty()) {
        return {};
    }
    const std::filesystem::path relative = path.lexically_relative(project_root_);
    return relative.empty() ? path.generic_string() : relative.generic_string();
}

bool AutomationSession::check_write(const Json& params, WriteContext& context, CommandError& error) {
    if (!config_.allow_writes) {
        error.numeric = -32003;
        error.code = "forbidden";
        error.message = "write tools are disabled; start the host with --allow-writes";
        return false;
    }
    const Json* revision = params.find("revision");
    if (revision == nullptr || !revision->is_number()) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "write requests must carry the revision they read";
        error.data.set("field", "revision");
        return false;
    }
    // JSON numbers are doubles: 2.5 must not silently truncate to revision 2 and
    // pass the conflict gate.
    const f64 revision_number = revision->as_number();
    if (!std::isfinite(revision_number) || std::floor(revision_number) != revision_number ||
        revision_number < 1.0 ||
        // 2^53 is the last integer f64 represents exactly; revisions are tiny.
        revision_number > 9007199254740992.0) {
        error.numeric = -32000;
        error.code = "invalid_argument";
        error.message = "revision must be a positive integer";
        error.data.set("field", "revision");
        return false;
    }
    const u64 requested = static_cast<u64>(revision_number);
    if (requested != revision_) {
        error.numeric = -32000;
        error.code = "conflict";
        error.message = "the scene changed since the revision this request read";
        error.data.set("expected", Json(requested));
        error.data.set("revision", Json(revision_));
        return false;
    }
    context.revision = requested;
    context.dry_run = false;
    if (const Json* dry_run = params.find("dry_run"); dry_run != nullptr) {
        if (!dry_run->is_bool()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "dry_run must be a boolean";
            error.data.set("field", "dry_run");
            return false;
        }
        context.dry_run = dry_run->as_bool();
    }
    return true;
}
} // namespace whale::automation
