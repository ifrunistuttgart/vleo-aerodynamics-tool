#include <gtest/gtest.h>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>
#include <glm/glm.hpp>

#include "compute_shader.h"
#include "gl_helpers.h"
#include "glfw_opengl_context.h"
#include "glsl_preamble.h"
#include "gsi_parameter_block.h"
#include "uniform_buffer.h"
#include "memory_barrier.h"
#include "shader_storage_buffer.h"
#include "cook.h"
#include "maxwell.h"
#include "newton.h"
#include "projected_area_gsi_model.h"
#include "schaaf_chambre.h"
#include "sentman.h"
#include "storch.h"
#include "core.h"
#include "shaders/common_glsl.h"

using namespace vat;
using namespace vat::gsi_models;
using vat::projected_area::ProjectedArea;
// The GLCall macro names these unqualified.
using vat::gl::GLClearError;
using vat::gl::GLLogCall;

// Every GSI model has two implementations of the same formula: force_per_area() in
// C++, used per triangle, and gsi_force_per_projected_area() in GLSL, used per pixel.
// This evaluates both on the same random inputs and requires
//   GLSL == C++ / cos(delta)
// to float precision.

namespace {

constexpr int NUM_SAMPLES = 4096;
constexpr float MIN_COS_DELTA = 1e-3f;

struct Sample {
    glm::vec4 normal_and_wall_temp; // xyz: unit normal, w: surface temperature [K]
    glm::vec4 v_rel;                // xyz: relative velocity [m/s]
};

// Binding 3 for the harness's own block; GsiParameters is at 2, as in the calculator.
const char* HARNESS_HEADER = R"GLSL(
layout(local_size_x = 64) in;
layout(std140, binding = 3) uniform Harness { float u_min_cos_delta; };

struct Sample { vec4 normal_and_wall_temp; vec4 v_rel; };
layout(std430, binding = 0) readonly buffer Inputs { Sample samples[]; };
layout(std430, binding = 1) writeonly buffer Outputs { vec4 results[]; };
)GLSL";

const char* HARNESS_MAIN = R"GLSL(
void main()
{
    uint i = gl_GlobalInvocationID.x;
    if (i >= uint(samples.length()))
    {
        return;
    }
    Sample s = samples[i];
    results[i] = vec4(gsi_force_per_projected_area(s.normal_and_wall_temp.xyz, s.v_rel.xyz, s.normal_and_wall_temp.w), 0.0);
}
)GLSL";

// Random windward inputs, including grazing incidence.
std::vector<Sample> make_samples(std::mt19937& rng) {
    std::normal_distribution<float> gauss(0.0f, 1.0f);
    std::uniform_real_distribution<float> speed(6000.0f, 8500.0f);
    std::uniform_real_distribution<float> wall_temp(100.0f, 600.0f);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);

    std::vector<Sample> samples;
    while (samples.size() < NUM_SAMPLES) {
        const glm::vec3 n = glm::normalize(glm::vec3(gauss(rng), gauss(rng), gauss(rng)));
        glm::vec3 direction = glm::normalize(glm::vec3(gauss(rng), gauss(rng), gauss(rng)));
        if (samples.size() % 8 == 0) {
            // Grazing: tilt the flow to cos(delta) in [2e-3, 1e-2].
            const glm::vec3 tangent = glm::normalize(direction - glm::dot(direction, n) * n);
            const float cos_d = 2e-3f + 8e-3f * unit(rng);
            direction = cos_d * n + std::sqrt(1.0f - cos_d * cos_d) * tangent;
        }
        if (glm::dot(direction, n) <= MIN_COS_DELTA) {
            continue;
        }
        samples.push_back(Sample{glm::vec4(n, wall_temp(rng)), glm::vec4(direction * speed(rng), 0.0f)});
    }
    return samples;
}

std::vector<glm::vec4> run_glsl(const IGSIModel& model, const AeroConditions& aero,
                                const std::vector<Sample>& samples) {
    const loads::GsiParameterBlock block(model.glsl_uniforms(aero));
    gl::ComputeShader shader(gl::with_glsl_preamble(std::string(HARNESS_HEADER) + block.declaration() +
                                                    model.glsl_force_per_projected_area() + HARNESS_MAIN));

    const gl::ShaderStorageBuffer input(std::as_bytes(std::span<const Sample>(samples)), gl::BufferUsage::StaticDraw);
    const gl::ShaderStorageBuffer output(samples.size() * sizeof(glm::vec4), gl::BufferUsage::DynamicRead);
    input.bind_base(0);
    output.bind_base(1);

    shader.bind();
    const gl::UniformBuffer harness_block(16);
    harness_block.upload_value(MIN_COS_DELTA);
    harness_block.bind_base(3);
    std::optional<gl::UniformBuffer> gsi_buffer;
    if (!block.empty()) {
        gsi_buffer.emplace(std::span<const std::byte>(block.pack(model.glsl_uniforms(aero))));
        gsi_buffer->bind_base(loads::GsiParameterBlock::binding);
    }
    shader.dispatch(static_cast<unsigned int>((samples.size() + 63) / 64));
    gl::memory_barrier(gl::Barrier::BufferUpdate);

    std::vector<glm::vec4> results(samples.size());
    output.read_back(std::span<glm::vec4>(results));
    shader.unbind();
    return results;
}

struct ModelCase {
    std::string name;
    std::function<std::unique_ptr<IGSIModel>()> make;
    // True for models whose output is not a pressure (e.g. ProjectedArea, which returns an
    // area fraction): error is then judged against 1 instead of rho*v^2.
    bool dimensionless = false;
};

class GlslMatchesCpp : public ::testing::TestWithParam<ModelCase> {
protected:
    static void SetUpTestSuite() { s_context = std::make_unique<gl::GlfwOpenGLContext>(64, 64, "GLSL harness", false); }
    static void TearDownTestSuite() { s_context.reset(); }
    static std::unique_ptr<gl::GlfwOpenGLContext> s_context;
};

std::unique_ptr<gl::GlfwOpenGLContext> GlslMatchesCpp::s_context;

} // namespace

TEST_P(GlslMatchesCpp, OnRandomWindwardInputs) {
    const std::unique_ptr<IGSIModel> model = GetParam().make();
    if (model->glsl_force_per_projected_area().empty()) {
        GTEST_SKIP() << GetParam().name << " has no GPU implementation yet";
    }
    s_context->make_current();

    std::mt19937 rng(20260924);
    // Atomic oxygen and molecular nitrogen, thin and dense, cold and hot.
    const std::vector<AeroConditions> atmospheres{
        {1.2482e-11f, 934.0f, 16 * 1.6605390689252e-27f},
        {3.0e-13f, 1400.0f, 16 * 1.6605390689252e-27f},
        {5.0e-10f, 600.0f, 28 * 1.6605390689252e-27f},
    };

    for (const AeroConditions& aero : atmospheres) {
        const std::vector<Sample> samples = make_samples(rng);
        const std::vector<glm::vec4> gpu = run_glsl(*model, aero, samples);

        double max_error = 0.0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const glm::vec3 n(samples[i].normal_and_wall_temp);
            const float wall_temp = samples[i].normal_and_wall_temp.w;
            const glm::vec3 v(samples[i].v_rel);
            const double cos_d = glm::dot(glm::dvec3(n), glm::dvec3(v)) / glm::length(glm::dvec3(v));
            const glm::dvec3 expected = glm::dvec3(model->force_per_area(n, v, wall_temp, aero)) / cos_d;

            // Relative to rho*v^2 per projected area, the natural scale of every model,
            // so results close to zero are judged on the same footing as large ones.
            const double scale = GetParam().dimensionless
                                     ? 1.0
                                     : aero.density__kg_per_m3 * glm::dot(glm::dvec3(v), glm::dvec3(v)) / cos_d;
            const double error = glm::length(glm::dvec3(gpu[i]) - expected) / scale;
            max_error = std::max(max_error, error);
            // The C++ side divides a float cos_d (cancellation in dot(n, v) at grazing incidence)
            // by a double one, which costs ~1e-5 relative; looser bound for the unit-scale model.
            ASSERT_LT(error, GetParam().dimensionless ? 1e-4 : 1e-5)
                << GetParam().name << " sample " << i << " n=(" << n.x << ", " << n.y << ", " << n.z << ") v=(" << v.x
                << ", " << v.y << ", " << v.z << ") Tw=" << wall_temp << " cos_d=" << cos_d;
        }
        std::printf("[          ] %s: max relative error %.3e over %d samples\n", GetParam().name.c_str(), max_error,
                    NUM_SAMPLES);
    }
}

// The GLSL erfc against std::erfc. Absolute accuracy is what the models need: they
// only use erfc(x) and erf(x) as O(1) factors next to other O(1) terms. The fit itself
// is good to 1.2e-7; float arithmetic adds about one ulp of erfc in [1, 2], 1.2e-7.
TEST_F(GlslMatchesCpp, ErfcApproximation) {
    s_context->make_current();
    const char* source = R"GLSL(
layout(std430, binding = 0) buffer Values { float values[]; };
void main()
{
    uint i = gl_GlobalInvocationID.x;
    if (i < uint(values.length())) values[i] = vat_erfc(values[i]);
}
)GLSL";
    gl::ComputeShader shader(std::string("#version 430\nlayout(local_size_x = 64) in;\n") + common_glsl::helpers +
                             source);

    std::vector<float> x;
    for (float v = -9.0f; v <= 9.0f; v += 1.0f / 512.0f)
        x.push_back(v);
    std::vector<float> result = x;

    const gl::ShaderStorageBuffer buffer(std::as_bytes(std::span<const float>(result)), gl::BufferUsage::DynamicRead);
    buffer.bind_base(0);
    shader.bind();
    shader.dispatch(static_cast<unsigned int>((result.size() + 63) / 64));
    gl::memory_barrier(gl::Barrier::BufferUpdate);
    buffer.read_back(std::span<float>(result));
    shader.unbind();

    double max_absolute = 0.0, max_relative_negative = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double expected = std::erfc(static_cast<double>(x[i]));
        const double absolute = std::abs(result[i] - expected);
        max_absolute = std::max(max_absolute, absolute);
        if (x[i] <= 0.0f) {
            // erfc in [1, 2]: the branch Sentman uses, where relative == absolute.
            max_relative_negative = std::max(max_relative_negative, absolute / expected);
        }
        ASSERT_LT(absolute, 4e-7) << "x=" << x[i];
    }
    std::printf("[          ] vat_erfc: max absolute error %.3e, max relative error for x <= 0 %.3e\n", max_absolute,
                max_relative_negative);
}

INSTANTIATE_TEST_SUITE_P(
    AllModels, GlslMatchesCpp,
    ::testing::Values(ModelCase{"Newton", [] { return std::make_unique<Newton>(); }},
                      ModelCase{"ProjectedArea", [] { return std::make_unique<ProjectedArea>(); }, true},
                      ModelCase{"Cook", [] { return std::make_unique<Cook>(0.9f); }},
                      ModelCase{"Maxwell", [] { return std::make_unique<Maxwell>(0.9f); }},
                      ModelCase{"SchaafChambre", [] { return std::make_unique<SchaafChambre>(0.9f, 0.9f); }},
                      ModelCase{"Storch", [] { return std::make_unique<Storch>(500.0f, 0.9f, 0.9f); }},
                      ModelCase{"Sentman1", [] { return std::make_unique<Sentman>(1, 0.9f); }},
                      ModelCase{"Sentman2", [] { return std::make_unique<Sentman>(2, 0.9f); }},
                      ModelCase{"Sentman3", [] { return std::make_unique<Sentman>(3, 0.9f); }}),
    [](const ::testing::TestParamInfo<ModelCase>& info) { return info.param.name; });
