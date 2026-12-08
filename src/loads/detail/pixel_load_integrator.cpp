#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>
#include <array>
#include <span>
#include <stdexcept>
#include <string>

#include "pixel_shader_sources.h"
#include "pixel_load_integrator.h"
#include "shaders/pixel_loads_glsl.h"

namespace vat::loads {

namespace {

// Pixels per workgroup and axis (a 2x2 block per invocation), see pixel_loads_glsl.h.
constexpr unsigned int k_tile_size = 32;

// Binding numbers of pixel_glsl::integration_shader. The Partials SSBO is 0, the G-buffer
// samplers 1 to 3 and the pressure image 4.
constexpr unsigned int k_partials_binding = 0;
constexpr unsigned int k_first_sampler_binding = 1;
constexpr unsigned int k_pressure_image_binding = 4;

/** @brief std140 mirror of the integration shader's `PushConstants` block. */
struct alignas(16) PushConstants {
    float pixel_area__m2; // offset 0
    float padding[3];     // std140 rounds the block up to a multiple of 16
};
static_assert(sizeof(PushConstants) == 16, "PushConstants must match the std140 layout of the GLSL block");

} // namespace

PixelLoadIntegrator::PixelLoadIntegrator(gpu::IDevice& device, unsigned int num_pixel, bool keep_pressure_image)
    : m_device(device), m_num_pixel(num_pixel), m_num_groups((num_pixel + k_tile_size - 1) / k_tile_size),
      m_partials(2 * static_cast<size_t>(m_num_groups) * m_num_groups) {
    gpu::ComputePipelineDesc pipeline_desc;
    pipeline_desc.glsl = pixel_shader_sources::integration_body(keep_pressure_image);
    pipeline_desc.push_constant_bytes = sizeof(PushConstants);
    m_pipeline = m_device.create_pipeline(pipeline_desc);

    m_partials_buffer =
        m_device.create_buffer({m_partials.size() * sizeof(glm::vec4), gpu::BufferUsage::Storage, true});
    if (keep_pressure_image) {
        try {
            gpu::TextureDesc desc{};
            desc.width = num_pixel;
            desc.height = num_pixel;
            desc.format = gpu::Format::R32F;
            desc.usage = gpu::Storage;
            m_pressure_texture = m_device.create_texture(desc);
        } catch (const gpu::OutOfMemory&) {
            throw std::runtime_error("PixelLoadIntegrator: could not allocate the pressure image");
        }
    }

    SPDLOG_DEBUG("PixelLoadIntegrator ready for {}x{} pixels ({} workgroups, {} bytes read back per call)", num_pixel,
                 num_pixel, m_num_groups * m_num_groups, m_partials.size() * sizeof(glm::vec4));
}

PixelLoadIntegrator::~PixelLoadIntegrator() = default;

size_t PixelLoadIntegrator::num_g_buffer_textures() const { return m_pressure_texture ? 3 : 2; }

PixelLoadIntegrator::Sums PixelLoadIntegrator::integrate(std::span<const gpu::ITexture* const> g_buffer,
                                                         float pixel_area__m2, std::vector<float>& pressure_image) {
    // Checked first, so a mismatch leaves nothing recorded. A multisampled G-buffer must be
    // resolved before it is integrated.
    if (g_buffer.size() != num_g_buffer_textures()) {
        throw std::invalid_argument("PixelLoadIntegrator::integrate: wrong number of G-buffer textures");
    }
    for (const gpu::ITexture* texture : g_buffer) {
        if (!texture || texture->desc().samples > 1) {
            throw std::invalid_argument(
                "PixelLoadIntegrator::integrate: the G-buffer must be single-sample (resolve it first)");
        }
    }

    PushConstants push{};
    push.pixel_area__m2 = pixel_area__m2;

    gpu::Bindings bindings;
    bindings.storage_buffers = {{k_partials_binding, m_partials_buffer.get()}};
    for (size_t i = 0; i < g_buffer.size(); ++i) {
        // The binding list holds non-const pointers; the dispatch only samples the texture.
        bindings.sampled_textures.emplace_back(k_first_sampler_binding + static_cast<unsigned int>(i),
                                               const_cast<gpu::ITexture*>(g_buffer[i]));
    }
    if (m_pressure_texture) {
        bindings.storage_images = {{k_pressure_image_binding, m_pressure_texture.get()}};
    }

    const std::unique_ptr<gpu::ICommandList> commands = m_device.begin();
    commands->dispatch(*m_pipeline, bindings, std::as_bytes(std::span<const PushConstants>(&push, 1)), m_num_groups,
                       m_num_groups);
    m_device.submit_and_wait(*commands);
    m_device.read_back(*m_partials_buffer, std::as_writable_bytes(std::span<glm::vec4>(m_partials)));

    if (m_pressure_texture) {
        pressure_image = m_device.read_back(*m_pressure_texture);
    }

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
