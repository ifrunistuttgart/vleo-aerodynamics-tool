#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "gl_helpers.h"
#include "glfw_opengl_context.h"
#include "scoped_context.h"
#include "texture_2d.h"

using namespace vat::gl;

namespace {

// One hidden context per test; the textures must be destroyed before it.
class Texture2DTest : public ::testing::Test {
protected:
    Texture2DTest() : context(64, 64, "Texture2D test", false), current(context) {}

    int max_color_samples() const {
        GLint samples = 1;
        glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &samples);
        return std::max(1, static_cast<int>(samples));
    }

    GlfwOpenGLContext context;
    ScopedCurrentContext current;
};

} // namespace

TEST_F(Texture2DTest, SingleSampleUsesTexture2DTarget) {
    Texture2D texture(8, 4, GL_R32F, GL_RED, GL_FLOAT);
    ASSERT_TRUE(texture.is_valid());
    EXPECT_EQ(texture.get_target(), static_cast<unsigned int>(GL_TEXTURE_2D));
    EXPECT_FALSE(texture.is_multisample());
    EXPECT_EQ(texture.get_num_samples(), 1);
    EXPECT_EQ(texture.get_width(), 8);
    EXPECT_EQ(texture.get_height(), 4);
    EXPECT_EQ(texture.get_internal_format(), static_cast<unsigned int>(GL_R32F));
}

TEST_F(Texture2DTest, ReadBackReturnsUploadedData) {
    constexpr int width = 5;
    constexpr int height = 3;
    Texture2D texture(width, height, GL_R32F, GL_RED, GL_FLOAT);
    ASSERT_TRUE(texture.is_valid());

    std::vector<float> data(width * height);
    std::iota(data.begin(), data.end(), 1.0f);
    texture.bind();
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    GLCall(glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RED, GL_FLOAT, data.data()));
    texture.unbind();

    EXPECT_EQ(texture.read_back_float(), data);
}

TEST_F(Texture2DTest, ClearZeroesTheTexture) {
    Texture2D texture(4, 4, GL_R32F, GL_RED, GL_FLOAT);
    const std::vector<float> ones(16, 1.0f);
    texture.bind();
    GLCall(glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RED, GL_FLOAT, ones.data()));
    texture.unbind();

    texture.clear();
    EXPECT_EQ(texture.read_back_float(), std::vector<float>(16, 0.0f));
}

TEST_F(Texture2DTest, MultisampleUsesMultisampleTargetAndCannotBeReadBack) {
    const int samples = std::min(4, max_color_samples());
    if (samples < 2) {
        GTEST_SKIP() << "driver has no multisample textures";
    }
    Texture2D texture(16, 16, GL_RGBA32F, GL_RGBA, GL_FLOAT, samples);
    ASSERT_TRUE(texture.is_valid());
    EXPECT_EQ(texture.get_target(), static_cast<unsigned int>(GL_TEXTURE_2D_MULTISAMPLE));
    EXPECT_TRUE(texture.is_multisample());
    EXPECT_EQ(texture.get_num_samples(), samples);
    EXPECT_THROW((void)texture.read_back_float(), std::logic_error);
}

TEST_F(Texture2DTest, ImpossibleAllocationIsReportedNotAsserted) {
    Texture2D texture(16, 16, GL_RGBA32F, GL_RGBA, GL_FLOAT, 4096);
    EXPECT_FALSE(texture.is_valid());
    EXPECT_EQ(texture.get_texture_id(), 0u);
}

TEST_F(Texture2DTest, MoveTransfersOwnership) {
    Texture2D source(4, 4, GL_R32F, GL_RED, GL_FLOAT);
    const unsigned int id = source.get_texture_id();
    ASSERT_NE(id, 0u);

    Texture2D moved(std::move(source));
    EXPECT_EQ(moved.get_texture_id(), id);
    EXPECT_FALSE(source.is_valid()); // NOLINT(bugprone-use-after-move): the state is specified

    Texture2D assigned(2, 2, GL_R32F, GL_RED, GL_FLOAT);
    assigned = std::move(moved);
    EXPECT_EQ(assigned.get_texture_id(), id);
    EXPECT_FALSE(moved.is_valid()); // NOLINT(bugprone-use-after-move)
    EXPECT_EQ(assigned.get_width(), 4);
}
