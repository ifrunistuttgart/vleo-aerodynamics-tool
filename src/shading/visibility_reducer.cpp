#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>

#include <span>

#include "memory_barrier.h"
#include "visibility_reducer.h"

namespace vat::shading {

// The gl:: wrappers are this layer's own building blocks; unqualified use keeps
// the OpenGL call sites readable. TU-local, so it never leaks through a header.
using namespace gl;

VisibilityReducer::VisibilityReducer(unsigned int num_triangles)
    : m_visibility_buffer((static_cast<size_t>(num_triangles) + 1) * sizeof(std::uint32_t), BufferUsage::DynamicRead),
      m_num_triangles(num_triangles), m_flags(static_cast<size_t>(num_triangles) + 1, 0) {
    SPDLOG_DEBUG("VisibilityReducer ready for {} triangles ({} bytes read back per shade)", num_triangles,
                 m_flags.size() * sizeof(std::uint32_t));
}

VisibilityReducer::~VisibilityReducer() = default;

void VisibilityReducer::begin(unsigned int binding) {
    m_visibility_buffer.clear();
    m_visibility_buffer.bind_base(binding);
}

std::vector<float> VisibilityReducer::read_back() {
    memory_barrier(Barrier::ShaderStorage | Barrier::BufferUpdate);
    m_visibility_buffer.read_back(std::span<std::uint32_t>(m_flags));

    // Triangle IDs are 1-based, so slot 0 is the background and is skipped.
    std::vector<float> triangle_visibility(m_num_triangles, 0.0f);
    for (unsigned int i = 0; i < m_num_triangles; ++i) {
        triangle_visibility[i] = m_flags[static_cast<size_t>(i) + 1] != 0 ? 1.0f : 0.0f;
    }
    return triangle_visibility;
}

} // namespace vat::shading
