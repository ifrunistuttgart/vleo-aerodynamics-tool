#pragma once
#include <cstddef>

namespace vat::shading {

/** @brief Vertices per triangle in the de-indexed vertex data. */
inline constexpr size_t k_vertices_per_triangle = 3;
/** @brief Floats per vertex position (x, y, z). */
inline constexpr size_t k_floats_per_vertex = 3;
/** @brief Floats per triangle in the de-indexed vertex data (three xyz positions). */
inline constexpr size_t k_floats_per_triangle = k_vertices_per_triangle * k_floats_per_vertex;

} // namespace vat::shading
