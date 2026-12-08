// Compiles the final source of every shader with shaderc, once as OpenGL GLSL (with the GL
// preamble) and once as Vulkan GLSL (with the Vulkan preamble), so that the sources are known to be
// Vulkan-ready without a Vulkan backend. No GPU or GL context is involved.
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <shaderc/shaderc.hpp>

#include "cook.h"
#ifdef VAT_TEST_OPENGL
#include "glsl_preamble.h"
#endif
#include "gsi_parameter_block.h"
#include "maxwell.h"
#include "newton.h"
#include "pixel_shader_sources.h"
#include "projected_area_gsi_model.h"
#include "schaaf_chambre.h"
#include "sentman.h"
#include "shader_source.h"
#include "storch.h"

#include "binary_shader/shaders/id_shader.h"
#include "cop_shader/shaders/id_shader.h"

namespace {

#ifdef VAT_TEST_OPENGL
using vat::gl::with_glsl_preamble;
#endif
using vat::gpu::ShaderSource;
namespace pixel = vat::loads::pixel_shader_sources;

/**
 * Vulkan-side counterpart of gl::with_glsl_preamble (GRAPHICS_BACKEND_PLAN.md, section 2c.1); the
 * backend layer takes over this string later.
 */
std::string with_vulkan_preamble(const std::string& body) {
    return "#version 450\n"
           "#define VAT_VULKAN 1\n"
           "#define VAT_PUSH layout(push_constant) uniform\n" +
           body;
}

enum class Target { OpenGL, Vulkan };

/** One shader in its backend-neutral form (no `#version`). */
struct ShaderCase {
    std::string name; // also the gtest parameter name part
    shaderc_shader_kind kind;
    std::string body;
};

std::string test_name(const ::testing::TestParamInfo<ShaderCase>& info) { return info.param.name; }

/** The D3D standard sample pattern, in pixels relative to the pixel centre; any valid offsets do. */
std::vector<glm::vec2> sample_offsets_for(unsigned int samples) {
    switch (samples) {
    case 4:
        return {{-2.f / 16, -6.f / 16}, {6.f / 16, -2.f / 16}, {-6.f / 16, 2.f / 16}, {2.f / 16, 6.f / 16}};
    case 8:
        return {{1.f / 16, -3.f / 16}, {-1.f / 16, 3.f / 16},  {5.f / 16, 1.f / 16}, {-3.f / 16, -5.f / 16},
                {-5.f / 16, 5.f / 16}, {-7.f / 16, -1.f / 16}, {3.f / 16, 7.f / 16}, {7.f / 16, -7.f / 16}};
    default:
        return {};
    }
}

struct ModelEntry {
    std::string name;
    std::unique_ptr<vat::IGSIModel> model;
};

std::vector<ModelEntry> all_models() {
    std::vector<ModelEntry> models;
    models.push_back({"Cook", std::make_unique<vat::gsi_models::Cook>(0.9f)});
    models.push_back({"Maxwell", std::make_unique<vat::gsi_models::Maxwell>(0.9f)});
    models.push_back({"Newton", std::make_unique<vat::gsi_models::Newton>()});
    models.push_back({"SchaafChambre", std::make_unique<vat::gsi_models::SchaafChambre>(0.9f, 0.9f)});
    models.push_back({"Sentman1", std::make_unique<vat::gsi_models::Sentman>(1, 0.9f)});
    models.push_back({"Sentman2", std::make_unique<vat::gsi_models::Sentman>(2, 0.9f)});
    models.push_back({"Sentman3", std::make_unique<vat::gsi_models::Sentman>(3, 0.9f)});
    models.push_back({"Storch", std::make_unique<vat::gsi_models::Storch>(500.0f, 0.9f, 0.9f)});
    models.push_back({"ProjectedArea", std::make_unique<vat::projected_area::ProjectedArea>()});
    return models;
}

std::vector<ShaderCase> all_shaders() {
    std::vector<ShaderCase> cases;
    cases.push_back({"BinaryVS", shaderc_vertex_shader, vat::shading::binary_glsl::vertex_shader});
    cases.push_back({"BinaryFS", shaderc_fragment_shader, vat::shading::binary_glsl::fragment_shader});
    cases.push_back({"CoPTriangleVS", shaderc_vertex_shader, vat::shading::cop_glsl::triangle_vertex_shader});
    cases.push_back({"CoPTriangleFS", shaderc_fragment_shader, vat::shading::cop_glsl::triangle_fragment_shader});
    cases.push_back({"CoPPointVS", shaderc_vertex_shader, vat::shading::cop_glsl::point_vertex_shader});
    cases.push_back({"CoPPointFS", shaderc_fragment_shader, vat::shading::cop_glsl::point_fragment_shader});
    cases.push_back({"PixelGBufferVS", shaderc_vertex_shader, pixel::g_buffer_vertex_body()});

    for (const bool write_pressure : {false, true}) {
        const std::string pressure = write_pressure ? "Pressure" : "NoPressure";
        cases.push_back(
            {"PixelIntegrationCS_" + pressure, shaderc_compute_shader, pixel::integration_body(write_pressure)});
        for (const ModelEntry& entry : all_models()) {
            const vat::loads::GsiParameterBlock block(entry.model->glsl_uniforms(vat::AeroConditions{}));
            const std::string model_source = block.declaration() + entry.model->glsl_force_per_projected_area();
            for (const unsigned int samples : {1u, 4u, 8u}) {
                const std::string offsets =
                    samples > 1 ? pixel::sample_offsets_declaration(sample_offsets_for(samples)) : "";
                cases.push_back({"PixelGBufferFS_" + entry.name + "_Msaa" + std::to_string(samples) + "_" + pressure,
                                 shaderc_fragment_shader,
                                 pixel::g_buffer_fragment_body(samples, write_pressure, offsets, model_source)});
            }
        }
    }
    return cases;
}

class ShaderCompile : public ::testing::TestWithParam<ShaderCase> {
protected:
    void compile(Target target) {
        const ShaderCase& shader = GetParam();
        const bool vulkan = target == Target::Vulkan;
#ifdef VAT_TEST_OPENGL
        const std::string source = vulkan ? with_vulkan_preamble(shader.body) : with_glsl_preamble(shader.body);
#else
        const std::string source = with_vulkan_preamble(shader.body);
#endif

        shaderc::Compiler compiler;
        shaderc::CompileOptions options;
        // shaderc offers OpenGL 4.5 as its only OpenGL environment version; the sources are 4.30 GLSL.
        if (vulkan) {
            options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
        } else {
            options.SetTargetEnvironment(shaderc_target_env_opengl, shaderc_env_version_opengl_4_5);
        }
        const shaderc::SpvCompilationResult result =
            compiler.CompileGlslToSpv(source, shader.kind, shader.name.c_str(), options);
        EXPECT_EQ(result.GetCompilationStatus(), shaderc_compilation_status_success)
            << "shader " << shader.name << " (" << (vulkan ? "Vulkan 1.3" : "OpenGL 4.5") << ") failed:\n"
            << result.GetErrorMessage() << "\n--- source ---\n"
            << ShaderSource::numbered(source);
    }
};

#ifdef VAT_TEST_OPENGL
TEST_P(ShaderCompile, OpenGL) { compile(Target::OpenGL); }
#endif
TEST_P(ShaderCompile, Vulkan) { compile(Target::Vulkan); }

INSTANTIATE_TEST_SUITE_P(AllShaders, ShaderCompile, ::testing::ValuesIn(all_shaders()), test_name);

} // namespace
