#pragma once
#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>

#include "glfw_opengl_context.h"

namespace vat::test {

/**
 * @brief Hidden OpenGL context for GPU tests, shared by all fixtures.
 *
 * Wraps vat::gl::GlfwOpenGLContext, which reference counts glfwInit/glfwTerminate, so
 * fixtures never call GLFW or GLEW themselves. The context is current after construction.
 */
class GpuTestContext {
public:
    /**
     * @brief Creates a hidden window and makes its context current.
     * @param width Window width in pixels; the algorithms render to their own framebuffers.
     * @param height Window height in pixels.
     * @throws std::runtime_error if the context cannot be created.
     */
    explicit GpuTestContext(int width = 800, int height = 800) : m_context(width, height, "gpu test", false) {
        const auto* gl_version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        SPDLOG_INFO("OpenGL context initialized successfully with version: {}",
                    gl_version != nullptr ? gl_version : "unknown");
    }

    /** @brief Makes this context current on the calling thread. */
    void make_current() const { m_context.make_current(); }

private:
    gl::GlfwOpenGLContext m_context;
};

} // namespace vat::test
