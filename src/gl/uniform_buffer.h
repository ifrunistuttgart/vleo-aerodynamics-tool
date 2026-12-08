#pragma once
#include <cstddef>
#include <span>
#include <type_traits>

namespace vat::gl {

/**
 * @brief RAII wrapper of a uniform buffer object (UBO) of a fixed size.
 *
 * Move-only. A context must be current when the buffer is created, used and destroyed.
 * The GL enums stay out of this header so it does not depend on GLEW.
 */
class UniformBuffer {
public:
    /**
     * @brief Allocates `size_bytes` of uninitialised storage.
     * @param size_bytes Buffer size in bytes.
     */
    explicit UniformBuffer(std::size_t size_bytes);
    /**
     * @brief Allocates storage the size of `data` and uploads it.
     * @param data Initial contents.
     */
    explicit UniformBuffer(std::span<const std::byte> data);
    ~UniformBuffer();

    UniformBuffer(const UniformBuffer&) = delete;
    UniformBuffer& operator=(const UniformBuffer&) = delete;
    UniformBuffer(UniformBuffer&& other) noexcept;
    UniformBuffer& operator=(UniformBuffer&& other) noexcept;

    /**
     * @brief Overwrites part of the buffer (glBufferSubData).
     * @param data Bytes to copy.
     * @param offset Destination offset in bytes.
     * @throws std::out_of_range if the range does not fit in the buffer.
     */
    void upload(std::span<const std::byte> data, std::size_t offset = 0) const;

    /** @brief Uploads the object representation of a trivially copyable `value` at offset 0. */
    template <class T> void upload_value(const T& value) const {
        static_assert(std::is_trivially_copyable_v<T>);
        upload(std::as_bytes(std::span<const T, 1>(&value, 1)));
    }

    /**
     * @brief Binds the whole buffer to the shader's `layout(binding = N)` uniform block slot.
     * @param binding Binding index N.
     */
    void bind_base(unsigned int binding) const;

    /** @brief GL buffer name; 0 after a move. */
    [[nodiscard]] unsigned int get_buffer_id() const { return m_buffer_id; }
    /** @brief Buffer size in bytes. */
    [[nodiscard]] std::size_t get_size_bytes() const { return m_size_bytes; }

private:
    void allocate(std::span<const std::byte> data, std::size_t size_bytes);

    unsigned int m_buffer_id = 0;
    std::size_t m_size_bytes = 0;
};

} // namespace vat::gl
