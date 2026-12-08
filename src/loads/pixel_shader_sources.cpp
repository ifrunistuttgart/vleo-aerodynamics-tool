#include "pixel_shader_sources.h"

#include <cstddef>
#include <cstdio>

#include "shader_source.h"
#include "shaders/pixel_loads_glsl.h"

namespace vat::loads::pixel_shader_sources {

namespace {

/** @brief A float as a GLSL literal that parses back to the same value (finite values only). */
std::string glsl_float_literal(float value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.9g", static_cast<double>(value));
    std::string literal = text;
    if (literal.find_first_of(".eE") == std::string::npos) {
        literal += ".0";
    }
    return literal;
}

} // namespace

std::string sample_offsets_declaration(const std::vector<glm::vec2>& offsets) {
    std::string declaration = "const vec2 u_sample_offsets[VAT_MSAA_SAMPLES] = vec2[](";
    for (size_t s = 0; s < offsets.size(); ++s) {
        declaration += (s == 0 ? "" : ", ");
        declaration += "vec2(" + glsl_float_literal(offsets[s].x) + ", " + glsl_float_literal(offsets[s].y) + ")";
    }
    return declaration + ");";
}

std::string g_buffer_vertex_body() {
    gpu::ShaderSource vertex(pixel_glsl::g_buffer_vertex_shader);
    vertex.set("frame_binding", k_frame_binding);
    return vertex.glsl();
}

std::string g_buffer_fragment_body(unsigned int num_msaa_samples, bool write_pressure,
                                   const std::string& sample_offsets, const std::string& gsi_parameters_and_model) {
    gpu::ShaderSource fragment(pixel_glsl::g_buffer_fragment_shader);
    fragment.set("num_msaa_samples", num_msaa_samples)
        .set("write_pressure", write_pressure ? 1 : 0)
        .set("frame_binding", k_frame_binding)
        .set("sample_offsets", sample_offsets)
        .set("gsi_model", gsi_parameters_and_model);
    return fragment.glsl();
}

std::string integration_body(bool write_pressure) {
    gpu::ShaderSource source(pixel_glsl::integration_shader);
    source.set("write_pressure", write_pressure ? 1 : 0)
        .set("workgroup_size", k_workgroup_size)
        .set("pixels_per_invocation_axis", k_pixels_per_invocation_axis)
        .set("tile_size", k_tile_size)
        .set("num_invocations", k_num_invocations)
        .set("first_stride", k_num_invocations / 2)
        .set("partials_binding", k_partials_binding)
        .set("force_sampler_binding", k_first_sampler_binding)
        .set("torque_sampler_binding", k_first_sampler_binding + 1)
        .set("pressure_sampler_binding", k_first_sampler_binding + 2)
        .set("pressure_image_binding", k_pressure_image_binding);
    return source.glsl();
}

} // namespace vat::loads::pixel_shader_sources
