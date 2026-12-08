#include "gl_device.h"

#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>

#include <algorithm>
#include <stdexcept>
#include <string>

#include "gl_device_internal.h"
#include "scoped_context.h"

namespace vat::gl {

using detail::checked_cast;
using detail::GlBuffer;
using detail::GlCommandList;
using detail::GlComputePipeline;
using detail::GlGraphicsPipeline;
using detail::GlTexture;

GlDevice::State::State() {
    GLCall(glGenBuffers(1, &push_buffer));
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, push_buffer));
    GLCall(glBufferData(GL_UNIFORM_BUFFER, detail::k_max_push_bytes, nullptr, GL_DYNAMIC_DRAW));
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, 0));
}

void GlDevice::State::require_no_open_list(const char* what) const {
    if (open_lists > 0) {
        throw std::logic_error(std::string(what) + ": not allowed while a command list is open (between begin() and "
                                                   "submit_and_wait())");
    }
}

void GlDevice::State::enter_list() {
    if (open_lists++ == 0) {
        previous_context = glfwGetCurrentContext();
    }
    if (glfwGetCurrentContext() != context.window()) {
        context.make_current();
    }
}

void GlDevice::State::leave_list() {
    if (--open_lists == 0 && glfwGetCurrentContext() != previous_context) {
        glfwMakeContextCurrent(previous_context);
    }
}

void GlDevice::State::release() {
    for (auto& entry : fbo_cache) {
        glDeleteFramebuffers(1, &entry.second);
    }
    fbo_cache.clear();
    if (push_buffer != 0) {
        glDeleteBuffers(1, &push_buffer);
        push_buffer = 0;
    }
}

void GlDevice::State::evict(uint64_t serial) {
    for (auto it = fbo_cache.begin(); it != fbo_cache.end();) {
        const std::vector<uint64_t>& ids = it->first.second;
        if (std::find(ids.begin(), ids.end(), serial) != ids.end()) {
            glDeleteFramebuffers(1, &it->second);
            it = fbo_cache.erase(it);
        } else {
            ++it;
        }
    }
}

GlDevice::GlDevice() {
    // Creating the context makes it current; give the caller's context back afterwards, also if
    // construction throws.
    struct RestoreContext {
        GLFWwindow* previous = glfwGetCurrentContext();
        ~RestoreContext() {
            if (glfwGetCurrentContext() != previous) {
                glfwMakeContextCurrent(previous);
            }
        }
    } restore;
    m_state = std::make_unique<State>();
}

GlDevice::~GlDevice() {
    if (m_state) {
        {
            ScopedCurrentContext scope(m_state->context);
            m_state->release();
        }
        m_state.reset();
    }
}

gpu::Limits GlDevice::limits() const {
    ScopedCurrentContext scope(m_state->context);
    GLint max_texture = 1;
    GLint max_renderbuffer = 1;
    GLint max_color_samples = 1;
    GLint max_samples = 1;
    GLCall(glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture));
    GLCall(glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &max_renderbuffer));
    GLCall(glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &max_color_samples));
    GLCall(glGetIntegerv(GL_MAX_SAMPLES, &max_samples));
    gpu::Limits limits{};
    limits.max_texture_size = static_cast<uint32_t>(std::max(1, std::min(max_texture, max_renderbuffer)));
    limits.max_color_samples = static_cast<uint32_t>(std::max(1, std::min(max_color_samples, max_samples)));
    limits.max_depth_samples = static_cast<uint32_t>(std::max(1, max_samples));
    return limits;
}

std::vector<glm::vec2> GlDevice::sample_positions(uint32_t samples) const {
    if (samples == 0) {
        throw std::invalid_argument("GlDevice::sample_positions: samples must be positive");
    }
    if (samples == 1) {
        return {glm::vec2(0.0f)};
    }
    if (auto cached = m_state->sample_position_cache.find(samples); cached != m_state->sample_position_cache.end()) {
        return cached->second;
    }
    ScopedCurrentContext scope(m_state->context);
    // The positions belong to the sample count of the framebuffer, so query a minimal one.
    Texture2D texture(1, 1, GL_RGBA32F, GL_RGBA, GL_FLOAT, static_cast<int>(samples));
    if (!texture.is_valid()) {
        throw gpu::OutOfMemory("GlDevice::sample_positions: " + std::to_string(samples) + " samples are not supported");
    }
    GLint previous_fbo = 0;
    GLCall(glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_fbo));
    GLuint fbo = 0;
    GLCall(glGenFramebuffers(1, &fbo));
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
    GLCall(glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture.get_target(), texture.get_texture_id(),
                                  0));
    std::vector<glm::vec2> offsets(samples);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        for (uint32_t s = 0; s < samples; ++s) {
            GLfloat position[2] = {0.5f, 0.5f};
            GLCall(glGetMultisamplefv(GL_SAMPLE_POSITION, s, position));
            offsets[s] = glm::vec2(position[0], position[1]) - 0.5f;
        }
    }
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_fbo)));
    GLCall(glDeleteFramebuffers(1, &fbo));
    if (!complete) {
        throw gpu::OutOfMemory("GlDevice::sample_positions: " + std::to_string(samples) + " samples are not supported");
    }
    m_state->sample_position_cache.emplace(samples, offsets);
    return offsets;
}

std::unique_ptr<gpu::IBuffer> GlDevice::create_buffer(const gpu::BufferDesc& desc, std::span<const std::byte> init) {
    return std::make_unique<GlBuffer>(*m_state, desc, init);
}

std::unique_ptr<gpu::ITexture> GlDevice::create_texture(const gpu::TextureDesc& desc) {
    return std::make_unique<GlTexture>(*m_state, desc, limits().max_texture_size);
}

std::unique_ptr<gpu::IGraphicsPipeline> GlDevice::create_pipeline(const gpu::GraphicsPipelineDesc& desc) {
    return std::make_unique<GlGraphicsPipeline>(*m_state, desc);
}

std::unique_ptr<gpu::IComputePipeline> GlDevice::create_pipeline(const gpu::ComputePipelineDesc& desc) {
    return std::make_unique<GlComputePipeline>(*m_state, desc);
}

void GlDevice::check_render_targets(const gpu::RenderPassDesc& pass) {
    ScopedCurrentContext scope(m_state->context);
    detail::PassTargets targets = detail::prepare_pass(pass);
    GLint previous_draw = 0;
    GLint previous_read = 0;
    GLCall(glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previous_draw));
    GLCall(glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous_read));
    try {
        detail::pass_framebuffer(*m_state, targets);
        if (!targets.resolves.empty()) {
            detail::resolve_framebuffer(*m_state, targets.resolves);
        }
    } catch (...) {
        GLCall(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(previous_draw)));
        GLCall(glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous_read)));
        throw;
    }
    GLCall(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(previous_draw)));
    GLCall(glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous_read)));
}

std::unique_ptr<gpu::ICommandList> GlDevice::begin() { return std::make_unique<GlCommandList>(*m_state); }

void GlDevice::submit_and_wait(gpu::ICommandList& commands) {
    checked_cast<GlCommandList>(commands, "command list").close();
}

void GlDevice::read_back(const gpu::IBuffer& buffer, std::span<std::byte> out) {
    const GlBuffer& gl_buffer = checked_cast<const GlBuffer>(buffer, "buffer");
    m_state->require_no_open_list("GlDevice::read_back");
    if (out.size() > gl_buffer.size()) {
        throw std::out_of_range("GlDevice::read_back: more bytes requested than the buffer holds");
    }
    if (out.empty()) {
        return;
    }
    ScopedCurrentContext scope(m_state->context);
    GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
    GLCall(glBindBuffer(GL_COPY_READ_BUFFER, gl_buffer.id()));
    GLCall(glGetBufferSubData(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(out.size()), out.data()));
    GLCall(glBindBuffer(GL_COPY_READ_BUFFER, 0));
}

std::vector<float> GlDevice::read_back(const gpu::ITexture& texture) {
    const GlTexture& gl_texture = checked_cast<const GlTexture>(texture, "texture");
    m_state->require_no_open_list("GlDevice::read_back");
    if (gl_texture.color() == nullptr) {
        throw std::logic_error("GlDevice::read_back: a depth target cannot be read back");
    }
    ScopedCurrentContext scope(m_state->context);
    GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
    return gl_texture.color()->read_back_float();
}

} // namespace vat::gl
