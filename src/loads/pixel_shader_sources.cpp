#include "pixel_shader_sources.h"

#include <cstddef>
#include <cstdio>

#include "glsl_preamble.h"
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

std::string g_buffer_vertex_body() { return gpu::ShaderSource(pixel_glsl::g_buffer_vertex_shader).glsl(); }

std::string g_buffer_fragment_body(unsigned int num_msaa_samples, bool write_pressure,
                                   const std::string& sample_offsets, const std::string& gsi_parameters_and_model) {
    gpu::ShaderSource fragment(pixel_glsl::g_buffer_fragment_shader);
    fragment.set("num_msaa_samples", num_msaa_samples)
        .set("write_pressure", write_pressure ? 1 : 0)
        .set("sample_offsets", sample_offsets)
        .set("gsi_model", gsi_parameters_and_model);
    return fragment.glsl();
}

std::string integration_body(bool write_pressure) {
    gpu::ShaderSource source(pixel_glsl::integration_shader);
    source.set("write_pressure", write_pressure ? 1 : 0);
    return source.glsl();
}

std::string g_buffer_vertex_source_gl() { return gl::with_glsl_preamble(g_buffer_vertex_body()); }

std::string g_buffer_fragment_source_gl(unsigned int num_msaa_samples, bool write_pressure,
                                        const std::string& sample_offsets,
                                        const std::string& gsi_parameters_and_model) {
    return gl::with_glsl_preamble(
        g_buffer_fragment_body(num_msaa_samples, write_pressure, sample_offsets, gsi_parameters_and_model));
}

std::string integration_source_gl(bool write_pressure) {
    return gl::with_glsl_preamble(integration_body(write_pressure));
}

} // namespace vat::loads::pixel_shader_sources
