#include "gl_device_internal.h"

namespace vat::gl::detail {

namespace {

GLenum to_gl_depth_func(gpu::CompareOp op) { return op == gpu::CompareOp::Less ? GL_LESS : GL_LEQUAL; }

GLenum to_gl_topology(gpu::Topology topology) { return topology == gpu::Topology::Points ? GL_POINTS : GL_TRIANGLES; }

/** @brief Throws std::invalid_argument("invalid render pass: " + message) unless `condition` holds. */
void require_pass(bool condition, const char* message) {
    if (!condition) {
        throw std::invalid_argument(std::string("GlDevice: invalid render pass: ") + message);
    }
}

void check_no_push_binding(uint32_t binding) {
    if (binding == gpu::k_push_constant_binding) {
        throw std::invalid_argument("GlDevice: binding " + std::to_string(gpu::k_push_constant_binding) +
                                    " is reserved for the push-constant block");
    }
}

void bind_resources(const gpu::Bindings& bindings) {
    for (const auto& entry : bindings.uniform_buffers) {
        check_no_push_binding(entry.first);
    }
    for (const auto& entry : bindings.storage_buffers) {
        check_no_push_binding(entry.first);
    }
    for (const auto& entry : bindings.sampled_textures) {
        check_no_push_binding(entry.first);
    }
    for (const auto& entry : bindings.storage_images) {
        check_no_push_binding(entry.first);
    }
    for (const auto& [binding, buffer] : bindings.uniform_buffers) {
        GLCall(glBindBufferBase(GL_UNIFORM_BUFFER, binding, checked_cast<GlBuffer>(*buffer, "buffer").id()));
    }
    for (const auto& [binding, buffer] : bindings.storage_buffers) {
        GLCall(glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, checked_cast<GlBuffer>(*buffer, "buffer").id()));
    }
    for (const auto& [binding, texture] : bindings.sampled_textures) {
        const Texture2D* color = checked_cast<GlTexture>(*texture, "texture").color();
        if (color == nullptr) {
            throw std::invalid_argument("GlDevice::bind: a depth target cannot be sampled");
        }
        color->bind(binding);
    }
    for (const auto& [binding, texture] : bindings.storage_images) {
        const Texture2D* color = checked_cast<GlTexture>(*texture, "texture").color();
        if (color == nullptr || color->is_multisample()) {
            throw std::invalid_argument("GlDevice::bind: a storage image must be a single-sample colour texture");
        }
        color->bind_as_image(binding, GL_READ_WRITE);
    }
}

void upload_push(State& state, std::span<const std::byte> bytes) {
    if (bytes.size() > k_max_push_bytes) {
        throw std::invalid_argument("GlDevice: push constants are limited to 128 bytes");
    }
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, state.push_buffer));
    if (!bytes.empty()) {
        GLCall(glBufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(bytes.size()), bytes.data()));
    }
    GLCall(glBindBufferBase(GL_UNIFORM_BUFFER, gpu::k_push_constant_binding, state.push_buffer));
}

} // namespace

GlCommandList::GlCommandList(State& state) : m_state(state) { m_state.enter_list(); }

GlCommandList::~GlCommandList() { close(); }

void GlCommandList::close() {
    if (m_open) {
        m_open = false;
        m_state.leave_list();
    }
}

void GlCommandList::ensure_current() const {
    if (!m_open) {
        throw std::logic_error("GlCommandList: the list was already submitted");
    }
    if (glfwGetCurrentContext() != m_state.context.window()) {
        m_state.context.make_current();
    }
}

static PassTargets cast_targets(const gpu::RenderPassDesc& pass) {
    PassTargets targets;
    targets.colors.reserve(pass.color.size());
    for (gpu::ITexture* texture : pass.color) {
        require_pass(texture != nullptr, "null colour target");
        targets.colors.push_back(&checked_cast<GlTexture>(*texture, "texture"));
    }
    if (pass.depth != nullptr) {
        targets.depth = &checked_cast<GlTexture>(*pass.depth, "texture");
    }
    targets.resolves.reserve(pass.resolve.size());
    for (gpu::ITexture* texture : pass.resolve) {
        require_pass(texture != nullptr, "null resolve target");
        targets.resolves.push_back(&checked_cast<GlTexture>(*texture, "texture"));
    }
    return targets;
}

static void validate_pass_targets(const PassTargets& targets) {
    const gpu::TextureDesc& reference = targets.reference();
    for (const GlTexture* color : targets.colors) {
        require_pass(color->color() != nullptr && color->desc().width == reference.width &&
                         color->desc().height == reference.height && color->desc().samples == reference.samples &&
                         (color->desc().usage & gpu::RenderTarget) != 0,
                     "colour targets must be RenderTarget textures of one size and sample count");
    }
    require_pass(targets.depth == nullptr ||
                     (targets.depth->depth_renderbuffer() != 0 && targets.depth->desc().width == reference.width &&
                      targets.depth->desc().height == reference.height &&
                      targets.depth->desc().samples == reference.samples),
                 "the depth target must match the colour targets");
    for (const GlTexture* resolve : targets.resolves) {
        require_pass(resolve->color() != nullptr && resolve->desc().samples == 1 &&
                         resolve->desc().width == reference.width && resolve->desc().height == reference.height,
                     "resolve targets must be single-sample colour textures of the target size");
    }
}

PassTargets prepare_pass(const gpu::RenderPassDesc& pass) {
    require_pass(!pass.color.empty() || pass.depth != nullptr, "no render target");
    require_pass(pass.resolve.empty() || pass.resolve.size() == pass.color.size(),
                 "one resolve target per colour target");
    PassTargets targets = cast_targets(pass);
    validate_pass_targets(targets);
    return targets;
}

void GlCommandList::begin_render_pass(const gpu::RenderPassDesc& pass) {
    if (m_in_pass) {
        throw std::logic_error("GlCommandList::begin_render_pass: a render pass is already active");
    }
    ensure_current();
    PassTargets targets = prepare_pass(pass);

    const gpu::TextureDesc& reference = targets.reference();
    const GLuint fbo = pass_framebuffer(m_state, targets);
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
    GLCall(glViewport(0, 0, static_cast<GLsizei>(reference.width), static_cast<GLsizei>(reference.height)));
    GLCall(glDepthMask(GL_TRUE)); // glClear honours the depth write mask
    GLCall(glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE));
    for (size_t i = 0; i < targets.colors.size(); ++i) {
        GLCall(glClearBufferfv(GL_COLOR, static_cast<GLint>(i), &pass.clear_color[0]));
    }
    if (targets.depth != nullptr) {
        GLCall(glClearBufferfv(GL_DEPTH, 0, &pass.clear_depth));
    }

    m_in_pass = true;
    m_colors = std::move(targets.colors);
    m_resolves = std::move(targets.resolves);
    m_pass_framebuffer = fbo;
    m_pipeline = nullptr;
}

void GlCommandList::bind_pipeline(gpu::IGraphicsPipeline& pipeline) {
    GlGraphicsPipeline& gl_pipeline = checked_cast<GlGraphicsPipeline>(pipeline, "pipeline");
    ensure_current();
    const gpu::GraphicsPipelineDesc& desc = gl_pipeline.desc();
    GLCall(glUseProgram(gl_pipeline.program()));
    GLCall(glBindVertexArray(gl_pipeline.vao()));
    if (desc.cull_back) {
        GLCall(glEnable(GL_CULL_FACE));
        GLCall(glCullFace(GL_BACK));
        GLCall(glFrontFace(GL_CCW));
    } else {
        GLCall(glDisable(GL_CULL_FACE));
    }
    GLCall(glEnable(GL_DEPTH_TEST));
    GLCall(glDepthFunc(to_gl_depth_func(desc.depth_compare)));
    GLCall(glDepthMask(desc.depth_write ? GL_TRUE : GL_FALSE));
    GLCall(glEnable(GL_MULTISAMPLE)); // no effect on a single-sample framebuffer
    GLCall(glBindBufferBase(GL_UNIFORM_BUFFER, gpu::k_push_constant_binding, m_state.push_buffer));
    m_pipeline = &gl_pipeline;
}

void GlCommandList::bind_vertex_buffers(std::span<gpu::IBuffer* const> buffers) {
    if (m_pipeline == nullptr) {
        throw std::logic_error("GlCommandList::bind_vertex_buffers: no pipeline is bound");
    }
    ensure_current();
    for (const gpu::VertexInput& input : m_pipeline->desc().inputs) {
        if (input.buffer_slot >= buffers.size() || buffers[input.buffer_slot] == nullptr) {
            throw std::invalid_argument("GlCommandList::bind_vertex_buffers: no buffer for slot " +
                                        std::to_string(input.buffer_slot));
        }
        GlBuffer& buffer = checked_cast<GlBuffer>(*buffers[input.buffer_slot], "buffer");
        GLCall(glBindBuffer(GL_ARRAY_BUFFER, buffer.id()));
        if (input.format == gpu::VertexFormat::Float3) {
            GLCall(glVertexAttribPointer(input.location, 3, GL_FLOAT, GL_FALSE, 0, nullptr));
        } else {
            GLCall(glVertexAttribIPointer(input.location, 1, GL_UNSIGNED_INT, 0, nullptr));
        }
    }
    GLCall(glBindBuffer(GL_ARRAY_BUFFER, 0));
}

void GlCommandList::bind(const gpu::Bindings& bindings) {
    ensure_current();
    bind_resources(bindings);
}

void GlCommandList::push_constants(std::span<const std::byte> bytes) {
    ensure_current();
    upload_push(m_state, bytes);
}

void GlCommandList::draw(uint32_t first_vertex, uint32_t vertex_count) {
    if (!m_in_pass || m_pipeline == nullptr) {
        throw std::logic_error("GlCommandList::draw: needs an active render pass and a bound pipeline");
    }
    ensure_current();
    GLCall(glDrawArrays(to_gl_topology(m_pipeline->desc().topology), static_cast<GLint>(first_vertex),
                        static_cast<GLsizei>(vertex_count)));
}

void GlCommandList::end_render_pass() {
    if (!m_in_pass) {
        throw std::logic_error("GlCommandList::end_render_pass: no render pass is active");
    }
    ensure_current();
    if (!m_resolves.empty()) {
        resolve();
    }
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, 0));
    GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
    m_in_pass = false;
    m_colors.clear();
    m_resolves.clear();
    m_pipeline = nullptr;
}

void GlCommandList::clear_buffer(gpu::IBuffer& buffer, uint32_t value) {
    GlBuffer& gl_buffer = checked_cast<GlBuffer>(buffer, "buffer");
    if (gl_buffer.size() % 4 != 0) {
        throw std::invalid_argument("GlCommandList::clear_buffer: the size must be a multiple of 4 bytes");
    }
    ensure_current();
    GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, gl_buffer.id()));
    GLCall(glClearBufferData(GL_COPY_WRITE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &value));
    GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
    GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
}

void GlCommandList::dispatch(gpu::IComputePipeline& pipeline, const gpu::Bindings& bindings,
                             std::span<const std::byte> push, uint32_t x, uint32_t y, uint32_t z) {
    GlComputePipeline& gl_pipeline = checked_cast<GlComputePipeline>(pipeline, "pipeline");
    ensure_current();
    GLCall(glUseProgram(gl_pipeline.program()));
    bind_resources(bindings);
    upload_push(m_state, push);
    GLCall(glDispatchCompute(x, y, z));
    GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
}

/** @brief The cached framebuffer of an attachment set; a context must be current. */
GLuint pass_framebuffer(State& state, const PassTargets& targets) {
    const std::vector<GlTexture*>& colors = targets.colors;
    const GlTexture* depth = targets.depth;
    std::vector<uint64_t> ids;
    ids.reserve(colors.size() + 1);
    for (const GlTexture* color : colors) {
        ids.push_back(color->serial());
    }
    ids.push_back(depth != nullptr ? depth->serial() : 0);
    const State::FboKey key{State::k_pass_fbo, ids};
    if (auto it = state.fbo_cache.find(key); it != state.fbo_cache.end()) {
        return it->second;
    }

    GLuint fbo = 0;
    GLCall(glGenFramebuffers(1, &fbo));
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
    std::vector<GLenum> draw_buffers;
    for (size_t i = 0; i < colors.size(); ++i) {
        const GLenum attachment = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
        GLCall(glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, colors[i]->color()->get_target(),
                                      colors[i]->color()->get_texture_id(), 0));
        draw_buffers.push_back(attachment);
    }
    if (depth != nullptr) {
        GLCall(glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                         depth->depth_renderbuffer()));
    }
    if (draw_buffers.empty()) {
        GLCall(glDrawBuffer(GL_NONE));
    } else {
        GLCall(glDrawBuffers(static_cast<GLsizei>(draw_buffers.size()), draw_buffers.data()));
    }
    GLCall(glReadBuffer(GL_NONE));
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        GLCall(glBindFramebuffer(GL_FRAMEBUFFER, 0));
        GLCall(glDeleteFramebuffers(1, &fbo));
        throw gpu::OutOfMemory("GlDevice: the render-target framebuffer is incomplete (status " +
                               std::to_string(status) + ")");
    }
    state.fbo_cache.emplace(key, fbo);
    return fbo;
}

/** @brief The cached framebuffer holding the resolve targets as attachments 0..n-1. */
GLuint resolve_framebuffer(State& state, const std::vector<GlTexture*>& resolves) {
    std::vector<uint64_t> ids;
    ids.reserve(resolves.size());
    for (const GlTexture* resolve : resolves) {
        ids.push_back(resolve->serial());
    }
    const State::FboKey key{State::k_resolve_fbo, ids};
    if (auto it = state.fbo_cache.find(key); it != state.fbo_cache.end()) {
        return it->second;
    }
    GLuint fbo = 0;
    GLCall(glGenFramebuffers(1, &fbo));
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
    for (size_t i = 0; i < resolves.size(); ++i) {
        GLCall(glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i), GL_TEXTURE_2D,
                                      resolves[i]->color()->get_texture_id(), 0));
    }
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        GLCall(glBindFramebuffer(GL_FRAMEBUFFER, 0));
        GLCall(glDeleteFramebuffers(1, &fbo));
        throw gpu::OutOfMemory("GlDevice: the resolve framebuffer is incomplete (status " + std::to_string(status) +
                               ")");
    }
    state.fbo_cache.emplace(key, fbo);
    return fbo;
}

/** @brief Blits colour attachment i of the pass into resolve target i (read/draw buffer i, GL_NEAREST). */
void GlCommandList::resolve() {
    const GLuint resolve_fbo = resolve_framebuffer(m_state, m_resolves);
    const gpu::TextureDesc& desc = m_colors.front()->desc();
    const auto width = static_cast<GLint>(desc.width);
    const auto height = static_cast<GLint>(desc.height);
    GLCall(glBindFramebuffer(GL_READ_FRAMEBUFFER, m_pass_framebuffer));
    GLCall(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_fbo));
    for (size_t i = 0; i < m_colors.size(); ++i) {
        const GLenum attachment = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
        GLCall(glReadBuffer(attachment));
        GLCall(glDrawBuffer(attachment));
        GLCall(glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST));
    }
    // Leave the pass framebuffer as pass_framebuffer() set it up.
    GLCall(glReadBuffer(GL_NONE));
}

} // namespace vat::gl::detail
