#include "gsi_parameter_block.h"

#include <cstring>
#include <stdexcept>

namespace vat::loads {

GsiParameterBlock::GsiParameterBlock(const std::vector<GlslUniform>& uniforms) {
    for (const GlslUniform& uniform : uniforms) {
        m_members.push_back({uniform.name, std::holds_alternative<int>(uniform.value)});
    }
    if (m_members.empty()) {
        return;
    }
    m_declaration = "layout(std140, binding = " + std::to_string(BINDING) + ") uniform GsiParameters\n{\n";
    for (const Member& member : m_members) {
        m_declaration += std::string("    ") + (member.is_int ? "int " : "float ") + member.name + ";\n";
    }
    m_declaration += "};\n";
    m_size_bytes = (4 * m_members.size() + 15) / 16 * 16;
}

std::vector<std::byte> GsiParameterBlock::pack(const std::vector<GlslUniform>& uniforms) const {
    if (uniforms.size() != m_members.size()) {
        throw std::logic_error("glsl_uniforms() returned " + std::to_string(uniforms.size()) +
                               " entries, the GSI parameter block has " + std::to_string(m_members.size()));
    }
    std::vector<std::byte> bytes(m_size_bytes, std::byte{0});
    for (std::size_t i = 0; i < uniforms.size(); ++i) {
        const GlslUniform& uniform = uniforms[i];
        if (uniform.name != m_members[i].name || std::holds_alternative<int>(uniform.value) != m_members[i].is_int) {
            throw std::logic_error("glsl_uniforms() entry " + std::to_string(i) + " ('" + uniform.name +
                                   "') differs in name or type from the GSI parameter block member '" +
                                   m_members[i].name + "'");
        }
        std::visit([&](auto value) { std::memcpy(bytes.data() + 4 * i, &value, sizeof(value)); }, uniform.value);
    }
    return bytes;
}

} // namespace vat::loads
