// AutomationSessionDispatch.cpp - The shared dispatch helper and the read/write method tables.
//
// Split out of engine/automation/src/AutomationSession.cpp by the module-layout split
// lane. The member definitions moved verbatim; the shared helpers now live in
// AutomationSessionSupport.h.

#include "whale/automation/AutomationSession.h"

#include "whale/automation/LightComponent.h"
#include "whale/core/Log.h"
#include "whale/diagnostics/ProcessMemory.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/Components.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <atomic>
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

// Opt-in gate for the read-only `memory.get` tool. process-memory toolset
// ships behind an explicit enable; Whale keeps the same posture with the least
// invasive option available here: a process-wide flag instead of a new field in
// AutomationConfig (whose header is outside this change set). It defaults to
// false, so every existing session and capabilities response is byte-for-byte
// unchanged until a host explicitly calls set_memory_get_enabled(true). Tests
// declare these two free functions locally; no public header is added.
std::atomic<bool> g_memory_get_enabled{false};


// Whale has no UProperty/ClampMin reflection: declared bounds are an explicit
// per-field spec in this dispatch table rather than metadata on a property.
// There is no enum-underlying-type analogue in this protocol, so none is
// faked. Each spec names a concrete argument-extraction site below; the
// pre-dispatch pass only runs while strict integer validation is enabled, so
// the disabled path keeps every v1 response byte-for-byte unchanged.
using IntegerFieldTable = std::map<std::string, std::vector<IntegerFieldSpec>>;

const IntegerFieldTable& integer_field_specs() {
    static const IntegerFieldTable table = {
        {"scene.snapshot", {IntegerFieldSpec::u64("revision")}},
        {"entity.list",
         {IntegerFieldSpec::u64("offset"), IntegerFieldSpec::u64("limit").bounded(0, 10000)}},
        {"component.get", {IntegerFieldSpec::u32("entity")}},
        {"asset.list",
         {IntegerFieldSpec::u64("offset"), IntegerFieldSpec::u64("limit").bounded(0, 10000)}},
        {"asset.search", {IntegerFieldSpec::u64("limit").bounded(0, 10000)}},
        {"asset.read", {IntegerFieldSpec::u64("max_bytes")}},
        {"memory.get", {IntegerFieldSpec::u64("min_bytes")}},
        {"log.tail", {IntegerFieldSpec::u32("lines").bounded(0, 1000)}},
        {"entity.create",
         {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("parent"),
          IntegerFieldSpec::u32("mesh"), IntegerFieldSpec::u32("material")}},
        {"entity.update",
         {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("entity"),
          IntegerFieldSpec::u32("parent")}},
        {"entity.delete",
         {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("entity")}},
        {"component.set",
         {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("entity")}},
        {"material.assign",
         {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("entity"),
          IntegerFieldSpec::u32("renderable_material")}},
        {"light.create", {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("parent")}},
        {"light.update", {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("entity")}},
        {"selection.set",
         {IntegerFieldSpec::u64("revision"), IntegerFieldSpec::u32("entities[]"),
          IntegerFieldSpec::u32("active")}},
        {"undo", {IntegerFieldSpec::u64("revision")}},
        {"redo", {IntegerFieldSpec::u64("revision")}},
        {"scene.open", {IntegerFieldSpec::u64("revision")}},
        {"scene.save", {IntegerFieldSpec::u64("revision")}},
        {"pie.play", {IntegerFieldSpec::u64("revision")}},
        {"pie.pause", {IntegerFieldSpec::u64("revision")}},
        {"pie.step", {IntegerFieldSpec::u64("revision")}},
        {"pie.stop", {IntegerFieldSpec::u64("revision")}},
        {"pie.capture", {IntegerFieldSpec::u64("revision")}},
    };
    return table;
}

} // namespace

void set_memory_get_enabled(bool enabled) noexcept {
    g_memory_get_enabled.store(enabled, std::memory_order_relaxed);
}

bool memory_get_enabled() noexcept {
    return g_memory_get_enabled.load(std::memory_order_relaxed);
}

bool AutomationSession::dispatch(const std::string& method, const Json& params, Json& result,
                                 CommandError& error) {
    // One-shot pre-write validation: rejects before any read/write handler runs.
    // Strict mode is opt-in; while it is off this block is a no-op and the
    // extraction sites below keep their exact v1 semantics.
    if (strict_integer_validation_enabled()) {
        const IntegerFieldTable& table = integer_field_specs();
        const auto found = table.find(method);
        if (found != table.end()) {
            const std::vector<IntegerDiagnostic> diagnostics =
                validate_integer_arguments(params, found->second);
            if (!diagnostics.empty()) {
                Json list = Json::array();
                for (const IntegerDiagnostic& diagnostic : diagnostics) {
                    list.push(diagnostic.to_json());
                }
                error.numeric = -32000;
                error.code = "out_of_bounds";
                error.message = diagnostics.front().message;
                error.data.set("field", diagnostics.front().field);
                error.data.set("path", diagnostics.front().path);
                error.data.set("kind", diagnostics.front().kind);
                error.data.set("diagnostics", std::move(list));
                return false;
            }
        }
    }

    static const std::set<std::string> kReadMethods = {
        "automation.capabilities",
        "revision",
        "scene.query",
        "scene.snapshot",
        "entity.list",
        "component.get",
        "asset.list",
        "asset.search",
        "asset.validate",
        "asset.read",
        "selection.get",
        "log.tail",
        "pie.state",
        "pie.capture.read",
        "memory.get",
    };
    static const std::set<std::string> kWriteMethods = {
        "entity.create", "entity.update", "entity.delete", "component.set", "material.assign",
        "light.create",  "light.update",  "selection.set", "undo",          "redo",
        "scene.open",    "scene.save",    "pie.play",      "pie.pause",     "pie.step",
        "pie.stop",
        "pie.capture",
    };
    if (kReadMethods.contains(method)) {
        return dispatch_read(method, params, result, error);
    }
    if (kWriteMethods.contains(method)) {
        return dispatch_write(method, params, result, error);
    }
    error.numeric = -32601;
    error.code = "method_not_found";
    error.message = "unknown method '" + method + "'";
    return false;
}

bool AutomationSession::dispatch_read(const std::string& method, const Json& params, Json& result,
                                      CommandError& error) {
    if (method == "automation.capabilities") {
        result = Json::object();
        result.set("protocol", kProtocolName);
        result.set("write_enabled", Json(config_.allow_writes));
        result.set("revision", Json(revision_));
        Json limits = Json::object();
        limits.set("max_line_bytes", Json(static_cast<u64>(config_.limits.max_line_bytes)));
        limits.set("request_timeout_ms", Json(static_cast<u64>(config_.limits.request_timeout_ms)));
        limits.set("max_snapshot_history", Json(static_cast<u64>(config_.limits.max_snapshot_history)));
        limits.set("max_asset_read_bytes", Json(static_cast<u64>(config_.limits.max_asset_read_bytes)));
        result.set("limits", std::move(limits));
        Json tools = Json::array();
        const auto add_tool = [&tools](const char* name, bool write, const char* description) {
            Json tool = Json::object();
            tool.set("name", name);
            tool.set("write", Json(write));
            tool.set("description", description);
            tools.push(std::move(tool));
        };
        add_tool("scene.open", true, "Open an .whalescene under the project root (write: replaces the document)");
        add_tool("scene.query", false, "Scene path, revision, dirty flag, and counts");
        add_tool("scene.snapshot", false, "Full .whalescene JSON for a revision");
        add_tool("entity.list", false, "List entities, parents, transforms, and components");
        add_tool("component.get", false, "Read one or all components on an entity");
        add_tool("asset.list", false, "List assets under assets/");
        add_tool("asset.search", false, "Search asset paths");
        add_tool("asset.validate", false, "Validate an asset path and payload");
        add_tool("asset.read", false, "Read an asset payload for whale://assets/<id>");
        add_tool("selection.get", false, "Read the current selection");
        add_tool("log.tail", false, "Read recent log lines");
        add_tool("revision", false, "Read the current scene revision");
        add_tool("entity.create", true, "Create an entity and optional renderable");
        add_tool("entity.update", true, "Update name, transform, or parent");
        add_tool("entity.delete", true, "Delete an entity and its subtree");
        add_tool("component.set", true, "Set component fields with validation");
        add_tool("material.assign", true, "Assign editor material fields");
        add_tool("light.create", true, "Create an entity with a LightComponent");
        add_tool("light.update", true, "Update a LightComponent");
        add_tool("selection.set", true, "Replace the editor selection");
        add_tool("undo", true, "Undo the last transaction");
        add_tool("redo", true, "Redo the last undone transaction");
        add_tool("scene.save", true, "Atomically save the scene");
        add_tool("pie.state", false, "Play-in-editor status and the last viewport capture");
        add_tool("pie.play", true, "Start or resume play-in-editor");
        add_tool("pie.pause", true, "Pause play-in-editor");
        add_tool("pie.step", true, "Advance play-in-editor by one fixed tick");
        add_tool("pie.stop", true, "Stop play-in-editor and restore the authored scene");
        add_tool("pie.capture", true, "Capture the viewport to a project-relative PNG");
        add_tool("pie.capture.read", false, "Read the last viewport capture as whale://pie/capture");
        // Advertised only while the opt-in gate is open; a disabled host sees the
        // exact tool list it saw before this feature existed.
        if (memory_get_enabled()) {
            add_tool("memory.get", false,
                     "Read the current process memory snapshot as typed byte counts (opt-in)");
        }
        result.set("tools", std::move(tools));
        return true;
    }
    if (method == "revision") {
        result = Json::object();
        result.set("revision", Json(revision_));
        return true;
    }
    if (method == "scene.query") {
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("path", relative_path(document_.path()));
        result.set("project_root", project_root_.generic_string());
        result.set("dirty", Json(document_.dirty()));
        result.set("entity_count", Json(static_cast<u64>(scene_.registry().live_count())));
        result.set("undo_depth", Json(static_cast<u64>(undo_.undo_size())));
        result.set("redo_depth", Json(static_cast<u64>(undo_.redo_size())));
        result.set("selection", selection_json(selection_));
        result.set("active", Json(selection_.active()));
        result.set("write_enabled", Json(config_.allow_writes));
        return true;
    }
    if (method == "scene.snapshot") {
        u64 requested = revision_;
        if (const Json* value = params.find("revision"); value != nullptr) {
            if (!value->is_number()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "revision must be a number";
                error.data.set("field", "revision");
                return false;
            }
            // Strict spec: scene.snapshot/revision (pre-validated in dispatch()).
            requested = value->as_u64(0);
        }
        const std::optional<std::string> snapshot = snapshot_at(requested);
        if (!snapshot.has_value()) {
            error.numeric = -32000;
            error.code = "revision_unavailable";
            error.message = "revision is no longer retained";
            error.data.set("revision", Json(requested));
            error.data.set("current", Json(revision_));
            return false;
        }
        std::string parse_error;
        const Json parsed = Json::parse(*snapshot, &parse_error);
        if (!parse_error.empty()) {
            error.numeric = -32603;
            error.code = "internal";
            error.message = "stored scene snapshot is not valid JSON";
            return false;
        }
        result = Json::object();
        result.set("revision", Json(requested));
        result.set("snapshot", parsed);
        return true;
    }
    if (method == "entity.list") {
        u64 offset = 0;
        u64 limit = 1000;
        if (const Json* value = params.find("offset"); value != nullptr) {
            if (!value->is_number()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "offset must be a number";
                error.data.set("field", "offset");
                return false;
            }
            // Strict spec: offset (pre-validated in dispatch()).
            offset = value->as_u64(0);
        }
        if (const Json* value = params.find("limit"); value != nullptr) {
            if (!value->is_number()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "limit must be a number";
                error.data.set("field", "limit");
                return false;
            }
            // Strict spec: limit, declared [0, 10000] (pre-validated in dispatch()).
            limit = std::min<u64>(value->as_u64(0), 10000);
        }
        const Array<Entity>& live = scene_.registry().entities();
        Json entities = Json::array();
        u64 index = 0;
        for (Entity entity : live) {
            if (index++ < offset) {
                continue;
            }
            if (entities.as_array().size() >= limit) {
                break;
            }
            entities.push(entity_summary(entity));
        }
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("count", Json(static_cast<u64>(live.size())));
        result.set("entities", std::move(entities));
        return true;
    }
    if (method == "component.get") {
        const Json* entity_value = params.find("entity");
        u32 entity_id = 0;
        std::string detail;
        // Strict spec: component.get/entity (pre-validated in dispatch()).
        if (entity_value == nullptr || !read_u32(*entity_value, entity_id, detail) ||
            entity_id == 0) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "entity must be a positive integer";
            error.data.set("field", "entity");
            return false;
        }
        const Entity entity = entity_id;
        if (!scene_.registry().valid(entity)) {
            error.numeric = -32000;
            error.code = "not_found";
            error.message = "entity does not exist";
            error.data.set("field", "entity");
            return false;
        }
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("entity", Json(entity));
        if (const Json* component_value_ptr = params.find("component"); component_value_ptr != nullptr) {
            if (!component_value_ptr->is_string()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "component must be a string";
                error.data.set("field", "component");
                return false;
            }
            const std::string component = component_value_ptr->as_string();
            const Json value = component_value(entity, component);
            if (value.is_null()) {
                error.numeric = -32000;
                error.code = "not_found";
                error.message = "component is not present";
                error.data.set("field", "component");
                error.data.set("component", component);
                return false;
            }
            result.set("component", component);
            result.set("value", value);
            return true;
        }
        Json components = Json::object();
        for (const Json& name : component_names(entity).as_array()) {
            components.set(name.as_string(), component_value(entity, name.as_string()));
        }
        result.set("components", std::move(components));
        return true;
    }
    if (method == "asset.list") {
        u64 offset = 0;
        u64 limit = 1000;
        std::string kind_filter;
        if (const Json* value = params.find("offset"); value != nullptr) {
            // Strict spec: offset (pre-validated in dispatch()).
            offset = value->as_u64(0);
        }
        if (const Json* value = params.find("limit"); value != nullptr) {
            // Strict spec: limit, declared [0, 10000] (pre-validated in dispatch()).
            limit = std::min<u64>(value->as_u64(0), 10000);
        }
        if (const Json* value = params.find("kind"); value != nullptr) {
            if (!value->is_string()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "kind must be a string";
                error.data.set("field", "kind");
                return false;
            }
            kind_filter = lower_copy(value->as_string());
        }
        Json assets = Json::array();
        u64 index = 0;
        for (const editor::AssetEntry& entry : assets_.entries()) {
            if (!kind_filter.empty() && kind_name_lower(entry.kind) != kind_filter) {
                continue;
            }
            if (index++ < offset) {
                continue;
            }
            if (assets.as_array().size() >= limit) {
                break;
            }
            Json asset = Json::object();
            asset.set("path", entry.relative.generic_string());
            asset.set("kind", std::string(editor::AssetDatabase::kind_name(entry.kind)));
            asset.set("size", Json(entry.size));
            assets.push(std::move(asset));
        }
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("root", "assets");
        result.set("count", Json(static_cast<u64>(assets_.entries().size())));
        result.set("assets", std::move(assets));
        return true;
    }
    if (method == "asset.search") {
        const Json* query = params.find("query");
        if (query == nullptr || !query->is_string() || query->as_string().empty()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "query must be a non-empty string";
            error.data.set("field", "query");
            return false;
        }
        const u64 limit = [&params]() {
            if (const Json* value = params.find("limit"); value != nullptr) {
                // Strict spec: asset.search/limit (pre-validated in dispatch()).
                return std::min<u64>(value->as_u64(100), 10000);
            }
            return static_cast<u64>(100);
        }();
        // The opt-in ranked matcher
        // produces the candidate order; the legacy path is kept verbatim so a
        // disabled host still sees the exact first-N substring matches in path
        // order. JSON shape, limit, and error handling are unchanged.
        std::vector<const editor::AssetEntry*> matches;
        if (editor::ranked_asset_search_enabled()) {
            std::vector<const editor::AssetEntry*> candidates;
            candidates.reserve(assets_.entries().size());
            for (const editor::AssetEntry& entry : assets_.entries()) {
                candidates.push_back(&entry);
            }
            matches = editor::ranked_asset_entries(candidates, query->as_string());
        } else {
            const std::string needle = lower_copy(query->as_string());
            for (const editor::AssetEntry& entry : assets_.entries()) {
                const std::string path = lower_copy(entry.relative.generic_string());
                if (path.find(needle) != std::string::npos) {
                    matches.push_back(&entry);
                }
            }
        }
        Json assets = Json::array();
        for (const editor::AssetEntry* entry : matches) {
            if (assets.as_array().size() >= limit) {
                break;
            }
            Json asset = Json::object();
            asset.set("path", entry->relative.generic_string());
            asset.set("kind", std::string(editor::AssetDatabase::kind_name(entry->kind)));
            asset.set("size", Json(entry->size));
            assets.push(std::move(asset));
        }
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("query", query->as_string());
        result.set("assets", std::move(assets));
        return true;
    }
    if (method == "asset.validate") {
        const Json* value = params.find("path");
        if (value == nullptr || !value->is_string()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "path must be a string";
            error.data.set("field", "path");
            return false;
        }
        std::filesystem::path path;
        if (!resolve_path(value->as_string(), false, false, path, error)) {
            return false;
        }
        const std::filesystem::path relative = path.lexically_relative(project_root_);
        if (!is_asset_view_path(relative)) {
            error.numeric = -32003;
            error.code = "forbidden";
            error.message = "asset tools only read assets/, scenes/, and resources/";
            error.data.set("path", value->as_string());
            return false;
        }
        std::error_code code;
        Json errors = Json::array();
        bool valid = std::filesystem::is_regular_file(path, code) && !code;
        u64 size = 0;
        if (valid) {
            size = static_cast<u64>(std::filesystem::file_size(path, code));
            if (code) {
                valid = false;
                errors.push("cannot read file size");
            }
        } else {
            errors.push("file does not exist or is not a regular file");
        }
        if (valid && (path.extension() == ".whalescene" || path.extension() == ".scene" ||
                      path.extension() == ".json" || path.extension() == ".gltf")) {
            std::vector<u8> contents;
            std::string read_error;
            if (!load_contents(path, contents, &read_error)) {
                valid = false;
                errors.push(read_error);
            } else {
                const std::string_view text(reinterpret_cast<const char*>(contents.data()), contents.size());
                if (path.extension() == ".whalescene") {
                    Scene scratch;
                    register_light_component(scratch.components());
                    std::string load_error;
                    if (!load_scene_json(scratch, scratch.components(), text, {}, &load_error)) {
                        valid = false;
                        errors.push(load_error.empty() ? "invalid scene document" : load_error);
                    }
                } else {
                    std::string parse_error;
                    (void)Json::parse(text, &parse_error);
                    if (!parse_error.empty()) {
                        valid = false;
                        errors.push(parse_error);
                    }
                }
            }
        }
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("path", relative.generic_string());
        result.set("kind", asset_kind_name(path));
        result.set("size", Json(size));
        result.set("valid", Json(valid));
        result.set("read_only", Json(is_protected_prefix(relative)));
        result.set("errors", std::move(errors));
        return true;
    }
    if (method == "asset.read") {
        const Json* value = params.find("path");
        if (value == nullptr || !value->is_string()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "path must be a string";
            error.data.set("field", "path");
            return false;
        }
        std::filesystem::path path;
        if (!resolve_path(value->as_string(), false, true, path, error)) {
            return false;
        }
        const std::filesystem::path asset_relative = path.lexically_relative(project_root_);
        if (!is_asset_view_path(asset_relative)) {
            error.numeric = -32003;
            error.code = "forbidden";
            error.message = "asset tools only read assets/, scenes/, and resources/";
            error.data.set("path", value->as_string());
            return false;
        }
        u64 max_bytes = config_.limits.max_asset_read_bytes;
        if (const Json* limit = params.find("max_bytes"); limit != nullptr) {
            if (!limit->is_number()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "max_bytes must be a number";
                error.data.set("field", "max_bytes");
                return false;
            }
            // Strict spec: asset.read/max_bytes (pre-validated in dispatch()).
            max_bytes = std::min<u64>(limit->as_u64(max_bytes), max_bytes);
        }
        std::error_code code;
        const u64 size = static_cast<u64>(std::filesystem::file_size(path, code));
        if (code) {
            error.numeric = -32000;
            error.code = "io_error";
            error.message = "cannot read file size";
            return false;
        }
        if (size > max_bytes) {
            error.numeric = -32000;
            error.code = "too_large";
            error.message = "asset exceeds max_bytes";
            error.data.set("size", Json(size));
            error.data.set("max_bytes", Json(max_bytes));
            return false;
        }
        std::vector<u8> contents;
        std::string read_error;
        if (!load_contents(path, contents, &read_error)) {
            error.numeric = -32000;
            error.code = "io_error";
            error.message = read_error;
            return false;
        }
        const std::filesystem::path relative = path.lexically_relative(project_root_);
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("path", relative.generic_string());
        result.set("kind", asset_kind_name(path));
        result.set("size", Json(size));
        result.set("read_only", Json(is_protected_prefix(relative)));
        if (is_utf8_text(contents)) {
            result.set("encoding", "utf8");
            if (contents.empty()) {
                result.set("data", std::string());
            } else {
                result.set("data",
                           std::string(reinterpret_cast<const char*>(contents.data()), contents.size()));
            }
        } else {
            result.set("encoding", "base64");
            result.set("data", base64_encode(contents));
        }
        return true;
    }
    if (method == "selection.get") {
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("entities", selection_json(selection_));
        result.set("active", Json(selection_.active()));
        return true;
    }
    if (method == "pie.state") {
        return pie_state(result, error);
    }
    if (method == "pie.capture.read") {
        return read_capture(result, error);
    }
    if (method == "memory.get") {
        // style: a read-only process-memory snapshot. Nothing
        // in the scene is mutated and revision_ is intentionally not returned
        // or bumped. The sampler lives in diagnostics and mirrors used_physical
        // into global telemetry on every successful read.
        if (!memory_get_enabled()) {
            error.numeric = -32601;
            error.code = "method_not_found";
            error.message = "memory.get is opt-in and disabled";
            return false;
        }
        // Strict parameter contract: one optional numeric `min_bytes` reporting
        // floor (fields below it are reported as 0); `token` is the transport
        // auth field handled by handle_request. Any other key is rejected, and
        // a non-numeric value is rejected regardless of its key.
        u64 min_bytes = 0;
        for (const auto& [key, value] : params.as_object()) {
            if (key == "token") {
                continue;
            }
            if (key != "min_bytes") {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "unknown parameter '" + key + "'";
                error.data.set("field", key);
                return false;
            }
            if (!value.is_number()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "min_bytes must be a number";
                error.data.set("field", "min_bytes");
                return false;
            }
            // Strict spec: memory.get/min_bytes (pre-validated in dispatch()).
            min_bytes = value.as_u64(0);
        }

        const diagnostics::ProcessMemoryStats stats = diagnostics::process_memory_stats();
        const auto bytes = [min_bytes](u64 value) -> Json {
            return Json(value >= min_bytes ? value : static_cast<u64>(0));
        };
        result = Json::object();
        result.set("used_physical", bytes(stats.used_physical));
        result.set("peak_physical", bytes(stats.peak_physical));
        result.set("used_private_physical", bytes(stats.used_private_physical));
        result.set("peak_private_physical", bytes(stats.peak_private_physical));
        result.set("used_virtual", bytes(stats.used_virtual));
        result.set("peak_virtual", bytes(stats.peak_virtual));
        result.set("available_physical", bytes(stats.available_physical));
        result.set("total_physical", bytes(stats.total_physical));
        result.set("read_only", Json(true));
        return true;
    }
    if (method == "log.tail") {
        u32 lines = 100;
        if (const Json* value = params.find("lines"); value != nullptr) {
            if (!value->is_number()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "lines must be a number";
                error.data.set("field", "lines");
                return false;
            }
            // Strict spec: log.tail/lines, declared [0, 1000] (pre-validated in dispatch()).
            lines = std::min<u32>(value->as_u32(100), 1000);
        }
        const std::vector<std::string> recent = log_recent_lines(lines);
        Json entries = Json::array();
        for (const std::string& line : recent) {
            entries.push(line);
        }
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("lines", std::move(entries));
        return true;
    }
    error.numeric = -32601;
    error.code = "method_not_found";
    error.message = "unknown read method";
    return false;
}

bool AutomationSession::dispatch_write(const std::string& method, const Json& params, Json& result,
                                       CommandError& error) {
    if (method == "entity.create") {
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        Json created;
        if (!apply_scene_write(
                "entity.create", context,
                [&](CommandError& mutation_error) { return create_entity(params, created, mutation_error); },
                result, error)) {
            return false;
        }
        for (const auto& [key, value] : created.as_object()) {
            result.set(key, value);
        }
        return true;
    }
    if (method == "entity.update") {
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        return apply_scene_write(
            "entity.update", context,
            [&](CommandError& mutation_error) { return update_entity(params, mutation_error); }, result,
            error);
    }
    if (method == "entity.delete") {
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        Json deleted;
        if (!apply_scene_write(
                "entity.delete", context,
                [&](CommandError& mutation_error) { return delete_entity(params, deleted, mutation_error); },
                result, error)) {
            return false;
        }
        for (const auto& [key, value] : deleted.as_object()) {
            result.set(key, value);
        }
        return true;
    }
    if (method == "component.set") {
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        const Json* entity_value = params.find("entity");
        const Json* component = params.find("component");
        const Json* value = params.find("value");
        u32 entity_id = 0;
        std::string entity_detail;
        // Strict spec: component.set/entity (pre-validated in dispatch()).
        if (entity_value == nullptr || !read_u32(*entity_value, entity_id, entity_detail) ||
            entity_id == 0) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "entity must be a positive integer";
            error.data.set("field", "entity");
            return false;
        }
        if (component == nullptr || !component->is_string()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "component must be a string";
            error.data.set("field", "component");
            return false;
        }
        if (value == nullptr || !value->is_object()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "value must be an object";
            error.data.set("field", "value");
            return false;
        }
        const Entity entity = entity_id;
        const std::string component_name = component->as_string();
        return apply_scene_write(
            "component.set", context,
            [&](CommandError& mutation_error) {
                return set_component_value(entity, component_name, *value, mutation_error);
            },
            result, error);
    }
    if (method == "material.assign") {
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        Json assigned;
        if (!apply_scene_write(
                "material.assign", context,
                [&](CommandError& mutation_error) {
                    return assign_material(params, assigned, mutation_error);
                },
                result, error)) {
            return false;
        }
        for (const auto& [key, value] : assigned.as_object()) {
            result.set(key, value);
        }
        return true;
    }
    if (method == "light.create") {
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        Json created;
        if (!apply_scene_write(
                "light.create", context,
                [&](CommandError& mutation_error) { return create_light(params, created, mutation_error); },
                result, error)) {
            return false;
        }
        for (const auto& [key, value] : created.as_object()) {
            result.set(key, value);
        }
        return true;
    }
    if (method == "light.update") {
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        return apply_scene_write(
            "light.update", context,
            [&](CommandError& mutation_error) { return update_light(params, mutation_error); }, result,
            error);
    }
    if (method == "selection.set") {
        return set_selection(params, result, error);
    }
    if (method == "undo") {
        return perform_undo_redo(false, params, result, error);
    }
    if (method == "redo") {
        return perform_undo_redo(true, params, result, error);
    }
    if (method == "scene.open") {
        // Replacing the live document is a write: it requires --allow-writes and the
        // revision the caller read, so a stale retry cannot discard newer work.  The
        // dirty guard is separate: `force` still consents to dropping unsaved edits.
        WriteContext context;
        if (!check_write(params, context, error)) {
            return false;
        }
        const Json* value = params.find("path");
        if (value == nullptr || !value->is_string()) {
            error.numeric = -32000;
            error.code = "invalid_argument";
            error.message = "path must be a string";
            error.data.set("field", "path");
            return false;
        }
        bool force = false;
        if (const Json* force_value = params.find("force"); force_value != nullptr) {
            if (!force_value->is_bool()) {
                error.numeric = -32000;
                error.code = "invalid_argument";
                error.message = "force must be a boolean";
                error.data.set("field", "force");
                return false;
            }
            force = force_value->as_bool();
        }
        if (document_.dirty() && !force) {
            error.numeric = -32000;
            error.code = "dirty_document";
            error.message = "the current scene has unsaved changes; pass force to discard them";
            error.data.set("path", relative_path(document_.path()));
            return false;
        }
        std::filesystem::path path;
        if (!resolve_path(value->as_string(), false, true, path, error)) {
            return false;
        }
        if (context.dry_run) {
            result = Json::object();
            result.set("applied", false);
            result.set("dry_run", true);
            result.set("would_open", true);
            result.set("revision", Json(revision_));
            result.set("path", relative_path(path));
            return true;
        }
        if (!context.dry_run && play_ != nullptr && play_->active()) {
            error.numeric = -32000;
            error.code = "pie_active";
            error.message = "stop play-in-editor (pie.stop) before opening another scene";
            return false;
        }
        std::string open_error;
        if (!document_.open(path, &open_error)) {
            error.numeric = -32000;
            error.code = "open_failed";
            error.message = open_error;
            return false;
        }
        undo_.clear();
        selection_.clear();
        // A different document owns a different revision history; retaining
        // the old scenes would serve stale snapshots for the new one.
        snapshots_.clear();
        bump_revision();
        remember_undo_generation();
        result = Json::object();
        result.set("revision", Json(revision_));
        result.set("path", relative_path(path));
        result.set("entity_count", Json(static_cast<u64>(scene_.registry().live_count())));
        return true;
    }
    if (method == "scene.save") {
        return save_scene(params, result, error);
    }
    if (method == "pie.play" || method == "pie.pause" || method == "pie.step" ||
        method == "pie.stop") {
        return pie_control(method, params, result, error);
    }
    if (method == "pie.capture") {
        return pie_capture(params, result, error);
    }
    error.numeric = -32601;
    error.code = "method_not_found";
    error.message = "unknown write method";
    return false;
}
} // namespace whale::automation
