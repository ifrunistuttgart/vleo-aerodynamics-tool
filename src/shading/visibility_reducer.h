#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "device.h"

namespace vat::shading {

/**
 * @brief Per-triangle visibility flags on the GPU, read back as one visibility value per triangle.
 *
 * The main path, used by BinaryShader and CoPShader: clear() records the clearing of the flag
 * buffer, the shaders mark every visible triangle themselves (`visible[id] = 1u`) through the
 * storage buffer returned by buffer(), and read_back() returns the flags once the command list
 * has been submitted. Only one flag per triangle is read back.
 *
 * The device is held by reference and must outlive the reducer.
 */
class VisibilityReducer {
public:
    /**
     * @brief Allocates the flag buffer.
     *
     * @param device Device that owns the buffer.
     * @param num_triangles Total number of triangles; triangle IDs are 1-based, so the
     *                      flag buffer holds one extra slot for the background (ID 0).
     * @throws gpu::OutOfMemory if the buffer cannot be allocated.
     */
    VisibilityReducer(gpu::IDevice& device, unsigned int num_triangles);
    ~VisibilityReducer();

    VisibilityReducer(const VisibilityReducer&) = delete;
    VisibilityReducer& operator=(const VisibilityReducer&) = delete;

    /** @brief The flag buffer, to bind as the storage buffer the shaders declare. */
    gpu::IBuffer& buffer() { return *m_visibility_buffer; }

    /**
     * @brief Records the clearing of all visibility flags; call it outside a render pass.
     * @param commands Open command list that will be submitted before read_back().
     */
    void clear(gpu::ICommandList& commands);

    /**
     * @brief Reads the flags back; call it after the command list that marked them was submitted.
     * @return 1.0 for every marked triangle, 0.0 otherwise, in triangle order.
     */
    std::vector<float> read_back();

private:
    gpu::IDevice& m_device;
    std::unique_ptr<gpu::IBuffer> m_visibility_buffer; // one flag per triangle, plus slot 0 for the background
    unsigned int m_num_triangles = 0;
    std::vector<std::uint32_t> m_flags; // reused staging buffer for the readback
};

} // namespace vat::shading
