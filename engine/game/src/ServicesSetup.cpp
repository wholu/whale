#include "whale/game/ServicesSetup.h"

#include "whale/core/Log.h"
#include "whale/game/Json.h"

#include <cmath>

namespace whale::game {
namespace {

namespace fs = std::filesystem;

// The built-in catalog is compiled in and already unique, so a rejection here is
// a programming error: log it rather than silently ship a missing achievement.
void add_or_log(platform::ServicesCatalog& catalog, platform::AchievementDef definition) {
    std::string error;
    if (!catalog.add_achievement(std::move(definition), &error)) {
        WHALE_LOG_ERROR("game.services", "default catalog: {}", error);
    }
}

void add_or_log(platform::ServicesCatalog& catalog, platform::StatDef definition) {
    std::string error;
    if (!catalog.add_stat(std::move(definition), &error)) {
        WHALE_LOG_ERROR("game.services", "default catalog: {}", error);
    }
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

} // namespace

platform::ServicesCatalog make_default_services_catalog() {
    platform::ServicesCatalog catalog;

    // Tied to events this build actually produces: walking, jumping, survival
    // time and distance. An achievement nobody can earn is a support ticket.
    add_or_log(catalog, {"first_steps", "First Steps", "Move for the first time.", false});
    add_or_log(catalog, {"first_jump", "Up We Go", "Jump for the first time.", false});
    add_or_log(catalog, {"first_metre_of_many", "Wanderer", "Travel 100 metres on foot.", false});
    add_or_log(catalog, {"minute_one", "Getting Warm", "Play for one minute.", true});
    add_or_log(catalog, {"drove_a_car", "Certified Driver", "Enter a vehicle for the first time.", false});

    add_or_log(catalog, {"playtime_seconds", platform::StatKind::Int, 0.0});
    add_or_log(catalog, {"distance_metres", platform::StatKind::Float, 0.0});
    add_or_log(catalog, {"jumps", platform::StatKind::Int, 0.0});
    add_or_log(catalog, {"sessions", platform::StatKind::Int, 0.0});
    return catalog;
}

bool parse_services_catalog(std::string_view text, platform::ServicesCatalog& out,
                            std::string* error) {
    json::Value document;
    std::string parse_error;
    if (!json::parse(text, document, &parse_error)) {
        set_error(error, "invalid JSON: " + parse_error);
        return false;
    }
    if (!document.is_object()) {
        set_error(error, "manifest root must be an object");
        return false;
    }

    platform::ServicesCatalog catalog;

    if (const json::Value* achievements = document.find("achievements");
        achievements != nullptr && !achievements->is_null()) {
        if (!achievements->is_array()) {
            set_error(error, "'achievements' must be an array");
            return false;
        }
        for (const json::Value& entry : achievements->array()) {
            if (!entry.is_object()) {
                set_error(error, "each achievement must be an object");
                return false;
            }
            const json::Value* id = entry.find("id");
            const json::Value* name = entry.find("name");
            if (id == nullptr || !id->is_string() || name == nullptr || !name->is_string()) {
                set_error(error, "each achievement needs a string 'id' and 'name'");
                return false;
            }
            platform::AchievementDef definition;
            definition.id = id->string_or("");
            definition.name = name->string_or("");
            if (const json::Value* description = entry.find("description");
                description != nullptr && description->is_string()) {
                definition.description = description->string_or("");
            }
            if (const json::Value* hidden = entry.find("hidden");
                hidden != nullptr && hidden->is_bool()) {
                definition.hidden = hidden->boolean_or(false);
            }
            std::string add_error;
            if (!catalog.add_achievement(std::move(definition), &add_error)) {
                set_error(error, add_error);
                return false;
            }
        }
    }

    if (const json::Value* stats = document.find("stats"); stats != nullptr && !stats->is_null()) {
        if (!stats->is_array()) {
            set_error(error, "'stats' must be an array");
            return false;
        }
        for (const json::Value& entry : stats->array()) {
            if (!entry.is_object()) {
                set_error(error, "each stat must be an object");
                return false;
            }
            const json::Value* id = entry.find("id");
            if (id == nullptr || !id->is_string()) {
                set_error(error, "each stat needs a string 'id'");
                return false;
            }
            platform::StatDef definition;
            definition.id = id->string_or("");
            if (const json::Value* kind = entry.find("kind"); kind != nullptr && kind->is_string()) {
                const std::string kind_text = kind->string_or("int");
                if (kind_text == "int") {
                    definition.kind = platform::StatKind::Int;
                } else if (kind_text == "float") {
                    definition.kind = platform::StatKind::Float;
                } else {
                    set_error(error, "stat '" + definition.id + "' has unknown kind '" + kind_text +
                                         "' (expected \"int\" or \"float\")");
                    return false;
                }
            }
            if (const json::Value* default_value = entry.find("default");
                default_value != nullptr && default_value->is_number()) {
                definition.default_value = default_value->number_or(0.0);
            }
            std::string add_error;
            if (!catalog.add_stat(std::move(definition), &add_error)) {
                set_error(error, add_error);
                return false;
            }
        }
    }

    if (catalog.achievement_count() == 0 && catalog.stat_count() == 0) {
        set_error(error, "manifest declares neither achievements nor stats");
        return false;
    }
    out = std::move(catalog);
    return true;
}

bool load_services_catalog(const fs::path& path, platform::ServicesCatalog& out, std::string* error) {
    std::string text;
    std::string read_error;
    if (!json::read_text_file(path.string(), text, &read_error)) {
        set_error(error, "cannot read services manifest '" + path.string() + "': " + read_error);
        return false;
    }
    return parse_services_catalog(text, out, error);
}

fs::path default_services_state_path() {
    // Same directory as the default save slot; a packaged build passes its own
    // writable root through --services.
    return fs::path("saves") / "services.json";
}

} // namespace whale::game
