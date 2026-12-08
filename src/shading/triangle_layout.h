#pragma once
#include <cstddef>

namespace vat::shading {

/** @brief Vertices per triangle in the de-indexed vertex data. */
inline constexpr size_t VERTICES_PER_TRIANGLE = 3;
/** @brief Floats per vertex position (x, y, z). */
inline constexpr size_t FLOATS_PER_VERTEX = 3;
/** @brief Floats per triangle in the de-indexed vertex data (three xyz positions). */
inline constexpr size_t FLOATS_PER_TRIANGLE = VERTICES_PER_TRIANGLE * FLOATS_PER_VERTEX;

} // namespace vat::shading
