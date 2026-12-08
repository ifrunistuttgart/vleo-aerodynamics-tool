#pragma once
/**
 * @file gl_device_internal.h
 * @brief Implementation classes of GlDevice, shared by the .cpp files of this module only.
 *
 * Not a public header: use gl_device.h. Nothing outside src/gl may include this file.
 */
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "gl_device.h"
#include "gl_helpers.h"
#include "glfw_opengl_context.h"
#include "texture_2d.h"

namespace vat::gl::detail {

static_assert(gpu::k_push_constant_binding == 15, "VAT_PUSH in the GL preamble uses binding 15");
/** @brief Size of the push-constant uniform block. */
inline constexpr size_t k_max_push_bytes = 128;

/** @brief Downcasts an interface object to its GL type; throws std::invalid_argument if it came from elsewhere. */
template <class T, class I>
std::conditional_t<std::is_const_v<I>, const T, T>& checked_cast(I& object, const char* what) {
    using Result = std::conditional_t<std::is_const_v<I>, const T, T>;
    Result* result = dynamic_cast<Result*>(&object);
    if (result == nullptr) {
        throw std::invalid_argument(std::string("GlDevice: ") + what + " was not created by a GlDevice");
    }
    return *result;
}

} // namespace vat::gl::detail

namespace vat::gl {

/** @brief Context, push block and framebuffer cache shared by one device and its objects. */
struct GlDevice::State {
    using FboKey = std::pair<int, std::vector<uint64_t>>;
    static constexpr int k_pass_fbo = 0;
    static constexpr int k_resolve_fbo = 1;

    GlfwOpenGLContext context{64, 64, "GL device", false};
    GLuint push_buffer = 0;
    std::map<FboKey, GLuint> fbo_cache;
    int open_lists = 0;                     // command lists begun and neither submitted nor destroyed
    GLFWwindow* previous_context = nullptr; // current before the first open list; valid while open_lists > 0
    std::map<uint32_t, std::vector<glm::vec2>> sample_position_cache;

    State();

    /** @brief Throws std::logic_error if a command list is open; `what` names the operation. */
    void require_no_open_list(const char* what) const;
    /** @brief Opens a list: the first one remembers the current context; makes this context current. */
    void enter_list();
    /** @brief Closes a list: the last one restores the context remembered by the first. */
    void leave_list();
    /** @brief Deletes the cached framebuffers and the push block; the context must be current. */
    void release();
    /** @brief Deletes every cached framebuffer that uses the texture; the context must be current. */
    void evict(uint64_t serial);
};

} // namespace vat::gl

namespace vat::gl::detail {

using State = GlDevice::State;

class GlBuffer final : public gpu::IBuffer {
public:
    GlBuffer(State& state, const gpu::BufferDesc& desc, std::span<const std::byte> init);
    ~GlBuffer() override;

    size_t size() const override { return m_size; }
    void upload(std::span<const std::byte> data, size_t offset = 0) override;

    GLuint id() const { return m_id; }

private:
    State& m_state;
    size_t m_size;
    GLuint m_id = 0;
};

class GlTexture final : public gpu::ITexture {
public:
    GlTexture(State& state, const gpu::TextureDesc& desc, uint32_t max_texture_size);
    ~GlTexture() override;

    const gpu::TextureDesc& desc() const override { return m_desc; }

    uint64_t serial() const { return m_serial; }
    /** @brief The colour texture; null for a depth target. */
    Texture2D* color() const { return m_color.get(); }
    GLuint depth_renderbuffer() const { return m_depth_renderbuffer; }

private:
    State& m_state;
    gpu::TextureDesc m_desc;
    uint64_t m_serial;
    std::unique_ptr<Texture2D> m_color;
    GLuint m_depth_renderbuffer = 0;
};

class GlGraphicsPipeline final : public gpu::IGraphicsPipeline {
public:
    GlGraphicsPipeline(State& state, const gpu::GraphicsPipelineDesc& desc);
    ~GlGraphicsPipeline() override;

    const gpu::GraphicsPipelineDesc& desc() const { return m_desc; }
    GLuint program() const { return m_program; }
    GLuint vao() const { return m_vao; }

private:
    State& m_state;
    gpu::GraphicsPipelineDesc m_desc;
    GLuint m_program = 0;
    GLuint m_vao = 0;
};

class GlComputePipeline final : public gpu::IComputePipeline {
public:
    GlComputePipeline(State& state, const gpu::ComputePipelineDesc& desc);
    ~GlComputePipeline() override;

    GLuint program() const { return m_program; }

private:
    State& m_state;
    GLuint m_program = 0;
};

/** @brief Textures of one render pass, cast to their GL type. */
struct PassTargets {
    std::vector<GlTexture*> colors;
    std::vector<GlTexture*> resolves;
    GlTexture* depth = nullptr;

    /** @brief The texture whose size and sample count every target must match. */
    const gpu::TextureDesc& reference() const { return colors.empty() ? depth->desc() : colors.front()->desc(); }
};

/**
 * @brief Validates a render-pass description and casts its targets.
 * @throws std::invalid_argument for an inconsistent description.
 */
PassTargets prepare_pass(const gpu::RenderPassDesc& pass);
/**
 * @brief The cached framebuffer of the pass's colour and depth targets; a context must be current.
 * @throws gpu::OutOfMemory if the framebuffer is incomplete.
 */
GLuint pass_framebuffer(State& state, const PassTargets& targets);
/**
 * @brief The cached framebuffer holding the resolve targets; a context must be current.
 * @throws gpu::OutOfMemory if the framebuffer is incomplete.
 */
GLuint resolve_framebuffer(State& state, const std::vector<GlTexture*>& resolves);

class GlCommandList final : public gpu::ICommandList {
public:
    explicit GlCommandList(State& state);
    ~GlCommandList() override;

    /** @brief Marks the list as submitted; harmless if already closed. */
    void close();

    void begin_render_pass(const gpu::RenderPassDesc& pass) override;
    void bind_pipeline(gpu::IGraphicsPipeline& pipeline) override;
    void bind_vertex_buffers(std::span<gpu::IBuffer* const> buffers) override;
    void bind(const gpu::Bindings& bindings) override;
    void push_constants(std::span<const std::byte> bytes) override;
    void draw(uint32_t first_vertex, uint32_t vertex_count) override;
    void end_render_pass() override;
    void clear_buffer(gpu::IBuffer& buffer, uint32_t value = 0) override;
    void dispatch(gpu::IComputePipeline& pipeline, const gpu::Bindings& bindings, std::span<const std::byte> push,
                  uint32_t x, uint32_t y = 1, uint32_t z = 1) override;

private:
    /** @brief Throws if the list is closed; makes the device context current if a caller switched away. */
    void ensure_current() const;

    void resolve();

    State& m_state;
    bool m_open = true;
    bool m_in_pass = false;
    std::vector<GlTexture*> m_colors;
    std::vector<GlTexture*> m_resolves;
    GLuint m_pass_framebuffer = 0;
    GlGraphicsPipeline* m_pipeline = nullptr;
};

} // namespace vat::gl::detail
