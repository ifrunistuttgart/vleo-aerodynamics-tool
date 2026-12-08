#include <atomic>
#include <limits>

#include "gl_device_internal.h"
#include "scoped_context.h"

namespace vat::gl::detail {

namespace {

std::atomic<uint64_t> g_next_serial{1ull << 32};

} // namespace

GlBuffer::GlBuffer(State& state, const gpu::BufferDesc& desc, std::span<const std::byte> init)
    : m_state(state), m_size(desc.size_bytes) {
    if (init.size() > desc.size_bytes) {
        throw std::invalid_argument("GlDevice::create_buffer: init is larger than the buffer");
    }
    if (desc.size_bytes > static_cast<size_t>(std::numeric_limits<GLsizeiptr>::max())) {
        throw gpu::OutOfMemory("GlDevice::create_buffer: " + std::to_string(desc.size_bytes) +
                               " bytes exceeds what OpenGL can address");
    }
    ScopedCurrentContext scope(m_state.context);
    GLCall(glGenBuffers(1, &m_id));
    GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, m_id));
    GLClearError();
    glBufferData(GL_COPY_WRITE_BUFFER, static_cast<GLsizeiptr>(desc.size_bytes),
                 init.size() == desc.size_bytes && !init.empty() ? init.data() : nullptr,
                 desc.host_readable ? GL_DYNAMIC_READ : GL_DYNAMIC_DRAW);
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
        GLCall(glDeleteBuffers(1, &m_id));
        throw gpu::OutOfMemory("GlDevice::create_buffer: could not allocate " + std::to_string(desc.size_bytes) +
                               " bytes (GL error " + std::to_string(error) + ")");
    }
    if (!init.empty() && init.size() < desc.size_bytes) {
        GLCall(glBufferSubData(GL_COPY_WRITE_BUFFER, 0, static_cast<GLsizeiptr>(init.size()), init.data()));
    }
    GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
}

GlBuffer::~GlBuffer() {
    ScopedCurrentContext scope(m_state.context);
    glDeleteBuffers(1, &m_id);
}

void GlBuffer::upload(std::span<const std::byte> data, size_t offset) {
    if (offset > m_size || data.size() > m_size - offset) {
        throw std::out_of_range("GlBuffer::upload: range does not fit in the buffer");
    }
    m_state.require_no_open_list("GlBuffer::upload");
    if (data.empty()) {
        return;
    }
    ScopedCurrentContext scope(m_state.context);
    GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, m_id));
    GLCall(glBufferSubData(GL_COPY_WRITE_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.size()),
                           data.data()));
    GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
}

GlTexture::GlTexture(State& state, const gpu::TextureDesc& desc, uint32_t max_texture_size)
    : m_state(state), m_desc(desc), m_serial(g_next_serial++) {
    const bool is_depth = desc.format == gpu::Format::Depth;
    if (desc.width == 0 || desc.height == 0 || desc.samples == 0) {
        throw std::invalid_argument("GlDevice::create_texture: width, height and samples must be positive");
    }
    if (is_depth != ((desc.usage & gpu::DepthTarget) != 0) ||
        (is_depth && (desc.usage & (gpu::Sampled | gpu::Storage | gpu::RenderTarget)) != 0)) {
        throw std::invalid_argument(
            "GlDevice::create_texture: Format::Depth needs exactly the DepthTarget usage, colour formats "
            "must not have it");
    }
    if ((desc.usage & gpu::Storage) != 0 && desc.samples > 1) {
        throw std::invalid_argument("GlDevice::create_texture: a multisample texture cannot be a storage image");
    }
    if (desc.width > max_texture_size || desc.height > max_texture_size) {
        throw gpu::OutOfMemory("GlDevice::create_texture: " + std::to_string(desc.width) + "x" +
                               std::to_string(desc.height) + " exceeds the maximum texture size " +
                               std::to_string(max_texture_size));
    }

    ScopedCurrentContext scope(m_state.context);
    if (is_depth) {
        GLCall(glGenRenderbuffers(1, &m_depth_renderbuffer));
        GLCall(glBindRenderbuffer(GL_RENDERBUFFER, m_depth_renderbuffer));
        GLClearError();
        if (desc.samples > 1) {
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, static_cast<GLsizei>(desc.samples), GL_DEPTH_COMPONENT24,
                                             static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height));
        } else {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, static_cast<GLsizei>(desc.width),
                                  static_cast<GLsizei>(desc.height));
        }
        const GLenum error = glGetError();
        GLCall(glBindRenderbuffer(GL_RENDERBUFFER, 0));
        if (error != GL_NO_ERROR) {
            GLCall(glDeleteRenderbuffers(1, &m_depth_renderbuffer));
            m_depth_renderbuffer = 0;
            throw gpu::OutOfMemory("GlDevice::create_texture: could not allocate the depth buffer (GL error " +
                                   std::to_string(error) + ")");
        }
        return;
    }

    const bool rgba = desc.format == gpu::Format::RGBA32F;
    m_color = std::make_unique<Texture2D>(static_cast<int>(desc.width), static_cast<int>(desc.height),
                                          rgba ? GL_RGBA32F : GL_R32F, rgba ? GL_RGBA : GL_RED, GL_FLOAT,
                                          static_cast<int>(desc.samples));
    if (!m_color->is_valid()) {
        throw gpu::OutOfMemory("GlDevice::create_texture: could not allocate " + std::to_string(desc.width) + "x" +
                               std::to_string(desc.height) + " with " + std::to_string(desc.samples) + " sample(s)");
    }
}

GlTexture::~GlTexture() {
    ScopedCurrentContext scope(m_state.context);
    m_state.evict(m_serial);
    m_color.reset();
    if (m_depth_renderbuffer != 0) {
        glDeleteRenderbuffers(1, &m_depth_renderbuffer);
    }
}

} // namespace vat::gl::detail
