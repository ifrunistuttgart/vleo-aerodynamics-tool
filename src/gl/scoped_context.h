#pragma once
#include "glfw_opengl_context.h"

namespace vat::gl {

/**
 * @brief Makes a context current for the lifetime of the guard, then restores whichever
 * context was current before.
 *
 * Every GPU object in this toolbox owns its own hidden context, and a caller such as
 * the MATLAB gateway alternates between them. Restoring the previous context keeps one
 * object's call from silently changing the context another one draws into.
 */
class ScopedCurrentContext {
public:
    /**
     * @brief Remembers the current context and makes `context` current, unless it already is
     * (then neither the switch nor the restore happens).
     * @param context Context to make current; must outlive the guard.
     */
    explicit ScopedCurrentContext(const GlfwOpenGLContext& context) : m_previous(glfwGetCurrentContext()) {
        m_switched = m_previous != context.window();
        if (m_switched) {
            context.make_current();
        }
    }

    ~ScopedCurrentContext() {
        if (m_switched) {
            glfwMakeContextCurrent(m_previous);
        }
    }

    ScopedCurrentContext(const ScopedCurrentContext&) = delete;
    ScopedCurrentContext& operator=(const ScopedCurrentContext&) = delete;

private:
    GLFWwindow* m_previous;
    bool m_switched = false;
};

} // namespace vat::gl
