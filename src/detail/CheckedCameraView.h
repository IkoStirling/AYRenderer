#pragma once

#include <AYMath/MathTypes.h>

#include <algorithm>
#include <cmath>

namespace ayt::render::detail {

inline bool tryInvertCameraView(const math::Float4x4& view, math::Float4x4& output)
{
    // Float4x4::inverse chooses its determinant from this same affine row test.
    const bool affine = std::abs(view(3, 0)) < MATH_EPSILON
        && std::abs(view(3, 1)) < MATH_EPSILON
        && std::abs(view(3, 2)) < MATH_EPSILON
        && std::abs(view(3, 3) - 1.0f) < MATH_EPSILON;
    const float determinant = affine
        ? math::Float3x3(view(0, 0), view(0, 1), view(0, 2),
                        view(1, 0), view(1, 1), view(1, 2),
                        view(2, 0), view(2, 1), view(2, 2)).determinant()
        : view.determinant();
    if (!std::isfinite(determinant) || std::abs(determinant) < MATH_EPSILON) {
        return false;
    }
    auto inverse = view.inverse();
    if (!std::all_of(inverse.ptr(), inverse.ptr() + 16,
                     [](float element) { return std::isfinite(element); })) {
        return false;
    }
    output = inverse;
    return true;
}

} // namespace ayt::render::detail
