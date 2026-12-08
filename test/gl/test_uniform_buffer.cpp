#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "compute_shader.h"
#include "glfw_opengl_context.h"
#include "glsl_preamble.h"
#include "memory_barrier.h"
#include "scoped_context.h"
#include "shader_storage_buffer.h"
#include "uniform_buffer.h"

using namespace vat::gl;

namespace {

class UniformBufferTest : public ::testing::Test {
protected:
    UniformBufferTest() : context(64, 64, "UniformBuffer test", false), current(context) {}

    GlfwOpenGLContext context;
    ScopedCurrentContext current;
};

TEST_F(UniformBufferTest, RoundTripThroughComputeShader) {
    ComputeShader shader(with_glsl_preamble(R"GLSL(
layout(local_size_x = 1) in;
layout(std140, binding = 1) uniform Data { uvec4 words; };
layout(std430, binding = 0) buffer Out { uint values[]; };
void main() { values[0] = words.x; values[1] = words.y; values[2] = words.z; values[3] = words.w; }
)GLSL"));

    const UniformBuffer ubo(4 * sizeof(std::uint32_t));
    const std::array<std::uint32_t, 4> initial{1, 2, 3, 4};
    ubo.upload(std::as_bytes(std::span(initial)));
    // Partial update at an offset.
    const std::uint32_t replaced = 42;
    ubo.upload(std::as_bytes(std::span(&replaced, 1)), 2 * sizeof(std::uint32_t));

    const ShaderStorageBuffer out(4 * sizeof(std::uint32_t));
    out.bind_base(0);
    ubo.bind_base(1);
    shader.bind();
    shader.dispatch(1);
    memory_barrier(Barrier::ShaderStorage | Barrier::BufferUpdate);
    shader.unbind();

    std::vector<std::uint32_t> read(4);
    out.read_back(std::span<std::uint32_t>(read));
    EXPECT_EQ(read, (std::vector<std::uint32_t>{1, 2, 42, 4}));
}

TEST_F(UniformBufferTest, ConstructWithInitialData) {
    const std::array<std::uint32_t, 4> initial{5, 6, 7, 8};
    const UniformBuffer ubo(std::as_bytes(std::span(initial)));
    EXPECT_EQ(ubo.get_size_bytes(), sizeof(initial));
}

TEST_F(UniformBufferTest, UploadBeyondSizeThrows) {
    const UniformBuffer ubo(16);
    const std::array<std::byte, 8> data{};
    EXPECT_THROW(ubo.upload(data, 12), std::out_of_range);
}

TEST_F(UniformBufferTest, MoveTransfersOwnership) {
    UniformBuffer source(16);
    const unsigned int id = source.get_buffer_id();
    ASSERT_NE(id, 0u);
    const UniformBuffer moved(std::move(source));
    EXPECT_EQ(moved.get_buffer_id(), id);
    EXPECT_EQ(source.get_buffer_id(), 0u); // NOLINT(bugprone-use-after-move): the state is specified
}

} // namespace
