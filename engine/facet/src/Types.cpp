#include "whale/facet/Types.h"

#include <algorithm>
#include <cmath>

namespace whale::facet {

f32 apply_easing(Easing easing, f32 t) {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (easing) {
    case Easing::Linear:
        return t;
    case Easing::InQuad:
        return t * t;
    case Easing::OutQuad:
        return 1.0f - (1.0f - t) * (1.0f - t);
    case Easing::InOutQuad:
        return t < 0.5f ? 2.0f * t * t : 1.0f - 2.0f * (1.0f - t) * (1.0f - t);
    case Easing::InCubic:
        return t * t * t;
    case Easing::OutCubic:
        return 1.0f - std::pow(1.0f - t, 3.0f);
    case Easing::InOutCubic:
        return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f;
    case Easing::OutBack: {
        constexpr f32 c1 = 1.70158f;
        constexpr f32 c3 = c1 + 1.0f;
        const f32 shifted = t - 1.0f;
        return 1.0f + c3 * shifted * shifted * shifted + c1 * shifted * shifted;
    }
    }
    return t;
}

} // namespace whale::facet
