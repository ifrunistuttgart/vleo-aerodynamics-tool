#pragma once
#include <cstddef>
#include <string>
#include <vector>

#include "Igsi_model.h"

namespace vat::loads {

/**
 * @brief Host side of the `GsiParameters` uniform block that carries a GSI model's GLSL parameters.
 *
 * Built once from `IGSIModel::glsl_uniforms()`; it generates the GLSL declaration of the block and
 * packs later values into its std140 byte layout. It uses no OpenGL types.
 */
class GsiParameterBlock {
public:
    /** @brief Binding index of the `GsiParameters` block (Frame is 1, the push block 15). */
    static constexpr unsigned int binding = 2;

    /**
     * @brief Fixes the member list (names, types, order).
     * @param uniforms The model's `glsl_uniforms(AeroConditions{})`.
     */
    explicit GsiParameterBlock(const std::vector<GlslUniform>& uniforms);

    /**
     * @brief GLSL declaration of the block, to be placed before the model source.
     * @return `layout(std140, binding = 2) uniform GsiParameters { ... };`, or an empty string if
     *         the model has no parameters (an empty block is invalid GLSL).
     */
    [[nodiscard]] const std::string& declaration() const { return m_declaration; }

    /** @brief True if the model has no parameters, so no block and no buffer are needed. */
    [[nodiscard]] bool empty() const { return m_members.empty(); }

    /** @brief Size of the buffer in bytes: 4 B per member, rounded up to a multiple of 16; 0 if empty. */
    [[nodiscard]] std::size_t size_bytes() const { return m_size_bytes; }

    /**
     * @brief Packs values into the std140 layout.
     * @param uniforms A `glsl_uniforms(aero)` result.
     * @return size_bytes() bytes, members consecutive (4 B each), padding zeroed.
     * @throws std::logic_error if the count, a name or a type differs from the construction-time list.
     */
    [[nodiscard]] std::vector<std::byte> pack(const std::vector<GlslUniform>& uniforms) const;

private:
    struct Member {
        std::string name;
        bool is_int;
    };
    std::vector<Member> m_members;
    std::string m_declaration;
    std::size_t m_size_bytes = 0;
};

} // namespace vat::loads
