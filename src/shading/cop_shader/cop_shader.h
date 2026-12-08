#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>
#include <glm/glm.hpp>

#include "Ishading_algorithm.h"
#include "device.h"
#include "visibility_reducer.h"

namespace vat::shading {

/**
 * @brief Centre-of-pressure visibility: a triangle is visible (1.0) if its centroid survives the
 * depth test, otherwise 0.0.
 *
 * The render structure is the one of BinaryShader.
 *
 * Two passes over a depth-only framebuffer:
 *   1. depth pre-pass of the triangles (GL_LESS, depth writes on),
 *   2. one point per centroid (GL_LEQUAL, depth writes off): the fragment shader sets
 *      visible[id] = 1 for every point that passes the depth test.
 * There is no ID image and no reduction pass.
 *
 * The centroid is moved a fixed 0.005 model units along its normal, so that it lies in
 * front of its own triangle despite the small depth mismatch between a point and an
 * interpolated triangle fragment.
 *
 * Known limits:
 *   - No MSAA (num_msaa_samples must be 1).
 *   - Back faces are culled and their centroids skipped.
 */
class CoPShader : public IShadingAlgorithm {
private:
    gpu::IDevice& m_device;
    std::unique_ptr<gpu::ITexture> m_depth_target;
    std::unique_ptr<gpu::IGraphicsPipeline> m_triangle_pipeline; // pass 1: triangles, depth only
    std::unique_ptr<gpu::IGraphicsPipeline> m_point_pipeline;    // pass 2: one point per centroid
    std::unique_ptr<gpu::IBuffer> m_frame_ubo;                   // per-frame block of the point pass
    std::unique_ptr<gpu::IBuffer> m_vertex_buffer;               // triangle positions
    std::unique_ptr<gpu::IBuffer> m_cop_buffer;                  // centroids
    std::unique_ptr<gpu::IBuffer> m_cop_id_buffer;               // triangle ID per centroid
    std::unique_ptr<gpu::IBuffer> m_cop_normal_buffer;           // unit normal per centroid
    std::unique_ptr<VisibilityReducer> m_visibility;
    const unsigned int MAX_TRIANGLES = (2u << 28) - 1; // keeps the per-triangle visibility buffer to a sane size
    unsigned int m_num_triangles = 0;
    const unsigned int NUM_PIXEL = 800;

    /** @brief Creates the depth-only triangle pipeline and the centroid point pipeline. */
    void create_pipelines();

public:
    /** @brief Distance (model units) the centroid is moved along its normal. */
    static constexpr float NORMAL_OFFSET = 0.005f;

    /**
     * @brief Stores the settings; GPU resources are created in set_vertices().
     * @param device Device that owns every resource; referenced, must outlive the shader.
     * @param num_pixel Edge length of the square render target.
     */
    CoPShader(gpu::IDevice& device, unsigned int num_pixel);
    ~CoPShader() override;
    int set_vertices(std::span<const float> vertices, std::span<const std::uint32_t> triangle_ids) override;
    std::vector<float> shade_geometry(glm::vec3 v_rel_hat, float bounding_sphere_radius,
                                      std::span<const unsigned int> num_triangles_per_mesh,
                                      std::span<const glm::mat4> model_matrices) override;
};

} // namespace vat::shading
