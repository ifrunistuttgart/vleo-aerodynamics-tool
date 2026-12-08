#pragma once
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace vat::loads {

/**
 * @brief Assembly of the final GLSL sources of the pixel-load calculator (pure string work, no graphics API).
 *
 * Each function fills the placeholders of the embedded template. The device adds its preamble when the
 * pipeline is created. They are shared with the shader-compile test.
 */
namespace pixel_shader_sources {

/// @name Layout shared by the C++ code and the GLSL (substituted into the templates in pixel_loads_glsl.h)
/// @{
/** @brief Invocations per workgroup and axis of the integration shader. */
inline constexpr unsigned int k_workgroup_size = 16;
/** @brief Pixels per invocation and axis (each invocation sums a square block in a fixed order). */
inline constexpr unsigned int k_pixels_per_invocation_axis = 2;
/** @brief Pixels per workgroup and axis; one partial sum is written per tile. */
inline constexpr unsigned int k_tile_size = k_workgroup_size * k_pixels_per_invocation_axis;
/** @brief Invocations per workgroup, the size of the shared-memory reduction. */
inline constexpr unsigned int k_num_invocations = k_workgroup_size * k_workgroup_size;

/** @brief `Frame` uniform block of both G-buffer shaders. */
inline constexpr unsigned int k_frame_binding = 1;
/** @brief `Partials` SSBO of the integration shader. */
inline constexpr unsigned int k_partials_binding = 0;
/** @brief Binding of the first G-buffer sampler (force); torque and pressure follow. */
inline constexpr unsigned int k_first_sampler_binding = 1;
/** @brief The optional pressure image of the integration shader. */
inline constexpr unsigned int k_pressure_image_binding = 4;
/// @}

/**
 * @brief The GLSL declaration of the constant array u_sample_offsets (one vec2 per sample).
 * @param offsets Sample positions relative to the pixel centre, in pixels.
 * @return The declaration; floats are printed so that they parse back to the same value.
 */
std::string sample_offsets_declaration(const std::vector<glm::vec2>& offsets);

/**
 * @brief Backend-neutral G-buffer vertex shader (no preamble).
 * @return The GLSL body.
 */
std::string g_buffer_vertex_body();

/**
 * @brief Backend-neutral G-buffer fragment shader with all placeholders filled (no preamble).
 * @param num_msaa_samples Samples of the G-buffer (1 = none).
 * @param write_pressure Whether the pressure target is written.
 * @param sample_offsets sample_offsets_declaration() for more than one sample, otherwise empty.
 * @param gsi_parameters_and_model The `GsiParameters` block declaration followed by the model's GLSL.
 * @return The GLSL body.
 */
std::string g_buffer_fragment_body(unsigned int num_msaa_samples, bool write_pressure,
                                   const std::string& sample_offsets, const std::string& gsi_parameters_and_model);

/**
 * @brief Backend-neutral integration compute shader with all placeholders filled (no preamble).
 * @param write_pressure Whether the pressure image is written.
 * @return The GLSL body.
 */
std::string integration_body(bool write_pressure);

} // namespace pixel_shader_sources

} // namespace vat::loads
