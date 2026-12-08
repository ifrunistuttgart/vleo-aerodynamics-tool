#include "shading_pipeline.h"
#include "device_factory.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <span>
#include <stdexcept>
#include <string>

#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>

namespace vat::shading {

namespace {

// Checked before the device exists, so a bad num_pixel never costs a GPU context.
unsigned int require_positive(unsigned int num_pixel) {
    if (num_pixel == 0) {
        throw std::invalid_argument("num_pixel must be at least 1");
    }
    return num_pixel;
}

} // namespace

ShadingPipeline::ShadingPipeline(IGeometryShadingData& geometry, ShadingAlgorithmType algorithm_type,
                                 std::optional<unsigned int> num_pixel, unsigned int num_msaa_samples)
    : ShadingPipeline(geometry, algorithm_type,
                      num_pixel ? *num_pixel : suggest_num_pixel(geometry, algorithm_type, num_msaa_samples),
                      num_msaa_samples, ResolvedTag{}) {}

ShadingPipeline::ShadingPipeline(IGeometryShadingData& geometry, ShadingAlgorithmType algorithm_type,
                                 unsigned int num_pixel, unsigned int num_msaa_samples, ResolvedTag)
    : m_device((require_positive(num_pixel), gpu::create_device())), m_geometry(geometry), m_num_pixel(num_pixel),
      m_initial_radius__m(geometry.get_bounding_sphere_radius()) {
    // The render target is num_pixel square; past the device's limit it would fail
    // deep inside the algorithm instead of here.
    const unsigned int gpu_limit = m_device->limits().max_texture_size;
    if (num_pixel > gpu_limit) {
        throw std::invalid_argument("num_pixel = " + std::to_string(num_pixel) +
                                    " is outside what this GPU "
                                    "supports (1 to " +
                                    std::to_string(gpu_limit) + ")");
    }
    m_algorithm = create_shading_algorithm(*m_device, algorithm_type, num_pixel, num_msaa_samples);

    std::span<const float> vertices = m_geometry.get_untransformed_vertices();
    std::span<const std::uint32_t> triangle_ids = m_geometry.get_triangle_ids();
    const int set_vertices_result = m_algorithm->set_vertices(vertices, triangle_ids);
    if (set_vertices_result != 0) {
        // A half-initialised algorithm would crash in shade(), so fail here instead.
        m_algorithm.reset();
        throw std::runtime_error("ShadingPipeline initialization failed in set_vertices (code=" +
                                 std::to_string(set_vertices_result) + ", vertices=" + std::to_string(vertices.size()) +
                                 ", ids=" + std::to_string(triangle_ids.size()) + "); see the log for the cause");
    }
}

ShadingPipeline::~ShadingPipeline() {
    m_algorithm.reset(); // before the device, which the member order would also guarantee
}

std::vector<float> ShadingPipeline::shade(const glm::vec3& v_rel_hat) {
    float bsr = m_geometry.get_bounding_sphere_radius();
    // The frustum follows the current radius but num_pixel does not, so a pose that
    // reaches further out than the one at construction gets coarser pixels.
    if (!m_warned_radius_growth && bsr > 1.1f * m_initial_radius__m) {
        m_warned_radius_growth = true;
        SPDLOG_WARN("Bounding radius grew from {:.4g} m to {:.4g} m since the pipeline was built: pixels are "
                    "now {:.0f} % coarser. Build the pipeline in the most extended pose, or raise num_pixel.",
                    m_initial_radius__m, bsr, 100.0f * (bsr / m_initial_radius__m - 1.0f));
    }
    std::span<const glm::mat4> model_matrices = m_geometry.get_model_matrices();
    std::span<const unsigned int> num_triangles_per_mesh = m_geometry.get_num_triangles_per_mesh();
    std::vector<float> triangle_visibility =
        m_algorithm->shade_geometry(v_rel_hat, bsr, num_triangles_per_mesh, model_matrices);
    return triangle_visibility;
}

} // namespace vat::shading
