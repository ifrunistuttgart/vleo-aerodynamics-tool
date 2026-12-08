#include "cop_shader.h"
#define FMT_UNICODE 0 // avoid error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <glm/glm.hpp>

// custom abstractions
#include "flow_camera.h"
#include "leeward_classification.h"
#include "triangle_layout.h"

// embedded shader headers
#include "cop_shader/shaders/id_shader.h"

namespace vat::shading {

using gpu::FlowCamera;
using gpu::make_flow_camera;

namespace {

constexpr unsigned int VISIBILITY_BINDING = 0; // `VisibilityBuffer` block of the point fragment shader
constexpr unsigned int FRAME_BINDING = 1;      // `Frame` block of the point shader

/** @brief std140 mirror of the depth pass's `PushConstants` block. */
struct alignas(16) TrianglePushConstants {
    glm::mat4 mvp;
};
static_assert(sizeof(TrianglePushConstants) == 64, "must match the std140 layout of the GLSL block");

/** @brief std140 mirror of the point pass's `PushConstants` block; a mat3 is three vec4 columns. */
struct alignas(16) PointPushConstants {
    glm::mat4 mvp;              // offset 0
    glm::vec4 normal_matrix[3]; // offset 64; columns, w unused
};
static_assert(sizeof(PointPushConstants) == 112, "must match the std140 layout of the GLSL block");

/** @brief std140 mirror of the point pass's `Frame` block. */
struct alignas(16) FrameBlock {
    float v_rel_hat[3];      // offset 0 (vec3)
    float normal_offset;     // offset 12, packs into the vec3's last slot
    float edge_on_threshold; // offset 16
    float padding[3];        // block size is a multiple of 16
};
static_assert(sizeof(FrameBlock) == 32, "must match the std140 layout of the GLSL block");
static_assert(offsetof(FrameBlock, normal_offset) == 12 && offsetof(FrameBlock, edge_on_threshold) == 16);

/** @brief One centroid per triangle: position, unit normal and triangle ID. */
struct CentroidData {
    std::vector<float> positions;            // 3 floats per triangle
    std::vector<float> normals;              // 3 floats per triangle
    std::vector<std::uint32_t> triangle_ids; // 1 per triangle
};

/**
 * @brief Centroids and unit normals (counter-clockwise winding) of the triangles, and their IDs.
 * @param vertices De-indexed positions, k_floats_per_triangle per triangle.
 * @param vertex_triangle_ids One ID per vertex, repeated k_vertices_per_triangle times per triangle.
 */
CentroidData compute_centroid_data(std::span<const float> vertices, std::span<const std::uint32_t> vertex_triangle_ids,
                                   unsigned int num_triangles) {
    CentroidData data;
    data.positions.assign(num_triangles * k_floats_per_vertex, 0.0f);
    data.normals.assign(num_triangles * k_floats_per_vertex, 0.0f);
    data.triangle_ids.assign(num_triangles, 0);
    for (unsigned int i = 0; i < num_triangles; i++) {
        const float* tri = vertices.data() + i * k_floats_per_triangle;
        const glm::vec3 v0(tri[0], tri[1], tri[2]);
        const glm::vec3 v1(tri[3], tri[4], tri[5]);
        const glm::vec3 v2(tri[6], tri[7], tri[8]);
        float* position = &data.positions[i * k_floats_per_vertex];
        position[0] = (tri[0] + tri[3] + tri[6]) / 3.0f;
        position[1] = (tri[1] + tri[4] + tri[7]) / 3.0f;
        position[2] = (tri[2] + tri[5] + tri[8]) / 3.0f;
        const glm::vec3 normal = glm::normalize(glm::cross(v1 - v0, v2 - v0));
        data.normals[i * k_floats_per_vertex] = normal.x;
        data.normals[i * k_floats_per_vertex + 1] = normal.y;
        data.normals[i * k_floats_per_vertex + 2] = normal.z;
        data.triangle_ids[i] = vertex_triangle_ids[i * k_vertices_per_triangle];
    }
    return data;
}

template <class T> std::span<const std::byte> bytes_of(const T& value) {
    return std::as_bytes(std::span<const T>(&value, 1));
}

} // namespace

CoPShader::CoPShader(gpu::IDevice& device, unsigned int num_pixel) : m_device(device), NUM_PIXEL(num_pixel) {}

CoPShader::~CoPShader() = default;

void CoPShader::create_pipelines() {
    gpu::GraphicsPipelineDesc triangle_desc;
    triangle_desc.vertex_glsl = cop_glsl::triangle_vertex_shader;
    triangle_desc.fragment_glsl = cop_glsl::triangle_fragment_shader;
    triangle_desc.inputs = {{0, 0, gpu::VertexFormat::Float3}};
    triangle_desc.topology = gpu::Topology::Triangles;
    triangle_desc.cull_back = true; // counter-clockwise is front-facing
    triangle_desc.depth_compare = gpu::CompareOp::Less;
    triangle_desc.depth_write = true;
    triangle_desc.push_constant_bytes = sizeof(TrianglePushConstants);
    m_triangle_pipeline = m_device.create_pipeline(triangle_desc);

    gpu::GraphicsPipelineDesc point_desc;
    point_desc.vertex_glsl = cop_glsl::point_vertex_shader;
    point_desc.fragment_glsl = cop_glsl::point_fragment_shader;
    point_desc.inputs = {
        {0, 0, gpu::VertexFormat::Float3}, {1, 1, gpu::VertexFormat::UInt1}, {2, 2, gpu::VertexFormat::Float3}};
    point_desc.topology = gpu::Topology::Points;
    point_desc.cull_back = true;
    point_desc.depth_compare = gpu::CompareOp::LessEqual;
    point_desc.depth_write = false;
    point_desc.push_constant_bytes = sizeof(PointPushConstants);
    m_point_pipeline = m_device.create_pipeline(point_desc);
}

int CoPShader::set_vertices(std::span<const float> vertices, std::span<const std::uint32_t> triangle_ids) {
    m_num_triangles = static_cast<unsigned int>(triangle_ids.size() / k_vertices_per_triangle);
    if (m_num_triangles > MAX_TRIANGLES) {
        SPDLOG_ERROR("Number of triangles ({}) exceeds the maximum supported ({}).", m_num_triangles, MAX_TRIANGLES);
        return -1;
    }

    // Depth only: visibility is marked in the SSBO, so no colour attachment is needed.
    SPDLOG_DEBUG("CoP shading: {}x{} px depth buffer", NUM_PIXEL, NUM_PIXEL);
    try {
        gpu::TextureDesc depth_desc{};
        depth_desc.width = NUM_PIXEL;
        depth_desc.height = NUM_PIXEL;
        depth_desc.format = gpu::Format::Depth;
        depth_desc.samples = 1;
        depth_desc.usage = gpu::DepthTarget;
        m_depth_target = m_device.create_texture(depth_desc);
    } catch (const gpu::OutOfMemory&) {
        SPDLOG_ERROR("Could not create the {}x{} depth buffer.", NUM_PIXEL, NUM_PIXEL);
        m_depth_target.reset();
        return -1;
    }

    m_visibility = std::make_unique<VisibilityReducer>(m_device, m_num_triangles);

    create_pipelines();

    m_frame_ubo = m_device.create_buffer({sizeof(FrameBlock), gpu::BufferUsage::Uniform});

    // Triangles: positions only
    m_vertex_buffer =
        m_device.create_buffer({sizeof(float) * vertices.size(), gpu::BufferUsage::Vertex}, std::as_bytes(vertices));

    const CentroidData centroids = compute_centroid_data(vertices, triangle_ids, m_num_triangles);
    m_cop_buffer = m_device.create_buffer({sizeof(float) * centroids.positions.size(), gpu::BufferUsage::Vertex},
                                          std::as_bytes(std::span<const float>(centroids.positions)));
    m_cop_id_buffer =
        m_device.create_buffer({sizeof(std::uint32_t) * centroids.triangle_ids.size(), gpu::BufferUsage::Vertex},
                               std::as_bytes(std::span<const std::uint32_t>(centroids.triangle_ids)));
    m_cop_normal_buffer = m_device.create_buffer({sizeof(float) * centroids.normals.size(), gpu::BufferUsage::Vertex},
                                                 std::as_bytes(std::span<const float>(centroids.normals)));

    return 0;
}

std::vector<float> CoPShader::shade_geometry(glm::vec3 v_rel_hat, float bounding_sphere_radius,
                                             std::span<const unsigned int> num_triangles_per_mesh,
                                             std::span<const glm::mat4> model_matrices) {
    if (!m_depth_target || !m_triangle_pipeline || !m_point_pipeline || !m_frame_ubo || !m_vertex_buffer ||
        !m_cop_buffer || !m_cop_id_buffer || !m_cop_normal_buffer || !m_visibility) {
        throw std::logic_error("CoPShader::shade_geometry called before a successful set_vertices");
    }
    const FlowCamera camera = make_flow_camera(v_rel_hat, bounding_sphere_radius);
    const glm::mat4 ortho_proj = m_device.clip_correction() * camera.projection;
    const glm::mat4& view = camera.view;

    // Uploaded before the command list opens: a buffer must not change while a list is open.
    FrameBlock frame{};
    frame.v_rel_hat[0] = v_rel_hat.x;
    frame.v_rel_hat[1] = v_rel_hat.y;
    frame.v_rel_hat[2] = v_rel_hat.z;
    frame.normal_offset = NORMAL_OFFSET;
    frame.edge_on_threshold = edge_on_threshold(glm::length(v_rel_hat));
    m_frame_ubo->upload(bytes_of(frame));

    const std::unique_ptr<gpu::ICommandList> commands = m_device.begin();
    m_visibility->clear(*commands);

    gpu::RenderPassDesc pass;
    pass.depth = m_depth_target.get();
    pass.clear_depth = 1.0f;
    commands->begin_render_pass(pass);

    // Pass 1: depth of the triangles only. The SSBO stays untouched, because a centroid
    // drawn before its occluder would otherwise be marked.
    commands->bind_pipeline(*m_triangle_pipeline);
    gpu::IBuffer* const triangle_buffers[] = {m_vertex_buffer.get()};
    commands->bind_vertex_buffers(triangle_buffers);
    unsigned int triangle_offset = 0;
    for (size_t i = 0; i < num_triangles_per_mesh.size(); i++) {
        glm::mat4 model = model_matrices[i];
        glm::mat4 u_MVP = ortho_proj * view * model;
        TrianglePushConstants push{};
        push.mvp = u_MVP;
        commands->push_constants(bytes_of(push));
        const auto num_vertices = static_cast<unsigned int>(num_triangles_per_mesh[i] * k_vertices_per_triangle);
        commands->draw(triangle_offset, num_vertices);
        triangle_offset += num_vertices;
    }

    // Pass 2: every centroid that matches or beats the final depth marks its triangle.
    commands->bind_pipeline(*m_point_pipeline);
    gpu::Bindings bindings;
    bindings.uniform_buffers = {{FRAME_BINDING, m_frame_ubo.get()}};
    bindings.storage_buffers = {{VISIBILITY_BINDING, &m_visibility->buffer()}};
    commands->bind(bindings);
    gpu::IBuffer* const cop_buffers[] = {m_cop_buffer.get(), m_cop_id_buffer.get(), m_cop_normal_buffer.get()};
    commands->bind_vertex_buffers(cop_buffers);
    unsigned int cop_offset = 0;
    for (size_t i = 0; i < num_triangles_per_mesh.size(); i++) {
        glm::mat4 model = model_matrices[i];
        glm::mat4 u_MVP = ortho_proj * view * model;
        // Same normal transform as RotatableMeshGeometry applies on the CPU.
        const glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(model)));
        PointPushConstants push{};
        push.mvp = u_MVP;
        for (int column = 0; column < 3; ++column) {
            push.normal_matrix[column] = glm::vec4(normal_matrix[column], 0.0f);
        }
        commands->push_constants(bytes_of(push));
        commands->draw(cop_offset, num_triangles_per_mesh[i]);
        cop_offset += num_triangles_per_mesh[i];
    }

    commands->end_render_pass();
    m_device.submit_and_wait(*commands);

    return m_visibility->read_back();
}

} // namespace vat::shading
