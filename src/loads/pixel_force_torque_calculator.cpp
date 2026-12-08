#include <algorithm>
#include <cmath>
#include <limits>
#include "pixel_force_torque_calculator.h"
#include "leeward_classification.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <variant>
#include <glm/glm.hpp>

#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>

// custom abstractions
#include "device_factory.h"
#include "flow_camera.h"
#include "gsi_parameter_block.h"
#include "pixel_load_integrator.h"
#include "pixel_shader_sources.h"

namespace vat::loads {

using gpu::FlowCamera;
using gpu::make_flow_camera;

// Everything that lives on the GPU. The device is declared first so it is destroyed last,
// after every object created from it.
struct PixelForceTorqueCalculator::GpuState {
    std::unique_ptr<gpu::IDevice> device;
    // Force, torque and, with the pressure image, pressure, see pixel_loads_glsl.h.
    std::vector<std::unique_ptr<gpu::ITexture>> g_buffer_textures;
    std::unique_ptr<gpu::ITexture> depth_target;
    // With MSAA: the G-buffer resolved (sample mean) into single-sample textures.
    std::vector<std::unique_ptr<gpu::ITexture>> resolved_textures;
    std::unique_ptr<gpu::IGraphicsPipeline> g_buffer_pipeline;
    std::unique_ptr<gpu::IBuffer> frame_buffer;   // the shader's `Frame` block, once per evaluation
    std::unique_ptr<GsiParameterBlock> gsi_block; // layout of the model's `GsiParameters` block
    std::unique_ptr<gpu::IBuffer> gsi_buffer;     // its buffer; null if the model has no parameters
    std::unique_ptr<gpu::IBuffer> vertex_buffer;  // untransformed positions
    std::unique_ptr<gpu::IBuffer> normal_buffer;  // per-vertex normals
    std::unique_ptr<PixelLoadIntegrator> integrator;
};

namespace {

// `num_targets` RGBA32F targets, sampled texel by texel and never filtered, with `num_samples`
// samples per pixel (1 = ordinary textures), plus, if `with_depth`, a depth target. Colour targets
// of a multisampled G-buffer are rendered to; resolve targets (single-sample) are only sampled.
// Returns false, with nothing left allocated, if the memory is not available.
bool create_g_buffer(gpu::IDevice& device, std::vector<std::unique_ptr<gpu::ITexture>>& textures,
                     std::unique_ptr<gpu::ITexture>* depth, unsigned int num_pixel, unsigned int num_samples,
                     size_t num_targets, std::uint32_t usage) {
    try {
        for (size_t i = 0; i < num_targets; ++i) {
            gpu::TextureDesc desc{};
            desc.width = num_pixel;
            desc.height = num_pixel;
            desc.format = gpu::Format::RGBA32F;
            desc.samples = num_samples;
            desc.usage = usage;
            textures.push_back(device.create_texture(desc));
        }
        if (depth != nullptr) {
            gpu::TextureDesc desc{};
            desc.width = num_pixel;
            desc.height = num_pixel;
            desc.format = gpu::Format::Depth;
            desc.samples = num_samples;
            desc.usage = gpu::DepthTarget;
            *depth = device.create_texture(desc);
        }
        return true;
    } catch (const gpu::OutOfMemory&) {
        textures.clear();
        if (depth != nullptr) {
            depth->reset();
        }
        return false;
    }
}

/**
 * @brief Allocates the G-buffer for `num_samples` and checks that the final pass can render into it.
 *
 * With MSAA the samples are resolved by the device (sample mean) into a single-sample copy, which
 * the integration reads: much faster than fetching every sample there.
 * @return false, with nothing left allocated, if the memory is not available or the device rejects
 * the targets (gpu::OutOfMemory).
 */
bool create_render_targets(gpu::IDevice& device, std::vector<std::unique_ptr<gpu::ITexture>>& g_buffer_textures,
                           std::unique_ptr<gpu::ITexture>& depth_target,
                           std::vector<std::unique_ptr<gpu::ITexture>>& resolved_textures, unsigned int num_pixel,
                           unsigned int num_samples, size_t num_targets) {
    const auto release = [&] {
        g_buffer_textures.clear();
        depth_target.reset();
        resolved_textures.clear();
    };
    if (!create_g_buffer(device, g_buffer_textures, &depth_target, num_pixel, num_samples, num_targets,
                         gpu::RenderTarget | gpu::Sampled)) {
        return false;
    }
    if (num_samples > 1 &&
        !create_g_buffer(device, resolved_textures, nullptr, num_pixel, 1, num_targets, gpu::Sampled)) {
        release();
        return false;
    }
    gpu::RenderPassDesc pass;
    for (const auto& texture : g_buffer_textures) {
        pass.color.push_back(texture.get());
    }
    pass.depth = depth_target.get();
    for (const auto& texture : resolved_textures) {
        pass.resolve.push_back(texture.get());
    }
    try {
        device.check_render_targets(pass);
    } catch (const gpu::OutOfMemory&) {
        release();
        return false;
    }
    return true;
}

using pixel_shader_sources::FRAME_BINDING; // `Frame` block of the G-buffer shaders

/** @brief std140 mirror of the G-buffer shaders' `PushConstants` block; a mat3 is three vec4 columns. */
struct alignas(16) PushConstants {
    glm::mat4 model;            // offset 0
    glm::vec4 normal_matrix[3]; // offset 64; columns, w unused
};
static_assert(sizeof(PushConstants) == 112, "PushConstants must match the std140 layout of the GLSL block");
static_assert(offsetof(PushConstants, normal_matrix) == 64);

/** @brief std140 mirror of the G-buffer shaders' `Frame` block. */
struct alignas(16) FrameBlock {
    glm::mat4 view_projection; // offset 0
    float v_rel__m_per_s[3];   // offset 64 (vec3)
    float surface_temp__K;     // offset 76, packs into the vec3's last slot
    float min_cos_delta;       // offset 80
    float edge_on_threshold;   // offset 84
    float padding[2];          // block size is a multiple of 16
};
static_assert(sizeof(FrameBlock) == 96, "FrameBlock must match the std140 layout of the GLSL block");
static_assert(offsetof(FrameBlock, v_rel__m_per_s) == 64 && offsetof(FrameBlock, surface_temp__K) == 76);
static_assert(offsetof(FrameBlock, min_cos_delta) == 80 && offsetof(FrameBlock, edge_on_threshold) == 84);

} // namespace

PixelForceTorqueCalculator::PixelForceTorqueCalculator(IGeometryShadingData& geometry, IGSIModel& gsi_model,
                                                       unsigned int num_pixel, unsigned int num_msaa_samples,
                                                       bool keep_pressure_image, float min_cos_delta,
                                                       FlowRegime flow_regime)
    : m_geometry(geometry), m_gsi_model(gsi_model), m_num_pixel(num_pixel), m_keep_pressure_image(keep_pressure_image),
      m_min_cos_delta(min_cos_delta), m_flow_regime(flow_regime), m_gpu(std::make_unique<GpuState>()) {
    const std::string gsi_glsl = m_gsi_model.glsl_force_per_projected_area();
    if (gsi_glsl.empty()) {
        SPDLOG_ERROR("PixelForceTorqueCalculator: the GSI model has no GPU implementation");
        throw std::invalid_argument("PixelForceTorqueCalculator: the GSI model has no GPU implementation");
    }
    if (num_pixel == 0) {
        SPDLOG_ERROR("PixelForceTorqueCalculator: num_pixel must be positive");
        throw std::invalid_argument("PixelForceTorqueCalculator: num_pixel must be positive");
    }
    if (num_msaa_samples == 0) {
        SPDLOG_ERROR("PixelForceTorqueCalculator: num_msaa_samples must be at least 1 (1 = no anti-aliasing)");
        throw std::invalid_argument(
            "PixelForceTorqueCalculator: num_msaa_samples must be at least 1 (1 = no anti-aliasing)");
    }

    m_gpu->device = gpu::create_device();
    gpu::IDevice& device = *m_gpu->device;

    // The G-buffer has multisampled colour textures and a multisampled depth target,
    // so both limits apply.
    const gpu::Limits limits = device.limits();
    const auto driver_limit = static_cast<unsigned int>(
        std::max<std::uint32_t>(1, std::min(limits.max_color_samples, limits.max_depth_samples)));
    m_num_msaa_samples = std::min(num_msaa_samples, driver_limit);
    if (m_num_msaa_samples < num_msaa_samples) {
        SPDLOG_WARN("Requested {} MSAA samples, the driver allows {}; using {}.", num_msaa_samples, driver_limit,
                    m_num_msaa_samples);
    }

    // Targets: force, torque and, for the pressure image, pressure (see pixel_loads_glsl.h).
    const size_t num_targets = m_keep_pressure_image ? 3 : 2;
    // The memory for num_pixel^2 * samples * targets * 16 B can still be too much even within
    // the driver's limit, so halve the sample count until the G-buffer can be allocated.
    // Allocating is not enough, the driver can still reject the sample count as a render target
    // (incomplete framebuffer), so the final pass is checked too. Same structure as BinaryShader.
    while (!create_render_targets(device, m_gpu->g_buffer_textures, m_gpu->depth_target, m_gpu->resolved_textures,
                                  num_pixel, m_num_msaa_samples, num_targets)) {
        if (m_num_msaa_samples == 1) {
            SPDLOG_ERROR("PixelForceTorqueCalculator: could not allocate the {}x{} G-buffer", num_pixel, num_pixel);
            throw std::runtime_error("PixelForceTorqueCalculator: could not allocate the G-buffer");
        }
        const unsigned int fewer = m_num_msaa_samples / 2;
        SPDLOG_WARN("Could not allocate the {}x{} G-buffer with {} samples; retrying with {}.", num_pixel, num_pixel,
                    m_num_msaa_samples, fewer);
        m_num_msaa_samples = fewer;
    }

    // The model is evaluated once per pixel and triangle, with MSAA at the mean of the covered
    // samples (see g_buffer_fragment_shader).
    // The sample positions of the G-buffer are constant for its lifetime; they go into the
    // shader as a constant array, so they are queried before it is compiled.
    std::string sample_offsets;
    if (m_num_msaa_samples > 1) {
        sample_offsets = pixel_shader_sources::sample_offsets_declaration(device.sample_positions(m_num_msaa_samples));
    }
    // The model's parameters live in a generated uniform block that precedes its source.
    m_gpu->gsi_block = std::make_unique<GsiParameterBlock>(m_gsi_model.glsl_uniforms(AeroConditions{}));

    gpu::GraphicsPipelineDesc pipeline_desc;
    pipeline_desc.vertex_glsl = pixel_shader_sources::g_buffer_vertex_body();
    pipeline_desc.fragment_glsl = pixel_shader_sources::g_buffer_fragment_body(
        m_num_msaa_samples, m_keep_pressure_image, sample_offsets, m_gpu->gsi_block->declaration() + gsi_glsl);
    pipeline_desc.inputs = {{0, 0, gpu::VertexFormat::Float3}, {1, 1, gpu::VertexFormat::Float3}};
    pipeline_desc.topology = gpu::Topology::Triangles;
    // Leeward faces are culled, as in the Binary and CoP shaders. On a two-sided plate
    // the leeward face lies exactly on the windward one; drawn, it could win the depth
    // tie and hide it. Closed or two-sided geometry needs no leeward face to shadow.
    pipeline_desc.cull_back = true;
    pipeline_desc.depth_compare = gpu::CompareOp::Less;
    pipeline_desc.depth_write = true;
    pipeline_desc.color_formats.assign(num_targets, gpu::Format::RGBA32F);
    pipeline_desc.samples = m_num_msaa_samples;
    pipeline_desc.push_constant_bytes = sizeof(PushConstants);
    m_gpu->g_buffer_pipeline = device.create_pipeline(pipeline_desc);

    m_gpu->frame_buffer = device.create_buffer({sizeof(FrameBlock), gpu::BufferUsage::Uniform});
    if (!m_gpu->gsi_block->empty()) {
        m_gpu->gsi_buffer = device.create_buffer({m_gpu->gsi_block->size_bytes(), gpu::BufferUsage::Uniform});
    }

    m_gpu->integrator = std::make_unique<PixelLoadIntegrator>(device, num_pixel, m_keep_pressure_image);

    // Raw geometry: the model matrices are applied on the GPU. Normals are per
    // triangle, so each one is repeated for the triangle's three de-indexed vertices.
    std::span<const float> vertices = m_geometry.get_untransformed_vertices();
    std::span<const float> normals = m_geometry.get_untransformed_normals();
    std::vector<float> vertex_normals(vertices.size());
    for (size_t triangle = 0; triangle < normals.size() / 3; ++triangle) {
        for (size_t corner = 0; corner < 3; ++corner) {
            for (size_t axis = 0; axis < 3; ++axis) {
                vertex_normals[9 * triangle + 3 * corner + axis] = normals[3 * triangle + axis];
            }
        }
    }
    m_gpu->vertex_buffer =
        device.create_buffer({sizeof(float) * vertices.size(), gpu::BufferUsage::Vertex}, std::as_bytes(vertices));
    m_gpu->normal_buffer = device.create_buffer({sizeof(float) * vertex_normals.size(), gpu::BufferUsage::Vertex},
                                                std::as_bytes(std::span<const float>(vertex_normals)));

    SPDLOG_DEBUG("PixelForceTorqueCalculator ready ({} triangles, {}x{} pixels)", m_geometry.get_num_triangles(),
                 num_pixel, num_pixel);
}

PixelForceTorqueCalculator::~PixelForceTorqueCalculator() = default;

int PixelForceTorqueCalculator::calc_aero_torque_force(const glm::vec3& v_rel__m_per_s, float surface_temp__K,
                                                       AeroConditions& aero, glm::vec3& torque__Nm,
                                                       glm::vec3& force__N) {
    torque__Nm = glm::vec3(0.0f);
    force__N = glm::vec3(0.0f);
    m_wetted_area__m2 = 0.0;
    m_projected_area__m2 = 0.0;

    const float rel_speed = glm::length(v_rel__m_per_s);
    if (!std::isfinite(rel_speed)) {
        SPDLOG_ERROR("calc_aero_torque_force called with a non-finite relative velocity ({}, {}, {}); the load is "
                     "undefined, returning NaN and an error code",
                     v_rel__m_per_s.x, v_rel__m_per_s.y, v_rel__m_per_s.z);
        torque__Nm = glm::vec3(std::numeric_limits<float>::quiet_NaN());
        force__N = glm::vec3(std::numeric_limits<float>::quiet_NaN());
        return -1;
    }
    if (rel_speed <= 0.0f) {
        SPDLOG_WARN("calc_aero_torque_force called with zero relative velocity; returning zero force/torque");
        return 0;
    }

    gpu::IDevice& device = *m_gpu->device;

    // Pass 1: G-buffer of the front-most surface along the flow.
    const float bounding_sphere_radius = m_geometry.get_bounding_sphere_radius();
    const FlowCamera camera = make_flow_camera(glm::normalize(v_rel__m_per_s), bounding_sphere_radius);
    const glm::mat4 projection = device.clip_correction() * camera.projection;
    const glm::mat4 view_projection = projection * camera.view;

    // The model is evaluated in this pass, see g_buffer_fragment_shader. The uniform buffers are
    // written before the command list is opened.
    FrameBlock frame{};
    frame.view_projection = view_projection;
    frame.v_rel__m_per_s[0] = v_rel__m_per_s.x;
    frame.v_rel__m_per_s[1] = v_rel__m_per_s.y;
    frame.v_rel__m_per_s[2] = v_rel__m_per_s.z;
    frame.surface_temp__K = surface_temp__K;
    frame.min_cos_delta = m_min_cos_delta;
    frame.edge_on_threshold = edge_on_threshold(rel_speed);
    m_gpu->frame_buffer->upload(std::as_bytes(std::span<const FrameBlock>(&frame, 1)));
    if (m_gpu->gsi_buffer) {
        m_gpu->gsi_buffer->upload(m_gpu->gsi_block->pack(m_gsi_model.glsl_uniforms(aero)));
    }

    gpu::Bindings bindings;
    bindings.uniform_buffers = {{FRAME_BINDING, m_gpu->frame_buffer.get()}};
    if (m_gpu->gsi_buffer) {
        bindings.uniform_buffers.emplace_back(GsiParameterBlock::BINDING, m_gpu->gsi_buffer.get());
    }
    gpu::IBuffer* const vertex_buffers[] = {m_gpu->vertex_buffer.get(), m_gpu->normal_buffer.get()};

    gpu::RenderPassDesc pass;
    for (const auto& texture : m_gpu->g_buffer_textures) {
        pass.color.push_back(texture.get());
    }
    pass.depth = m_gpu->depth_target.get();
    // MSAA: average the samples of each pixel. Uncovered samples hold the clear value 0, so
    // each pixel gets the mean load of its samples and w of target 0 the coverage.
    for (const auto& texture : m_gpu->resolved_textures) {
        pass.resolve.push_back(texture.get());
    }
    pass.clear_color = glm::vec4(0.0f);
    pass.clear_depth = 1.0f;

    std::span<const glm::mat4> model_matrices = m_geometry.get_model_matrices();
    std::span<const unsigned int> num_triangles_per_mesh = m_geometry.get_num_triangles_per_mesh();

    const std::unique_ptr<gpu::ICommandList> commands = device.begin();
    commands->begin_render_pass(pass);
    commands->bind_pipeline(*m_gpu->g_buffer_pipeline);
    commands->bind_vertex_buffers(vertex_buffers);
    commands->bind(bindings);
    unsigned int offset = 0;
    for (size_t i = 0; i < num_triangles_per_mesh.size(); i++) {
        const glm::mat4& model = model_matrices[i];
        // Same normal transform as RotatableMeshGeometry applies on the CPU.
        const glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(model)));
        PushConstants push{};
        push.model = model;
        for (int column = 0; column < 3; ++column) {
            push.normal_matrix[column] = glm::vec4(normal_matrix[column], 0.0f);
        }
        commands->push_constants(std::as_bytes(std::span<const PushConstants>(&push, 1)));
        commands->draw(offset, num_triangles_per_mesh[i] * 3);
        offset += num_triangles_per_mesh[i] * 3;
    }
    commands->end_render_pass();
    device.submit_and_wait(*commands);

    const auto& integrated_textures =
        m_gpu->resolved_textures.empty() ? m_gpu->g_buffer_textures : m_gpu->resolved_textures;
    std::vector<const gpu::ITexture*> integrated;
    integrated.reserve(integrated_textures.size());
    for (const auto& texture : integrated_textures) {
        integrated.push_back(texture.get());
    }

    // Pass 2
    const float pixel_edge__m = 2.0f * bounding_sphere_radius / static_cast<float>(m_num_pixel);
    const float pixel_area__m2 = pixel_edge__m * pixel_edge__m;
    const PixelLoadIntegrator::Sums sums = m_gpu->integrator->integrate(integrated, pixel_area__m2, m_pressure_image);

    glm::dvec3 force_sum__N = sums.force__N;
    glm::dvec3 torque_sum__Nm = sums.torque__Nm;
    m_wetted_area__m2 = sums.wetted_area__m2;
    m_projected_area__m2 = sums.windward_pixels * static_cast<double>(pixel_area__m2);

    // Leeward triangles are invisible to the camera: per triangle on the CPU, unshadowed.
    // Hyperthermal flow: leeward surfaces receive no load, so they are left out.
    if (m_flow_regime.load() == FlowRegime::Hypothermal) {
        std::span<const float> areas = m_geometry.get_areas();
        std::span<const float> normals = m_geometry.get_transformed_normals();
        std::span<const float> centroids = m_geometry.get_transformed_centroids();
        for (unsigned int i = 0; i < m_geometry.get_num_triangles(); i++) {
            const glm::vec3 normal{normals[3 * i], normals[3 * i + 1], normals[3 * i + 2]};
            // is_leeward is false for a NaN dot product, so degenerate triangles, which
            // have no area and would otherwise poison the sum, are skipped too.
            if (!is_leeward(glm::dot(normal, v_rel__m_per_s), rel_speed)) {
                continue;
            }
            const glm::vec3 centroid{centroids[3 * i], centroids[3 * i + 1], centroids[3 * i + 2]};
            glm::vec3 aero_force__N;
            glm::vec3 aero_torque__Nm;
            m_gsi_model.calc_aero_force_and_torque(areas[i], normal, centroid, v_rel__m_per_s, surface_temp__K, aero,
                                                   aero_force__N, aero_torque__Nm);
            force_sum__N += glm::dvec3(aero_force__N);
            torque_sum__Nm += glm::dvec3(aero_torque__Nm);
        }
    }

    force__N = glm::vec3(force_sum__N);
    torque__Nm = glm::vec3(torque_sum__Nm);

    SPDLOG_DEBUG("calc_aero_torque_force done (|F|={}, |T|={}, wetted area={} m^2)", glm::length(force__N),
                 glm::length(torque__Nm), m_wetted_area__m2);
    return 0;
}

} // namespace vat::loads
