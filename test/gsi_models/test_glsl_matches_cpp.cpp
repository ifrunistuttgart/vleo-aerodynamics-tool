#include <gtest/gtest.h>
#include <cmath>
#include <array>
#include <cstdint>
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

#include "device.h"
#include "device_factory.h"
#include "gsi_parameter_block.h"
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

std::vector<glm::vec4> run_glsl(gpu::IDevice& device, const IGSIModel& model, const AeroConditions& aero,
                                const std::vector<Sample>& samples) {
    const loads::GsiParameterBlock block(model.glsl_uniforms(aero));
    const auto pipeline = device.create_pipeline(gpu::ComputePipelineDesc{
        std::string(HARNESS_HEADER) + block.declaration() + model.glsl_force_per_projected_area() + HARNESS_MAIN});

    const auto input = device.create_buffer({samples.size() * sizeof(Sample), gpu::BufferUsage::Storage},
                                            std::as_bytes(std::span<const Sample>(samples)));
    const auto output = device.create_buffer({samples.size() * sizeof(glm::vec4), gpu::BufferUsage::Storage, true});
    const std::array<float, 4> harness_data{MIN_COS_DELTA, 0.0f, 0.0f, 0.0f};
    const auto harness_block = device.create_buffer({sizeof(harness_data), gpu::BufferUsage::Uniform},
                                                    std::as_bytes(std::span<const float>(harness_data)));
    std::unique_ptr<gpu::IBuffer> gsi_buffer;
    gpu::Bindings bindings;
    bindings.storage_buffers = {{0, input.get()}, {1, output.get()}};
    bindings.uniform_buffers = {{3, harness_block.get()}};
    if (!block.empty()) {
        const std::vector<std::byte> packed = block.pack(model.glsl_uniforms(aero));
        gsi_buffer = device.create_buffer({packed.size(), gpu::BufferUsage::Uniform}, packed);
        bindings.uniform_buffers.emplace_back(loads::GsiParameterBlock::BINDING, gsi_buffer.get());
    }

    {
        const auto commands = device.begin();
        commands->dispatch(*pipeline, bindings, {}, static_cast<uint32_t>((samples.size() + 63) / 64));
        device.submit_and_wait(*commands);
    }

    std::vector<glm::vec4> results(samples.size());
    device.read_back(*output, std::as_writable_bytes(std::span<glm::vec4>(results)));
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
    static void SetUpTestSuite() { s_device = gpu::create_device(); }
    static void TearDownTestSuite() { s_device.reset(); }
    static std::unique_ptr<gpu::IDevice> s_device;
};

std::unique_ptr<gpu::IDevice> GlslMatchesCpp::s_device;

} // namespace

TEST_P(GlslMatchesCpp, OnRandomWindwardInputs) {
    const std::unique_ptr<IGSIModel> model = GetParam().make();
    if (model->glsl_force_per_projected_area().empty()) {
        GTEST_SKIP() << GetParam().name << " has no GPU implementation yet";
    }
    std::mt19937 rng(20260924);
    // Atomic oxygen and molecular nitrogen, thin and dense, cold and hot.
    const std::vector<AeroConditions> atmospheres{
        {1.2482e-11f, 934.0f, 16 * 1.6605390689252e-27f},
        {3.0e-13f, 1400.0f, 16 * 1.6605390689252e-27f},
        {5.0e-10f, 600.0f, 28 * 1.6605390689252e-27f},
    };

    for (const AeroConditions& aero : atmospheres) {
        const std::vector<Sample> samples = make_samples(rng);
        const std::vector<glm::vec4> gpu_results = run_glsl(*s_device, *model, aero, samples);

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
            const double error = glm::length(glm::dvec3(gpu_results[i]) - expected) / scale;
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
    const char* source = R"GLSL(
layout(std430, binding = 0) buffer Values { float values[]; };
void main()
{
    uint i = gl_GlobalInvocationID.x;
    if (i < uint(values.length())) values[i] = vat_erfc(values[i]);
}
)GLSL";
    const auto pipeline = s_device->create_pipeline(
        gpu::ComputePipelineDesc{std::string("layout(local_size_x = 64) in;\n") + common_glsl::helpers + source});

    std::vector<float> x;
    for (float v = -9.0f; v <= 9.0f; v += 1.0f / 512.0f)
        x.push_back(v);
    std::vector<float> result(x.size());

    const auto buffer = s_device->create_buffer({x.size() * sizeof(float), gpu::BufferUsage::Storage, true},
                                                std::as_bytes(std::span<const float>(x)));
    gpu::Bindings bindings;
    bindings.storage_buffers = {{0, buffer.get()}};
    {
        const auto commands = s_device->begin();
        commands->dispatch(*pipeline, bindings, {}, static_cast<uint32_t>((x.size() + 63) / 64));
        s_device->submit_and_wait(*commands);
    }
    s_device->read_back(*buffer, std::as_writable_bytes(std::span<float>(result)));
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
