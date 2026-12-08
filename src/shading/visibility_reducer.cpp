#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>

#include <cstddef>
#include <span>

#include "visibility_reducer.h"

namespace vat::shading {

VisibilityReducer::VisibilityReducer(gpu::IDevice& device, unsigned int num_triangles)
    : m_device(device), m_num_triangles(num_triangles), m_flags(static_cast<size_t>(num_triangles) + 1, 0) {
    gpu::BufferDesc desc{};
    desc.size_bytes = m_flags.size() * sizeof(std::uint32_t);
    desc.usage = gpu::BufferUsage::Storage;
    desc.host_readable = true;
    m_visibility_buffer = m_device.create_buffer(desc);
    SPDLOG_DEBUG("VisibilityReducer ready for {} triangles ({} bytes read back per shade)", num_triangles,
                 m_flags.size() * sizeof(std::uint32_t));
}

VisibilityReducer::~VisibilityReducer() = default;

void VisibilityReducer::clear(gpu::ICommandList& commands) { commands.clear_buffer(*m_visibility_buffer, 0); }

std::vector<float> VisibilityReducer::read_back() {
    m_device.read_back(*m_visibility_buffer, std::as_writable_bytes(std::span<std::uint32_t>(m_flags)));

    // Triangle IDs are 1-based, so slot 0 is the background and is skipped.
    std::vector<float> triangle_visibility(m_num_triangles, 0.0f);
    for (unsigned int i = 0; i < m_num_triangles; ++i) {
        triangle_visibility[i] = m_flags[static_cast<size_t>(i) + 1] != 0 ? 1.0f : 0.0f;
    }
    return triangle_visibility;
}

} // namespace vat::shading
