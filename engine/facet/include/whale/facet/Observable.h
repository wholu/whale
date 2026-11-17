#pragma once

#include "whale/facet/Types.h"

#include <string>
#include <utility>

namespace whale::facet {

// A versioned value. Widgets cache the version they last applied, so a frame
// only pushes values that actually changed. Reads are cheap and do not mutate.
template <typename T>
class Observable {
public:
    Observable() : value_(T{}), version_(1) {}
    explicit Observable(T initial) : value_(std::move(initial)), version_(1) {}

    [[nodiscard]] const T& get() const { return value_; }
    [[nodiscard]] u64 version() const { return version_; }

    void set(T value) {
        if (value == value_) {
            return;
        }
        value_ = std::move(value);
        ++version_;
        if (version_ == 0) {
            version_ = 1;
        }
    }

    // Updates without a change check. Use when the caller knows the value moved
    // (for example an accumulated float that compares equal at this precision).
    void touch() {
        ++version_;
        if (version_ == 0) {
            version_ = 1;
        }
    }

private:
    T value_;
    u64 version_ = 1;
};

using StringProperty = Observable<std::string>;
using FloatProperty = Observable<f32>;
using BoolProperty = Observable<bool>;
using ColorProperty = Observable<Color>;

} // namespace whale::facet
