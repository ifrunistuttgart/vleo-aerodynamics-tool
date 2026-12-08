#pragma once
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace vat::loads {

/**
 * @brief Assembly of the final GLSL sources of the pixel-load calculator (pure string work, no OpenGL).
 *
 * Each function fills the placeholders of the embedded template and prepends the GL preamble, i.e.
 * it returns exactly the text the calculator compiles. They are shared with the shader-compile test.
 */
namespace pixel_shader_sources {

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

/** @brief g_buffer_vertex_body() with the OpenGL preamble. */
std::string g_buffer_vertex_source_gl();

/** @brief g_buffer_fragment_body() with the OpenGL preamble. */
std::string g_buffer_fragment_source_gl(unsigned int num_msaa_samples, bool write_pressure,
                                        const std::string& sample_offsets, const std::string& gsi_parameters_and_model);

/** @brief integration_body() with the OpenGL preamble. */
std::string integration_source_gl(bool write_pressure);

} // namespace pixel_shader_sources

} // namespace vat::loads
