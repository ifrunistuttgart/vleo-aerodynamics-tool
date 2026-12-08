#include <gtest/gtest.h>
#define FMT_UNICODE 0
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <span>
#include <vector>
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>

#include "binary_shader/binary_shader.h"
#include "geometries/tetraeder_vector.h"
#include "device_factory.h"

using namespace vat;
using namespace vat::shading;

namespace {

struct Plate {
    std::vector<float> vertices;
    std::vector<std::uint32_t> ids;
    unsigned int count = 0;
};

// A square plate of side `side` in the plane x = `x`, facing +x, meshed as a k x k grid
// of cells split into two triangles each. The grid is rotated in-plane by `rot__deg`,
// so that its edges are not aligned with the pixel grid. IDs start at `first_id`.
void append_plate(Plate& plate, float x, float side, unsigned int k, float rot__deg, std::uint32_t first_id) {
    const float c = std::cos(glm::radians(rot__deg));
    const float s = std::sin(glm::radians(rot__deg));
    auto point = [&](unsigned int i, unsigned int j) {
        const float u = side * (static_cast<float>(i) / static_cast<float>(k) - 0.5f);
        const float w = side * (static_cast<float>(j) / static_cast<float>(k) - 0.5f);
        // (y, z) counter-clockwise seen from +x == counter-clockwise in (u, w).
        return glm::vec3(x, c * u - s * w, s * u + c * w);
    };
    std::uint32_t id = first_id;
    for (unsigned int i = 0; i < k; ++i) {
        for (unsigned int j = 0; j < k; ++j) {
            const glm::vec3 a = point(i, j), b = point(i + 1, j), cc = point(i + 1, j + 1), d = point(i, j + 1);
            const glm::vec3 triangles[2][3] = {{a, b, cc}, {a, cc, d}};
            for (const auto& tri : triangles) {
                for (const auto& p : tri) {
                    plate.vertices.insert(plate.vertices.end(), {p.x, p.y, p.z});
                    plate.ids.push_back(id);
                }
                ++id;
                ++plate.count;
            }
        }
    }
}

std::vector<float> shade(IShadingAlgorithm& shader, const Plate& plate, glm::vec3 flow) {
    EXPECT_EQ(shader.set_vertices(plate.vertices, plate.ids), 0);
    const std::vector<unsigned int> num_triangles_per_mesh{plate.count};
    const std::vector<glm::mat4> model_matrices{glm::mat4(1.0f)};
    return shader.shade_geometry(glm::normalize(flow), 1.0f, num_triangles_per_mesh, model_matrices);
}

unsigned int count_visible(std::span<const float> visible, size_t begin, size_t end) {
    return static_cast<unsigned int>(std::count_if(visible.begin() + static_cast<std::ptrdiff_t>(begin),
                                                   visible.begin() + static_cast<std::ptrdiff_t>(end),
                                                   [](float v) { return v > 0.5f; }));
}

} // namespace

// Forwards everything to a real device, but rejects every multisampled depth target in
// check_render_targets, like a driver that reports an incomplete multisampled framebuffer.
class RejectingMsaaDevice final : public vat::gpu::IDevice {
public:
    explicit RejectingMsaaDevice(vat::gpu::IDevice& inner) : m_inner(inner) {}

    int rejected_checks = 0;

    vat::gpu::Backend backend() const override { return m_inner.backend(); }
    vat::gpu::Limits limits() const override { return m_inner.limits(); }
    std::vector<glm::vec2> sample_positions(uint32_t samples) const override {
        return m_inner.sample_positions(samples);
    }
    glm::mat4 clip_correction() const override { return m_inner.clip_correction(); }
    std::unique_ptr<vat::gpu::IBuffer> create_buffer(const vat::gpu::BufferDesc& desc,
                                                     std::span<const std::byte> init) override {
        return m_inner.create_buffer(desc, init);
    }
    std::unique_ptr<vat::gpu::ITexture> create_texture(const vat::gpu::TextureDesc& desc) override {
        return m_inner.create_texture(desc);
    }
    std::unique_ptr<vat::gpu::IGraphicsPipeline> create_pipeline(const vat::gpu::GraphicsPipelineDesc& desc) override {
        return m_inner.create_pipeline(desc);
    }
    std::unique_ptr<vat::gpu::IComputePipeline> create_pipeline(const vat::gpu::ComputePipelineDesc& desc) override {
        return m_inner.create_pipeline(desc);
    }
    void check_render_targets(const vat::gpu::RenderPassDesc& pass) override {
        if (pass.depth != nullptr && pass.depth->desc().samples > 1) {
            ++rejected_checks;
            throw vat::gpu::OutOfMemory("RejectingMsaaDevice: multisampled targets are rejected");
        }
        m_inner.check_render_targets(pass);
    }
    std::unique_ptr<vat::gpu::ICommandList> begin() override { return m_inner.begin(); }
    void submit_and_wait(vat::gpu::ICommandList& commands) override { m_inner.submit_and_wait(commands); }
    void read_back(const vat::gpu::IBuffer& buffer, std::span<std::byte> out) override {
        m_inner.read_back(buffer, out);
    }
    std::vector<float> read_back(const vat::gpu::ITexture& texture) override { return m_inner.read_back(texture); }

private:
    vat::gpu::IDevice& m_inner;
};

class BinaryShaderTest : public ::testing::Test {
protected:
    std::unique_ptr<vat::gpu::IDevice> m_device;

    void SetUp() override {
        try {
            m_device = vat::gpu::create_device();
        } catch (const std::exception& e) {
            FAIL() << "Cannot create GPU device: " << e.what();
        }
    }

    void TearDown() override { m_device.reset(); }

    void expect_tetrahedron(unsigned int num_msaa_samples) {
        SCOPED_TRACE(::testing::Message() << "num_msaa_samples = " << num_msaa_samples);
        BinaryShader shader(*m_device, 800, num_msaa_samples);
        ASSERT_EQ(shader.set_vertices(vertices, triangle_ids), 0);

        const std::vector<unsigned int> num_triangles_per_mesh{num_faces};
        const std::vector<glm::mat4> model_matrices{glm::mat4(1.0f)};

        std::vector<float> visible =
            shader.shade_geometry(glm::vec3(1.0f, 0.0f, 0.0f), 1.0f, num_triangles_per_mesh, model_matrices);
        EXPECT_NEAR(visible[0], 0.0f, 1e-5);
        EXPECT_NEAR(visible[1], 0.0f, 1e-5);
        EXPECT_NEAR(visible[2], 0.0f, 1e-5);
        EXPECT_NEAR(visible[3], 1.0f, 1e-5);

        visible = shader.shade_geometry(glm::vec3(0.0f, 0.0f, 1.0f), 1.0f, num_triangles_per_mesh, model_matrices);
        EXPECT_NEAR(visible[0], 0.0f, 1e-5);
        EXPECT_NEAR(visible[1], 1.0f, 1e-5);
        EXPECT_NEAR(visible[2], 1.0f, 1e-5);
        EXPECT_NEAR(visible[3], 0.0f, 1e-5);
    }
};

TEST_F(BinaryShaderTest, ShadeTetrahedron) { expect_tetrahedron(1); }

TEST_F(BinaryShaderTest, ShadeTetrahedronMsaa) { expect_tetrahedron(8); }

// 40 x 40 cells on a unit plate at 800 px across 2 m: each cell is 10 px wide. The flow
// grazes the plate at sin(a) = 0.03, so each triangle projects to about 10 x 0.3 px.
// Without anti-aliasing many of them cover no pixel centre; every one of them is windward
// and unoccluded, so with 8 samples per pixel all must come out visible.
TEST_F(BinaryShaderTest, GrazingPlateAllWindwardVisibleWithMsaa) {
    Plate plate;
    append_plate(plate, 0.0f, 1.0f, 40, 7.0f, 1);
    const float sin_a = 0.03f;
    const glm::vec3 flow(sin_a, std::sqrt(1.0f - sin_a * sin_a), 0.0f);

    BinaryShader msaa(*m_device, 800, 8);
    const std::vector<float> visible_msaa = shade(msaa, plate, flow);
    if (msaa.get_num_msaa_samples() < 4) {
        GTEST_SKIP() << "driver offers only " << msaa.get_num_msaa_samples() << " MSAA samples";
    }
    BinaryShader single(*m_device, 800, 1);
    const std::vector<float> visible_single = shade(single, plate, flow);

    const unsigned int single_hits = count_visible(visible_single, 0, plate.count);
    const unsigned int msaa_hits = count_visible(visible_msaa, 0, plate.count);

    // Sanity check that the case reproduces the problem.
    EXPECT_LT(single_hits, plate.count) << "1 sample already sees every triangle; the case is too easy";
    EXPECT_EQ(msaa_hits, plate.count) << "1 sample: " << single_hits << " of " << plate.count;
}

// A large plate right in front of a smaller one: nothing of the rear plate may leak
// through the GL_LEQUAL marking pass, and the front plate must be fully visible.
TEST_F(BinaryShaderTest, OccludedPlateStaysHidden) {
    for (unsigned int num_msaa_samples : {1u, 8u}) {
        SCOPED_TRACE(::testing::Message() << "num_msaa_samples = " << num_msaa_samples);
        Plate plates;
        append_plate(plates, 0.1f, 1.0f, 10, 0.0f, 1);
        const unsigned int front_count = plates.count;
        append_plate(plates, -0.1f, 0.6f, 10, 0.0f, front_count + 1);

        BinaryShader shader(*m_device, 800, num_msaa_samples);
        const std::vector<float> visible = shade(shader, plates, glm::vec3(1.0f, 0.0f, 0.0f));

        EXPECT_EQ(count_visible(visible, 0, front_count), front_count);
        EXPECT_EQ(count_visible(visible, front_count, plates.count), 0u);
    }
}

// A driver that accepts the allocation but rejects the multisampled target (incomplete
// framebuffer) must make set_vertices fall back to fewer samples, like an allocation failure.
TEST_F(BinaryShaderTest, FallsBackWhenTheDeviceRejectsTheMultisampledTarget) {
    Plate plate;
    append_plate(plate, 0.0f, 1.0f, 8, 7.0f, 1);
    const glm::vec3 flow(0.3f, 0.9f, 0.1f);

    RejectingMsaaDevice rejecting(*m_device);
    BinaryShader fallback(rejecting, 200, 4);
    const std::vector<float> visible_fallback = shade(fallback, plate, flow);
    if (m_device->limits().max_depth_samples >= 2) {
        EXPECT_GT(rejecting.rejected_checks, 0);
    }
    EXPECT_EQ(fallback.get_num_msaa_samples(), 1u);

    BinaryShader single(*m_device, 200, 1);
    EXPECT_EQ(visible_fallback, shade(single, plate, flow));
}
