#pragma once

// v2 opt-in ("Let a game take
// has_ue_physics_properties SetPhysicsTransform writes"). adds an override
// delegate consulted before a physics transform write is enqueued; if the
// delegate consumes the write, the default physics command is skipped. This
// lets a game (e.g. network prediction) take over a transform write.
//
// Whale uses a fixed-capacity ordered chain of predicates instead of a
// multicast delegate, so behavior stays deterministic and allocation-free on
// the hot path. `try_consume` returns true when a handler consumed the write.

#include "whale/core/Config.h"

#include <functional>
#include <vector>

namespace whale::net {

struct OverrideWrite {
    u64 entity = 0;
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 yaw = 0.0f;
};

class OverrideWriteChain {
public:
    using Handler = std::function<bool(const OverrideWrite&)>;

    // Handlers are tried in registration order; the first returning true wins.
    void add(Handler handler) { handlers_.push_back(std::move(handler)); }

    [[nodiscard]] bool try_consume(const OverrideWrite& write) const {
        for (const Handler& handler : handlers_) {
            if (handler(write)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] usize size() const noexcept { return handlers_.size(); }
    void clear() { handlers_.clear(); }

private:
    std::vector<Handler> handlers_;
};

// ---------------------------------------------------------------------------
// Opt-in scoped predict-access policy
//

// "default-deny client <predicts> transform access on entities driven by a
// keyframed_movement_component." gates every predicted transform access
// behind a read/write policy pair whose cvars default to 4 (runtime error), on
// the scale 0=proceed, 1=warn, 2=skip+warn, 3=abort prediction, 4=runtime
// error. The policy is `Proceed + clamp(cvar, 0, 4)`. Cvars are consulted only
// in BeginSimulation so an in-flight component keeps its policy for the whole
// simulation; a denial logs a generic access-policy message.
//
// a small PER-INSTANCE value object (no process-wide
// globals). Both policies default to Proceed so existing callers are unaffected
// until a scope explicitly opts in. Nesting uses a saved-state stack so each
// end_simulation restores the policy that was active when its matching
// begin_simulation ran.
// ---------------------------------------------------------------------------

inline constexpr i32 kDefaultPredictAccessCvar = 4;

enum class PredictAccessPolicy : u8 {
    Proceed = 0,
    Warn = 1,
    Skip = 2,
    Abort = 3,
    RuntimeError = 4,
};

class PredictAccessPolicyGuard {
public:
    // Save whatever policy is currently active, then apply the two cvars.
    // Cvars are read here only: the effective policy is frozen for the scope.
    void begin_simulation(i32 read_cvar, i32 write_cvar) {
        stack_.push_back(SavedState{read_policy_, write_policy_});
        read_policy_ = from_cvar(read_cvar);
        write_policy_ = from_cvar(write_cvar);
    }

    // Restore the policies saved by the matching begin_simulation. Calling
    // without an active scope is a no-op (the guard stays at its defaults).
    void end_simulation() noexcept {
        if (stack_.empty()) {
            return;
        }
        const SavedState saved = stack_.back();
        stack_.pop_back();
        read_policy_ = saved.read;
        write_policy_ = saved.write;
    }

    [[nodiscard]] PredictAccessPolicy read_policy() const noexcept { return read_policy_; }
    [[nodiscard]] PredictAccessPolicy write_policy() const noexcept { return write_policy_; }

    // Effective policy for the requested access kind. A non-Proceed result is
    // a denial: the caller should log a generic access-policy message and act
    // on the policy without exposing the cvar values.
    [[nodiscard]] PredictAccessPolicy check_access(bool write) const noexcept {
        return write ? write_policy_ : read_policy_;
    }

private:
    struct SavedState {
        PredictAccessPolicy read;
        PredictAccessPolicy write;
    };

    [[nodiscard]] static constexpr PredictAccessPolicy from_cvar(i32 cvar) noexcept {
        // policy = Proceed + clamp(cvar, 0, 4)
        const i32 clamped = cvar < 0 ? 0 : (cvar > 4 ? 4 : cvar);
        return static_cast<PredictAccessPolicy>(static_cast<u8>(clamped));
    }

    PredictAccessPolicy read_policy_ = PredictAccessPolicy::Proceed;
    PredictAccessPolicy write_policy_ = PredictAccessPolicy::Proceed;
    std::vector<SavedState> stack_{};
};

} // namespace whale::net
