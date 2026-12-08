#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "gsi_parameter_block.h"
#include "projected_area_gsi_model.h"
#include "sentman.h"

using vat::AeroConditions;
using vat::GlslUniform;
using vat::loads::GsiParameterBlock;

namespace {

float float_at(const std::vector<std::byte>& bytes, std::size_t member) {
    float value;
    std::memcpy(&value, bytes.data() + 4 * member, sizeof(value));
    return value;
}

} // namespace

TEST(GsiParameterBlockTest, DeclarationFollowsMemberOrderAndTypes) {
    const GsiParameterBlock block({{"u_gsi_a", 1.0f}, {"u_gsi_b", 2}});
    EXPECT_EQ(block.declaration(),
              "layout(std140, binding = 2) uniform GsiParameters\n{\n    float u_gsi_a;\n    int u_gsi_b;\n};\n");
    EXPECT_FALSE(block.empty());
}

TEST(GsiParameterBlockTest, SentmanDeclaration) {
    const vat::gsi_models::Sentman model(1, 0.9f);
    const GsiParameterBlock block(model.glsl_uniforms(AeroConditions{}));
    EXPECT_EQ(block.declaration(), "layout(std140, binding = 2) uniform GsiParameters\n{\n"
                                   "    float u_gsi_density;\n    float u_gsi_T_inf;\n"
                                   "    float u_gsi_particle_mass;\n    float u_gsi_alpha_e;\n"
                                   "    int u_gsi_temperature_ratio_method;\n};\n");
    EXPECT_EQ(block.size_bytes(), 32u);
}

TEST(GsiParameterBlockTest, PacksValuesConsecutivelyAndPadsTo16Bytes) {
    const GsiParameterBlock block({{"u_gsi_a", 1.0f}, {"u_gsi_b", 0}, {"u_gsi_c", 0.0f}});
    EXPECT_EQ(block.size_bytes(), 16u);
    const auto bytes = block.pack({{"u_gsi_a", 1.5f}, {"u_gsi_b", -7}, {"u_gsi_c", 3.25f}});
    ASSERT_EQ(bytes.size(), 16u);
    EXPECT_EQ(float_at(bytes, 0), 1.5f);
    std::int32_t as_int;
    std::memcpy(&as_int, bytes.data() + 4, sizeof(as_int));
    EXPECT_EQ(as_int, -7);
    EXPECT_EQ(float_at(bytes, 2), 3.25f);
    EXPECT_EQ(float_at(bytes, 3), 0.0f);
}

TEST(GsiParameterBlockTest, FiveMembersRoundUpTo32Bytes) {
    const std::vector<GlslUniform> five = {{"a", 1.0f}, {"b", 1.0f}, {"c", 1.0f}, {"d", 1.0f}, {"e", 1.0f}};
    const GsiParameterBlock block(five);
    EXPECT_EQ(block.size_bytes(), 32u);
    EXPECT_EQ(block.pack(five).size(), 32u);
}

TEST(GsiParameterBlockTest, MismatchThrows) {
    const GsiParameterBlock block({{"u_gsi_a", 1.0f}, {"u_gsi_b", 2}});
    EXPECT_THROW((void)block.pack({{"u_gsi_a", 1.0f}}), std::logic_error);                        // count
    EXPECT_THROW((void)block.pack({{"u_gsi_a", 1.0f}, {"u_gsi_b", 2}, {"x", 1}}), std::logic_error);
    EXPECT_THROW((void)block.pack({{"u_gsi_a", 1.0f}, {"u_gsi_c", 2}}), std::logic_error);        // name
    EXPECT_THROW((void)block.pack({{"u_gsi_b", 2}, {"u_gsi_a", 1.0f}}), std::logic_error);        // order
    EXPECT_THROW((void)block.pack({{"u_gsi_a", 1}, {"u_gsi_b", 2}}), std::logic_error);           // type
    EXPECT_THROW((void)block.pack({{"u_gsi_a", 1.0f}, {"u_gsi_b", 2.0f}}), std::logic_error);     // type
    EXPECT_NO_THROW((void)block.pack({{"u_gsi_a", 9.0f}, {"u_gsi_b", 9}}));
}

TEST(GsiParameterBlockTest, ModelWithoutParametersHasNoBlock) {
    const vat::projected_area::ProjectedArea model;
    const GsiParameterBlock block(model.glsl_uniforms(AeroConditions{}));
    EXPECT_TRUE(block.empty());
    EXPECT_TRUE(block.declaration().empty());
    EXPECT_EQ(block.size_bytes(), 0u);
    EXPECT_TRUE(block.pack({}).empty());
}
