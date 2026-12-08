#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>
#include <array>
#include <span>
#include <stdexcept>
#include <string>

#include "gl_helpers.h"
#include "glsl_preamble.h"
#include "pixel_load_integrator.h"
#include "memory_barrier.h"
#include "shaders/pixel_loads_glsl.h"

namespace vat::loads {

// The gl:: wrappers are this layer's own building blocks; unqualified use keeps
// the OpenGL call sites readable. TU-local, so it never leaks through a header.
using namespace gl;

namespace {

// Pixels per workgroup and axis (a 2x2 block per invocation), see pixel_loads_glsl.h.
constexpr unsigned int k_tile_size = 32;

// Binding numbers of pixel_glsl::integration_shader. The Partials SSBO is 0, the G-buffer
// samplers 1 to 3 (on GL a sampler binding is its texture unit) and the pressure image 4.
constexpr unsigned int k_partials_binding = 0;
constexpr unsigned int k_first_sampler_binding = 1;
constexpr unsigned int k_pressure_image_binding = 4;
constexpr unsigned int k_push_binding = 15; // matches VAT_PUSH in the GL preamble

/** @brief std140 mirror of the integration shader's `PushConstants` block. */
struct alignas(16) PushConstants {
    float pixel_area__m2; // offset 0
    float padding[3];     // std140 rounds the block up to a multiple of 16
};
static_assert(sizeof(PushConstants) == 16, "PushConstants must match the std140 layout of the GLSL block");

std::string integration_shader_source(bool keep_pressure_image) {
    ShaderSource source(pixel_glsl::integration_shader);
    source.set("write_pressure", keep_pressure_image ? 1 : 0);
    return with_glsl_preamble(source.glsl());
}

} // namespace

PixelLoadIntegrator::PixelLoadIntegrator(unsigned int num_pixel, bool keep_pressure_image)
    : m_shader(std::make_unique<ComputeShader>(integration_shader_source(keep_pressure_image))), m_num_pixel(num_pixel),
      m_num_groups((num_pixel + k_tile_size - 1) / k_tile_size),
      m_partials(2 * static_cast<size_t>(m_num_groups) * m_num_groups),
      m_partials_buffer(m_partials.size() * sizeof(glm::vec4), BufferUsage::DynamicRead),
      m_push_buffer(sizeof(PushConstants)) {
    if (keep_pressure_image) {
        m_pressure_texture = std::make_unique<Texture2D>(static_cast<int>(num_pixel), static_cast<int>(num_pixel),
                                                         GL_R32F, GL_RED, GL_FLOAT);
        if (!m_pressure_texture->is_valid()) {
            throw std::runtime_error("PixelLoadIntegrator: could not allocate the pressure image");
        }
    }

    SPDLOG_DEBUG("PixelLoadIntegrator ready for {}x{} pixels ({} workgroups, {} bytes read back per call)", num_pixel,
                 num_pixel, m_num_groups * m_num_groups, m_partials.size() * sizeof(glm::vec4));
}

PixelLoadIntegrator::~PixelLoadIntegrator() = default;

size_t PixelLoadIntegrator::num_g_buffer_textures() const { return m_pressure_texture ? 3 : 2; }

PixelLoadIntegrator::Sums PixelLoadIntegrator::integrate(std::span<const std::shared_ptr<Texture2D>> g_buffer,
                                                         float pixel_area__m2, std::vector<float>& pressure_image) {
    // Checked first, so a mismatch leaves no GL state behind. A multisampled G-buffer must be
    // resolved before it is integrated.
    if (g_buffer.size() != num_g_buffer_textures()) {
        throw std::invalid_argument("PixelLoadIntegrator::integrate: wrong number of G-buffer textures");
    }
    for (const auto& texture : g_buffer) {
        if (!texture || texture->is_multisample()) {
            throw std::invalid_argument(
                "PixelLoadIntegrator::integrate: the G-buffer must be single-sample (resolve it first)");
        }
    }

    m_shader->bind();
    PushConstants push{};
    push.pixel_area__m2 = pixel_area__m2;
    m_push_buffer.upload_value(push);
    m_push_buffer.bind_base(k_push_binding);

    for (size_t i = 0; i < g_buffer.size(); ++i) {
        g_buffer[i]->bind(k_first_sampler_binding + static_cast<unsigned int>(i));
    }
    m_partials_buffer.bind_base(k_partials_binding);
    if (m_pressure_texture) {
        m_pressure_texture->bind_as_image(k_pressure_image_binding, GL_WRITE_ONLY);
    }

    m_shader->dispatch(m_num_groups, m_num_groups);
    memory_barrier(Barrier::ShaderStorage | Barrier::BufferUpdate | Barrier::TextureUpdate);
    m_partials_buffer.read_back(std::span<glm::vec4>(m_partials));

    if (m_pressure_texture) {
        pressure_image = m_pressure_texture->read_back_float();
    }

    for (size_t i = g_buffer.size(); i-- > 0;) {
        g_buffer[i]->unbind(k_first_sampler_binding + static_cast<unsigned int>(i));
    }
    m_shader->unbind();

    // Summed in workgroup order, which the dispatch fixes, so the total is reproducible.
    Sums sums;
    for (size_t group = 0; group < m_partials.size() / 2; ++group) {
        const glm::vec4& force = m_partials[2 * group];
        const glm::vec4& torque = m_partials[2 * group + 1];
        sums.force__N += glm::dvec3(force);
        sums.wetted_area__m2 += force.w;
        sums.torque__Nm += glm::dvec3(torque);
        sums.windward_pixels += torque.w;
    }
    return sums;
}

} // namespace vat::loads
