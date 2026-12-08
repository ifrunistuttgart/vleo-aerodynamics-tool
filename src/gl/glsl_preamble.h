#pragma once
#include <string>

namespace vat::gl {

/**
 * @brief Prepends the OpenGL preamble to a backend-neutral GLSL body.
 *
 * The preamble is `#version 430 core`, `#define VAT_GL 1` and a `VAT_PUSH` macro that declares
 * the push-constant block as a std140 uniform block at binding 15 (updated per draw on GL).
 * Interim helper until the backend layer owns this.
 *
 * @param body GLSL source without a `#version` line.
 * @return The complete source.
 */
std::string with_glsl_preamble(const std::string& body);

} // namespace vat::gl
