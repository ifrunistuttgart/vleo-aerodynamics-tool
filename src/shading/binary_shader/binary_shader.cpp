#include "binary_shader.h"

#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

// custom abstractions
#include "flow_camera.h"
#include "triangle_layout.h"

// embedded shader headers
#include "binary_shader/shaders/id_shader.h"

namespace vat::shading {

using gpu::FlowCamera;
using gpu::make_flow_camera;

namespace {

constexpr unsigned int VISIBILITY_BINDING = 0; // `VisibilityBuffer` block of the fragment shader

/** @brief std140 mirror of the `PushConstants` block in id_shader.h. */
struct alignas(16) PushConstants {
    glm::mat4 mvp;            // offset 0
    std::uint32_t mark;       // offset 64; 0 = depth pass, 1 = mark pass
    std::uint32_t padding[3]; // std140 rounds the block up to a multiple of 16
};
static_assert(sizeof(PushConstants) == 80, "PushConstants must match the std140 layout of the GLSL block");
static_assert(offsetof(PushConstants, mark) == 64);

/** @brief Pass pipeline: the same shaders and inputs, only the depth test differs. */
gpu::GraphicsPipelineDesc make_pipeline_desc(unsigned int samples, gpu::CompareOp compare, bool depth_write) {
    gpu::GraphicsPipelineDesc desc;
    desc.vertex_glsl = binary_glsl::vertex_shader;
    desc.fragment_glsl = binary_glsl::fragment_shader;
    desc.inputs = {{0, 0, gpu::VertexFormat::Float3}, {1, 1, gpu::VertexFormat::UInt1}};
    desc.topology = gpu::Topology::Triangles;
    desc.cull_back = true; // counter-clockwise is front-facing
    desc.depth_compare = compare;
    desc.depth_write = depth_write;
    desc.samples = samples;
    desc.push_constant_bytes = sizeof(PushConstants);
    return desc;
}

} // namespace

BinaryShader::BinaryShader(gpu::IDevice& device, unsigned int num_pixel, unsigned int num_msaa_samples)
    : m_device(device), REQUESTED_MSAA_SAMPLES(std::max(num_msaa_samples, 1u)), NUM_PIXEL(num_pixel) {}

BinaryShader::~BinaryShader() = default;

int BinaryShader::set_vertices(std::span<const float> vertices, std::span<const std::uint32_t> triangle_ids) {
    m_num_triangles = static_cast<unsigned int>(triangle_ids.size() / k_vertices_per_triangle);
    if (m_num_triangles > MAX_TRIANGLES) {
        SPDLOG_ERROR("Number of triangles ({}) exceeds the maximum supported ({}).", m_num_triangles, MAX_TRIANGLES);
        return -1;
    }

    const unsigned int limit = std::max(1u, m_device.limits().max_depth_samples);
    m_num_msaa_samples = std::min(REQUESTED_MSAA_SAMPLES, limit);
    if (m_num_msaa_samples < REQUESTED_MSAA_SAMPLES) {
        SPDLOG_WARN("Requested {} MSAA samples, the driver allows {}; using {}.", REQUESTED_MSAA_SAMPLES, limit,
                    m_num_msaa_samples);
    }

    // Depth only: visibility is marked in the SSBO, so no colour attachment is needed.
    // The sample count within the driver's limit can still be too much memory for
    // num_pixel^2 * samples * 4 bytes, or the framebuffer can be incomplete, so halve it until the
    // allocation succeeds and the target can be rendered into.
    for (;;) {
        SPDLOG_DEBUG("Binary shading: {}x{} px, {} sample(s), {:.0f} MB depth buffer", NUM_PIXEL, NUM_PIXEL,
                     m_num_msaa_samples,
                     static_cast<double>(NUM_PIXEL) * NUM_PIXEL * m_num_msaa_samples * 4.0 / (1024.0 * 1024.0));
        try {
            gpu::TextureDesc depth_desc{};
            depth_desc.width = NUM_PIXEL;
            depth_desc.height = NUM_PIXEL;
            depth_desc.format = gpu::Format::Depth;
            depth_desc.samples = m_num_msaa_samples;
            depth_desc.usage = gpu::DepthTarget;
            m_depth_target = m_device.create_texture(depth_desc);
            // Allocation is not enough: the driver can still reject this sample count as a target.
            gpu::RenderPassDesc pass;
            pass.depth = m_depth_target.get();
            m_device.check_render_targets(pass);
            break;
        } catch (const gpu::OutOfMemory&) {
            m_depth_target.reset();
        }
        if (m_num_msaa_samples == 1) {
            SPDLOG_ERROR("Could not create the {}x{} depth buffer.", NUM_PIXEL, NUM_PIXEL);
            return -1;
        }
        const unsigned int fewer = m_num_msaa_samples / 2;
        SPDLOG_WARN("Could not allocate the {}x{} depth buffer with {} samples; retrying with {}.", NUM_PIXEL,
                    NUM_PIXEL, m_num_msaa_samples, fewer);
        m_num_msaa_samples = fewer;
    }

    m_visibility = std::make_unique<VisibilityReducer>(m_device, m_num_triangles);

    // Both passes share the vertex shader source, so their gl_Position is bit-identical (`invariant`).
    m_depth_pipeline = m_device.create_pipeline(make_pipeline_desc(m_num_msaa_samples, gpu::CompareOp::Less, true));
    m_mark_pipeline =
        m_device.create_pipeline(make_pipeline_desc(m_num_msaa_samples, gpu::CompareOp::LessEqual, false));

    m_vertex_buffer =
        m_device.create_buffer({sizeof(float) * vertices.size(), gpu::BufferUsage::Vertex}, std::as_bytes(vertices));
    m_id_buffer = m_device.create_buffer({sizeof(std::uint32_t) * triangle_ids.size(), gpu::BufferUsage::Vertex},
                                         std::as_bytes(triangle_ids));
    return 0;
}

void BinaryShader::draw_meshes(gpu::ICommandList& commands, const glm::mat4& view_projection,
                               std::span<const unsigned int> num_triangles_per_mesh,
                               std::span<const glm::mat4> model_matrices, std::uint32_t mark) {
    unsigned int offset = 0;
    for (size_t i = 0; i < num_triangles_per_mesh.size(); ++i) {
        PushConstants push{};
        push.mvp = view_projection * model_matrices[i];
        push.mark = mark;
        commands.push_constants(std::as_bytes(std::span<const PushConstants>(&push, 1)));
        const auto num_vertices = static_cast<unsigned int>(num_triangles_per_mesh[i] * k_vertices_per_triangle);
        commands.draw(offset, num_vertices);
        offset += num_vertices;
    }
}

std::vector<float> BinaryShader::shade_geometry(glm::vec3 v_rel_hat, float bounding_sphere_radius,
                                                std::span<const unsigned int> num_triangles_per_mesh,
                                                std::span<const glm::mat4> model_matrices) {
    if (!m_depth_target || !m_depth_pipeline || !m_mark_pipeline || !m_vertex_buffer || !m_id_buffer || !m_visibility) {
        throw std::logic_error("BinaryShader::shade_geometry called before a successful set_vertices");
    }
    const FlowCamera camera = make_flow_camera(v_rel_hat, bounding_sphere_radius);
    const glm::mat4 projection = m_device.clip_correction() * camera.projection;
    const glm::mat4 view_projection = projection * camera.view;

    gpu::Bindings bindings;
    bindings.storage_buffers = {{VISIBILITY_BINDING, &m_visibility->buffer()}};
    gpu::IBuffer* const vertex_buffers[] = {m_vertex_buffer.get(), m_id_buffer.get()};

    const std::unique_ptr<gpu::ICommandList> commands = m_device.begin();
    m_visibility->clear(*commands);

    gpu::RenderPassDesc pass;
    pass.depth = m_depth_target.get();
    pass.clear_depth = 1.0f;
    commands->begin_render_pass(pass);

    // Pass 1: depth only. The SSBO stays untouched, because a triangle drawn before its
    // occluder would otherwise be marked.
    commands->bind_pipeline(*m_depth_pipeline);
    commands->bind_vertex_buffers(vertex_buffers);
    commands->bind(bindings);
    draw_meshes(*commands, view_projection, num_triangles_per_mesh, model_matrices, 0u);

    // Pass 2: every fragment that matches the final depth of at least one sample marks
    // its triangle. Invariant positions give bit-identical depths, so no bias is needed.
    commands->bind_pipeline(*m_mark_pipeline);
    commands->bind_vertex_buffers(vertex_buffers);
    commands->bind(bindings);
    draw_meshes(*commands, view_projection, num_triangles_per_mesh, model_matrices, 1u);

    commands->end_render_pass();
    m_device.submit_and_wait(*commands);

    return m_visibility->read_back();
}

} // namespace vat::shading
