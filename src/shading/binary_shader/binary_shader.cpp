#include "binary_shader.h"

#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

// custom abstractions
#include "flow_camera.h"
#include "gl_helpers.h"
#include "glsl_preamble.h"
#include "vertex_buffer.h"
#include "vertex_buffer_layout.h"

// embedded shader headers
#include "binary_shader/shaders/id_shader.h"

namespace vat::shading {

// The gl:: wrappers are this layer's own building blocks; unqualified use keeps
// the OpenGL call sites readable. TU-local, so it never leaks through a header.
using namespace gl;
using gpu::FlowCamera;
using gpu::make_flow_camera;

namespace {

constexpr unsigned int PUSH_BINDING = 15; // matches VAT_PUSH in the GL preamble

/** @brief std140 mirror of the `PushConstants` block in id_shader.h. */
struct alignas(16) PushConstants {
    glm::mat4 mvp;            // offset 0
    std::uint32_t mark;       // offset 64; 0 = depth pass, 1 = mark pass
    std::uint32_t padding[3]; // std140 rounds the block up to a multiple of 16
};
static_assert(sizeof(PushConstants) == 80, "PushConstants must match the std140 layout of the GLSL block");
static_assert(offsetof(PushConstants, mark) == 64);

} // namespace

BinaryShader::BinaryShader(unsigned int num_pixel, unsigned int num_msaa_samples)
    : REQUESTED_MSAA_SAMPLES(std::max(num_msaa_samples, 1u)), NUM_PIXEL(num_pixel) {}

BinaryShader::~BinaryShader() = default;

int BinaryShader::set_vertices(std::span<const float> vertices, std::span<const std::uint32_t> triangle_ids) {
    m_num_triangles = static_cast<unsigned int>(triangle_ids.size() / 3); // 3 vertices per triangle
    if (m_num_triangles > MAX_TRIANGLES) {
        SPDLOG_ERROR("Number of triangles ({}) exceeds the maximum supported ({}).", m_num_triangles, MAX_TRIANGLES);
        return -1;
    }

    // The depth buffer is a renderbuffer, so GL_MAX_SAMPLES is the limit that applies
    // (GL_MAX_DEPTH_TEXTURE_SAMPLES is for textures).
    GLint max_msaa_samples = 1;
    GLCall(glGetIntegerv(GL_MAX_SAMPLES, &max_msaa_samples));
    const auto limit = static_cast<unsigned int>(std::max(1, max_msaa_samples));
    m_num_msaa_samples = std::min(REQUESTED_MSAA_SAMPLES, limit);
    if (m_num_msaa_samples < REQUESTED_MSAA_SAMPLES) {
        SPDLOG_WARN("Requested {} MSAA samples, the driver allows {}; using {}.", REQUESTED_MSAA_SAMPLES, limit,
                    m_num_msaa_samples);
    }

    // Depth only: visibility is marked in the SSBO, so no colour attachment is needed.
    // The sample count within the driver's limit can still be too much memory for
    // num_pixel^2 * samples * 4 bytes, so halve it until the allocation succeeds.
    for (;;) {
        SPDLOG_DEBUG("Binary shading: {}x{} px, {} sample(s), {:.0f} MB depth buffer", NUM_PIXEL, NUM_PIXEL,
                     m_num_msaa_samples,
                     static_cast<double>(NUM_PIXEL) * NUM_PIXEL * m_num_msaa_samples * 4.0 / (1024.0 * 1024.0));
        m_frame_buffer = std::make_unique<FrameBuffer>(NUM_PIXEL, NUM_PIXEL, m_num_msaa_samples);
        m_frame_buffer->unbind();
        if (m_frame_buffer->is_complete()) {
            break;
        }
        m_frame_buffer.reset();
        if (m_num_msaa_samples == 1) {
            SPDLOG_ERROR("Could not create the {}x{} depth buffer.", NUM_PIXEL, NUM_PIXEL);
            return -1;
        }
        const unsigned int fewer = m_num_msaa_samples / 2;
        SPDLOG_WARN("Could not allocate the {}x{} depth buffer with {} samples; retrying with {}.", NUM_PIXEL,
                    NUM_PIXEL, m_num_msaa_samples, fewer);
        m_num_msaa_samples = fewer;
    }

    // Fixed for this pipeline's own context, so set once rather than every frame.
    GLCall(glEnable(GL_MULTISAMPLE)); // no effect on a single-sample framebuffer
    GLCall(glEnable(GL_DEPTH_TEST));
    GLCall(glEnable(GL_CULL_FACE));
    GLCall(glCullFace(GL_BACK));
    GLCall(glFrontFace(GL_CCW)); // counter-clockwise is front-facing

    m_visibility = std::make_unique<VisibilityReducer>(m_num_triangles);

    m_shader = std::make_unique<Shader>(with_glsl_preamble(binary_glsl::vertex_shader),
                                        with_glsl_preamble(binary_glsl::fragment_shader));
    m_shader->unbind();
    m_push_buffer = std::make_unique<UniformBuffer>(sizeof(PushConstants));

    m_vao = std::make_unique<VertexArray>();
    VertexBufferLayout layout_vertices;
    layout_vertices.push<float>(3); // vec3 position
    VertexBuffer vb(vertices.data(), static_cast<unsigned int>(sizeof(float) * vertices.size()));
    m_vao->add_buffer(vb, layout_vertices);

    VertexBufferLayout layout_ids;
    layout_ids.push<unsigned int>(1); // triangle ID
    VertexBuffer vb_ids(triangle_ids.data(), static_cast<unsigned int>(sizeof(std::uint32_t) * triangle_ids.size()));
    m_vao->add_buffer(vb_ids, layout_ids);
    return 0;
}

void BinaryShader::draw_meshes(const glm::mat4& view_projection, std::span<const unsigned int> num_triangles_per_mesh,
                               std::span<const glm::mat4> model_matrices, std::uint32_t mark) {
    unsigned int offset = 0;
    for (size_t i = 0; i < num_triangles_per_mesh.size(); ++i) {
        PushConstants push{};
        push.mvp = view_projection * model_matrices[i];
        push.mark = mark;
        m_push_buffer->upload_value(push);
        GLCall(glDrawArrays(GL_TRIANGLES, static_cast<GLint>(offset),
                            static_cast<GLsizei>(num_triangles_per_mesh[i] * 3)));
        offset += num_triangles_per_mesh[i] * 3;
    }
}

std::vector<float> BinaryShader::shade_geometry(glm::vec3 v_rel_hat, float bounding_sphere_radius,
                                                std::span<const unsigned int> num_triangles_per_mesh,
                                                std::span<const glm::mat4> model_matrices) {
    if (!m_frame_buffer || !m_shader || !m_push_buffer || !m_vao || !m_visibility) {
        throw std::logic_error("BinaryShader::shade_geometry called before a successful set_vertices");
    }
    const FlowCamera camera = make_flow_camera(v_rel_hat, bounding_sphere_radius);
    const glm::mat4 view_projection = camera.projection * camera.view;

    // Puts the depth state back on every exit path, including an exception from a draw.
    struct DepthStateGuard {
        ~DepthStateGuard() {
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_LESS);
        }
    } depth_state_guard;

    m_frame_buffer->bind();
    // The default viewport is the hidden window's size, which the OS may clamp to
    // the screen; without this, num_pixel above the screen size is silently lost.
    GLCall(glViewport(0, 0, static_cast<GLsizei>(NUM_PIXEL), static_cast<GLsizei>(NUM_PIXEL)));
    m_frame_buffer->clear_depth();
    m_visibility->begin(0);

    m_shader->bind();
    m_vao->bind();
    m_push_buffer->bind_base(PUSH_BINDING);

    // Pass 1: depth only. The SSBO stays untouched, because a triangle drawn before its
    // occluder would otherwise be marked.
    GLCall(glDepthFunc(GL_LESS));
    GLCall(glDepthMask(GL_TRUE));
    draw_meshes(view_projection, num_triangles_per_mesh, model_matrices, 0u);

    // Pass 2: every fragment that matches the final depth of at least one sample marks
    // its triangle. Invariant positions give bit-identical depths, so no bias is needed.
    GLCall(glDepthFunc(GL_LEQUAL));
    GLCall(glDepthMask(GL_FALSE));
    draw_meshes(view_projection, num_triangles_per_mesh, model_matrices, 1u);

    m_vao->unbind();
    m_shader->unbind();
    m_frame_buffer->unbind();

    return m_visibility->read_back();
}

} // namespace vat::shading
