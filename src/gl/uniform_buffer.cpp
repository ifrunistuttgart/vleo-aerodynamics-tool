#include <stdexcept>
#include <utility>

#include "gl_helpers.h"
#include "uniform_buffer.h"

namespace vat::gl {

UniformBuffer::UniformBuffer(std::size_t size_bytes) { allocate({}, size_bytes); }

UniformBuffer::UniformBuffer(std::span<const std::byte> data) { allocate(data, data.size()); }

void UniformBuffer::allocate(std::span<const std::byte> data, std::size_t size_bytes) {
    m_size_bytes = size_bytes;
    GLCall(glGenBuffers(1, &m_buffer_id));
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, m_buffer_id));
    GLCall(glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(size_bytes), data.empty() ? nullptr : data.data(),
                        GL_DYNAMIC_DRAW));
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, 0));
}

UniformBuffer::~UniformBuffer() {
    if (m_buffer_id != 0) {
        GLCall(glDeleteBuffers(1, &m_buffer_id));
    }
}

UniformBuffer::UniformBuffer(UniformBuffer&& other) noexcept
    : m_buffer_id(std::exchange(other.m_buffer_id, 0u)),
      m_size_bytes(std::exchange(other.m_size_bytes, std::size_t{0})) {}

UniformBuffer& UniformBuffer::operator=(UniformBuffer&& other) noexcept {
    if (this != &other) {
        if (m_buffer_id != 0) {
            glDeleteBuffers(1, &m_buffer_id);
        }
        m_buffer_id = std::exchange(other.m_buffer_id, 0u);
        m_size_bytes = std::exchange(other.m_size_bytes, std::size_t{0});
    }
    return *this;
}

void UniformBuffer::upload(std::span<const std::byte> data, std::size_t offset) const {
    if (offset > m_size_bytes || data.size() > m_size_bytes - offset) {
        throw std::out_of_range("UniformBuffer::upload: range exceeds the buffer size");
    }
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, m_buffer_id));
    GLCall(glBufferSubData(GL_UNIFORM_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.size()),
                           data.data()));
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, 0));
}

void UniformBuffer::bind_base(unsigned int binding) const {
    GLCall(glBindBufferBase(GL_UNIFORM_BUFFER, binding, m_buffer_id));
}

} // namespace vat::gl
