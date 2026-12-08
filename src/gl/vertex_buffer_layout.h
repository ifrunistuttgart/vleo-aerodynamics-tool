#pragma once
#include <vector>
#include <type_traits>

namespace vat::gl {

/** @brief Component type of a vertex attribute; mapped to the GL enum in vertex_array.cpp. */
enum class AttributeType { Float, UnsignedInt };

/** @brief One interleaved vertex attribute of a VertexBufferLayout. */
struct VertexBufferElement {
    AttributeType type; /**< Component type. */
    unsigned int count; /**< Components per vertex. */
    bool normalized;    /**< Whether integer data is normalised to [0, 1]. */

    /**
     * @brief Size of one component in bytes.
     * @param type Component type.
     * @return 4 for both supported types.
     */
    static unsigned int get_size_of_type(AttributeType type) {
        switch (type) {
        case AttributeType::Float:
        case AttributeType::UnsignedInt:
            return 4;
        }
        return 0;
    }
};

/** @brief Interleaved attribute layout of one vertex buffer, in push() order. */
class VertexBufferLayout {
private:
    std::vector<VertexBufferElement> m_elements;
    unsigned int m_stride;

public:
    /** @brief Creates an empty layout. */
    VertexBufferLayout() : m_stride(0) {}

    /**
     * @brief Appends an attribute of `count` components of type T.
     * @tparam T float or unsigned int; any other type fails to compile.
     * @param count Components per vertex.
     */
    template <typename T> void push(unsigned int count) {
        if constexpr (std::is_same_v<T, float>) {
            m_elements.push_back(VertexBufferElement{AttributeType::Float, count, false});
            m_stride += count * VertexBufferElement::get_size_of_type(AttributeType::Float);
        } else if constexpr (std::is_same_v<T, unsigned int>) {
            m_elements.push_back(VertexBufferElement{AttributeType::UnsignedInt, count, false});
            m_stride += count * VertexBufferElement::get_size_of_type(AttributeType::UnsignedInt);
        } else {
            static_assert(sizeof(T) == 0, "Unsupported type for VertexBufferLayout::push");
        }
    }

    /** @brief The attributes in push() order. */
    inline const std::vector<VertexBufferElement> get_elements() const& { return m_elements; };
    /** @brief Bytes per vertex over all attributes. */
    inline unsigned int get_stride() const { return m_stride; }
};

} // namespace vat::gl
