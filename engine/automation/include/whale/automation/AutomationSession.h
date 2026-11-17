#pragma once

#include "whale/automation/Json.h"
#include "whale/editor/AssetDatabase.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/Selection.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Scene.h"

#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {
class PlaySession;
} // namespace whale::editor

namespace whale::automation {

struct AutomationLimits {
    // Longest accepted JSON-RPC line. Longer lines close the connection.
    usize max_line_bytes = 1024u * 1024u;
    // Queue deadline for one request before the main thread dispatches it.
    u32 request_timeout_ms = 5000;
    // Revision snapshots retained for whale://scene/<revision>.
    usize max_snapshot_history = 32;
    // Largest asset payload returned by asset.read.
    usize max_asset_read_bytes = 1024u * 1024u;
};

struct AutomationConfig {
    // Every requested path is resolved and checked against this directory.
    std::filesystem::path project_root;
    // Optional scene opened at startup, relative to the project root or absolute.
    std::filesystem::path scene_path;
    // Required by every JSON-RPC request (top-level "token" or params.token).
    std::string token;
    // Read tools are always available; write tools require this flag.
    bool allow_writes = false;
    // Opt-in (default OFF): detect edits made to the shared scene outside this
    // session by fingerprinting the whole document snapshot at the frame seam.

    // Whale has no INI/config subsystem, so this ports the external-change
    // *decision contract* only: content hash, burst coalescing, suppression,
    // and a fresh derived snapshot on detection -- not config files. OFF keeps
    // the v1 generation-only behavior byte-identical and allocates nothing.
    bool watch_external_content_edits = false;
    AutomationLimits limits;
};

// Where a viewport capture came from. Captured means the handler encoded the
// PNG during the call; Queued means the live editor will finish it at the end of
// the next rendered frame; Failed means no file was produced.
enum class CaptureDisposition : u8 {
    Failed,
    Captured,
    Queued,
};

struct CaptureCompletion {
    u32 width = 0;
    u32 height = 0;
    u64 bytes = 0;
};

using CaptureHandler =
    std::function<CaptureDisposition(const std::filesystem::path& path, CaptureCompletion& completion,
                                     std::string& error)>;

// The editor owns its scene, document, undo stack, and selection. A live
// attachment passes those references plus the running PlaySession and viewport
// capture hook; the headless constructor keeps owning private copies.
struct AutomationBindings {
    Scene* scene = nullptr;
    editor::SceneDocument* document = nullptr;
    editor::UndoStack* undo = nullptr;
    editor::Selection* selection = nullptr;
    editor::PlaySession* play = nullptr;
    CaptureHandler capture;
};

// Applies automation commands to one SceneDocument. All mutation runs on the
// caller's thread: the socket server only queues request lines and the host's
// main loop calls handle_line(). This keeps the scene, undo stack, and selection
// single-threaded while readers and writers connect in parallel.
class AutomationSession {
public:
    explicit AutomationSession(AutomationConfig config);
    AutomationSession(AutomationConfig config, AutomationBindings bindings);
    ~AutomationSession();

    AutomationSession(const AutomationSession&) = delete;
    AutomationSession& operator=(const AutomationSession&) = delete;

    [[nodiscard]] bool open_initial(std::string* error = nullptr);

    [[nodiscard]] Scene& scene() noexcept { return scene_; }
    [[nodiscard]] const Scene& scene() const noexcept { return scene_; }
    [[nodiscard]] editor::SceneDocument& document() noexcept { return document_; }
    [[nodiscard]] const editor::SceneDocument& document() const noexcept { return document_; }
    [[nodiscard]] editor::UndoStack& undo_stack() noexcept { return undo_; }
    [[nodiscard]] editor::Selection& selection() noexcept { return selection_; }
    [[nodiscard]] u64 revision() const noexcept { return revision_; }
    [[nodiscard]] bool allow_writes() const noexcept { return config_.allow_writes; }
    [[nodiscard]] const AutomationConfig& config() const noexcept { return config_; }
    [[nodiscard]] bool attached() const noexcept { return attached_; }
    [[nodiscard]] editor::PlaySession* play_session() const noexcept { return play_; }

    // Call after a human editor or another client changed the scene outside this
    // session. The next write carrying the old revision returns conflict.
    void note_external_edit();

    // Compares the shared undo stack's generation with the last value observed
    // by this session and bumps the revision when a human changed it. The live
    // editor calls this once per frame after panel input; automation's own
    // writes update the observed value so they are never reported as external.
    // Returns true when a bump happened.
    //
    // With AutomationConfig::watch_external_content_edits enabled (opt-in), a
    // whole-document fingerprint is also compared when the generation is
    // unchanged, so a direct external mutation (which records no undo entry)
    // is detected at the same seam. Detection calls the existing
    // note_external_edit(); suppression applies while the undo stack is
    // applying a closure or a ScopedUndoIsolation guard is alive. The stored
    // fingerprint is refreshed at every remembered baseline, which coalesces
    // bursts and rebases after undo/redo restores. Default OFF is v1 behavior.
    bool sync_external_edits();

    // Opt-in isolation for automation/editor tests. While the returned guard is
    // alive, this session's writes record into a private undo buffer that is
    // discarded on release, so the user's undo+redo history and generation stay
    // untouched. Restoring re-bases the observed generation, preventing a
    // test-induced bump from being reported as a human edit by the next
    // sync_external_edits(). The guard is inactive (harmless) if an undo is
    // currently being applied.
    [[nodiscard]] editor::ScopedUndoIsolation isolate_undo();

    // Called by the live editor after a queued capture finished (or failed).
    // The path must be the one handed to CaptureHandler.
    void note_capture_complete(const std::filesystem::path& path, u32 width, u32 height, u64 bytes);
    void note_capture_failed(const std::filesystem::path& path, std::string error);

    // Parses one line-delimited JSON-RPC request and returns one response line.
    // Notifications return an empty string.
    [[nodiscard]] std::string handle_line(std::string_view line);

    // Same operation for an already parsed request. Returns false when the
    // request was a notification and therefore has no response.
    bool handle_request(const Json& request, Json& response);

    // Retained scene snapshot for a revision, when it is still in the bounded
    // history. The current revision is always available.
    [[nodiscard]] std::optional<std::string> snapshot_at(u64 revision) const;

private:
    struct CommandError {
        int numeric = -32603;
        std::string code = "internal";
        std::string message;
        Json data = Json::object();
    };

    struct SnapshotEntry {
        u64 revision = 0;
        std::string json;
    };

    struct WriteContext {
        u64 revision = 0;
        bool dry_run = false;
    };

    struct CaptureRecord {
        bool ready = false;
        bool pending = false;
        std::filesystem::path path;
        u64 revision = 0;
        u32 width = 0;
        u32 height = 0;
        u64 bytes = 0;
        std::string error;
    };

    bool dispatch(const std::string& method, const Json& params, Json& result, CommandError& error);
    bool dispatch_read(const std::string& method, const Json& params, Json& result, CommandError& error);
    bool dispatch_write(const std::string& method, const Json& params, Json& result, CommandError& error);

    [[nodiscard]] bool check_write(const Json& params, WriteContext& context, CommandError& error);

    [[nodiscard]] bool resolve_path(std::string_view raw, bool for_write, bool require_exists,
                                    std::filesystem::path& out, CommandError& error) const;
    [[nodiscard]] std::string relative_path(const std::filesystem::path& path) const;

    void checkpoint();
    void bump_revision();

    // Applies one scene mutation. On failure the pre-write snapshot is restored.
    // On success the change is one undo transaction and one revision bump.
    bool apply_scene_write(std::string name, const WriteContext& context,
                           const std::function<bool(CommandError&)>& mutate, Json& result,
                           CommandError& error);

    // Selection is editor state, not scene data: it gets its own undo entry so
    // undo/redo still round-trips it without marking the document dirty.
    bool apply_selection_write(std::string name, const WriteContext& context,
                               const std::vector<Entity>& entities, Entity active, Json& result,
                               CommandError& error);
    void set_selection_state(const std::vector<Entity>& entities, Entity active);

    [[nodiscard]] Json diff_snapshots(std::string_view before, std::string_view after) const;
    [[nodiscard]] Json component_value(Entity entity, std::string_view component) const;
    [[nodiscard]] Json component_names(Entity entity) const;
    [[nodiscard]] Json entity_summary(Entity entity) const;

    bool set_component_value(Entity entity, std::string_view component, const Json& value,
                             CommandError& error);
    bool create_entity(const Json& params, Json& created, CommandError& error);
    bool update_entity(const Json& params, CommandError& error);
    bool delete_entity(const Json& params, Json& deleted, CommandError& error);
    bool create_light(const Json& params, Json& created, CommandError& error);
    bool update_light(const Json& params, CommandError& error);
    bool assign_material(const Json& params, Json& assigned, CommandError& error);
    bool set_selection(const Json& params, Json& applied, CommandError& error);
    bool perform_undo_redo(bool redo, const Json& params, Json& result, CommandError& error);
    bool save_scene(const Json& params, Json& result, CommandError& error);

    bool pie_state(Json& result, CommandError& error) const;
    bool pie_control(const std::string& method, const Json& params, Json& result, CommandError& error);
    bool pie_capture(const Json& params, Json& result, CommandError& error);
    bool read_capture(Json& result, CommandError& error) const;

    void remember_undo_generation() noexcept;
    void initialize(bool install_owned_document_codecs);

    AutomationConfig config_;
    std::filesystem::path project_root_;

    // Headless mode owns these; the attached constructor binds the references
    // below to the live editor instead. They are always constructed so the
    // reference members have a valid target regardless of mode.
    Scene owned_scene_;
    editor::SceneDocument owned_document_;
    editor::UndoStack owned_undo_;
    editor::Selection owned_selection_;

    Scene& scene_;
    editor::SceneDocument& document_;
    // Kept as a reference: callers in several modules use `.` syntax, so scoped
    // isolation redirects inside UndoStack instead of rebinding this reference.
    editor::UndoStack& undo_;
    editor::Selection& selection_;

    editor::AssetDatabase assets_;
    editor::PlaySession* play_ = nullptr;
    CaptureHandler capture_;
    bool attached_ = false;
    u64 observed_undo_generation_ = 0;

    // Opt-in external-change detector state.
    // FNV-1a over document_.snapshot(); compared only within one session, so it
    // needs no cross-run stability. Refreshed by remember_undo_generation(),
    // which every own write, external bump, and undo/redo restore already calls.
    u64 observed_snapshot_fingerprint_ = 0;
    bool snapshot_fingerprint_valid_ = false;
    // Depth of live session-created ScopedUndoIsolation guards. Suppresses the
    // opt-in detector while a test is mutating the scene through a private undo
    // buffer; incremented by isolate_undo(), decremented by its restore hook.
    u32 undo_isolation_depth_ = 0;

    CaptureRecord last_capture_;
    u64 revision_ = 1;
    std::deque<SnapshotEntry> snapshots_;
};

} // namespace whale::automation
