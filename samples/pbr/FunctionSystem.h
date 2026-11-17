#pragma once

// M2: a `scene::System` whose body is a callable.
//
// The frame's steps are being moved out of one long function in order, largest value first, and most of them do
// not need a class of their own yet: a lambda with the captures it already had is enough. This adapter keeps the
// declaration (name + phase + opt-in) explicit while the body stays where the code already lives, so a step can
// move without a rewrite. A step that grows state graduates to its own `System` subclass and this adapter stops
// being used for it.

#include "whale/scene/Systems.h"

#include <functional>
#include <string>

// Its own namespace: the sample already uses `pbr_sample` for its helpers, and two meanings for one name made
// every qualified call ambiguous.
namespace pbr_framesystem {

class FunctionSystem final : public whale::scene::System {
public:
    FunctionSystem(std::string name, whale::scene::SystemPhase phase, std::function<bool()> body,
                   std::function<bool()> enabled = {})
        : System(std::move(name), phase), body_(std::move(body)), enabled_(std::move(enabled)) {}

    [[nodiscard]] bool should_run() const override { return !enabled_ || enabled_(); }
    [[nodiscard]] bool run() override { return body_ ? body_() : true; }

private:
    std::function<bool()> body_;
    std::function<bool()> enabled_;
};

} // namespace pbr_framesystem
