#include "glsl_preamble.h"

namespace vat::gl {

std::string with_glsl_preamble(const std::string& body) {
    return "#version 430 core\n"
           "#define VAT_GL 1\n"
           "#define VAT_PUSH layout(std140, binding = 15) uniform\n" +
           body;
}

} // namespace vat::gl
