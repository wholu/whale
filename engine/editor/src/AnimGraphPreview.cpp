// AnimGraphPreview.cpp - The preview model: source loading, compile and stepping.
//
// Split out of engine/editor/src/AnimGraphDocument.cpp by the module-layout split
// lane. The definitions moved verbatim; the shared helpers now live in
// AnimGraphDocumentSupport.h.

#include "whale/editor/AnimGraphDocument.h"

#include "whale/animation/Sampler.h"
#include "whale/asset/Gltf.h"
#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <system_error>
#include <unordered_map>
#include <unordered_set>


#include "AnimGraphDocumentSupport.h"

namespace whale::editor {

void AnimGraphPreview::rebuild_clip_names() {
    clip_names_.clear();
    clip_names_.reserve(clips_.size());
    std::unordered_set<std::string> used;
    for (usize index = 0; index < clips_.size(); ++index) {
        std::string label = clips_[index].name;
        if (label.empty() || !used.insert(label).second) {
            label = "#" + std::to_string(index);
        }
        clip_names_.push_back(std::move(label));
    }
}

bool AnimGraphPreview::load_source(const std::filesystem::path& path, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    asset::Model model;
    if (!asset::load_gltf(path, model, error)) {
        return false;
    }
    if (model.skeleton.empty()) {
        if (error != nullptr) {
            *error = "source has no skeleton";
        }
        return false;
    }
    skeleton_ = std::move(model.skeleton);
    clips_ = std::move(model.animations);
    source_path_ = path.generic_string();
    compiled_valid_ = false;
    compiled_ = AnimCompiledGraph{};
    diagnostics_.clear();
    time_ = 0.0f;
    rebuild_clip_names();
    return true;
}

void AnimGraphPreview::set_source_model(anim::Skeleton skeleton, std::vector<anim::Clip> clips) {
    skeleton_ = std::move(skeleton);
    clips_ = std::move(clips);
    source_path_.clear();
    compiled_valid_ = false;
    compiled_ = AnimCompiledGraph{};
    diagnostics_.clear();
    time_ = 0.0f;
    rebuild_clip_names();
}

bool AnimGraphPreview::compile(const AnimGraphDocument& document, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (!has_source()) {
        if (error != nullptr) {
            *error = "no animation source loaded";
        }
        return false;
    }
    AnimCompiledGraph next = compile_anim_graph(document, skeleton_, clips_);
    diagnostics_ = next.diagnostics();
    if (!next.ok()) {
        if (error != nullptr) {
            for (const AnimGraphDiagnostic& diagnostic : diagnostics_) {
                if (diagnostic.severity == AnimGraphDiagnostic::Severity::Error) {
                    *error = diagnostic.message;
                    break;
                }
            }
            if (error->empty()) {
                *error = "compilation failed";
            }
        }
        return false;
    }
    compiled_ = std::move(next);
    compiled_valid_ = true;
    return true;
}

bool AnimGraphPreview::advance(f32 real_dt, anim::Pose& out) {
    if (!compiled_valid_ || !has_source()) {
        return false;
    }
    const f32 step = real_dt > 0.0f ? real_dt : 0.0f;
    const f32 scaled = playing_ ? step * time_scale_ : 0.0f;
    time_ += scaled;
    if (time_ < 0.0f) {
        time_ = 0.0f;
    }
    return compiled_.evaluate(time_, scaled, out);
}

void AnimGraphPreview::set_float(std::string_view parameter, f32 value) {
    compiled_.parameters().set_float(anim::hash_name(parameter), value);
}

void AnimGraphPreview::set_bool(std::string_view parameter, bool value) {
    compiled_.parameters().set_bool(anim::hash_name(parameter), value);
}

void AnimGraphPreview::set_trigger(std::string_view parameter) {
    compiled_.parameters().set_trigger(anim::hash_name(parameter));
}


} // namespace whale::editor
