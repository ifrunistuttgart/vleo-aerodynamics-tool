#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "backend.h"
#include "device.h"
#include "device_factory.h"
#ifdef VAT_TEST_OPENGL
#include "glfw_opengl_context.h"
#endif

using namespace vat::gpu;

namespace {

template <class T> std::span<const std::byte> bytes_of(const std::vector<T>& values) {
    return std::as_bytes(std::span<const T>(values));
}

template <class T> std::span<const std::byte> bytes_of(const T& value) {
    return std::as_bytes(std::span<const T, 1>(&value, 1));
}

void set_env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value); // an empty value removes the variable
#else
    if (*value == '\0') {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

/** @brief True if colour and depth targets support `samples` samples. */
bool supports_msaa(const IDevice& device, uint32_t samples) {
    const Limits limits = device.limits();
    return limits.max_color_samples >= samples && limits.max_depth_samples >= samples;
}

/** Skips the current test unless the device supports `samples`x MSAA. */
#define SKIP_UNLESS_MSAA(device, samples)                                                                              \
    do {                                                                                                               \
        if (!supports_msaa((device), (samples))) {                                                                     \
            GTEST_SKIP() << (samples) << "x MSAA not supported";                                                       \
        }                                                                                                              \
    } while (false)

// One vertex stage for every render test: position (slot 0) and a per-vertex id (slot 1).
constexpr const char* k_vertex_glsl = R"GLSL(
layout(location = 0) in vec3 a_pos;
layout(location = 1) in uint a_id;
layout(location = 0) flat out uint v_id;
void main() {
    v_id = a_id;
    gl_Position = vec4(a_pos, 1.0);
}
)GLSL";

constexpr const char* k_fragment_glsl = R"GLSL(
layout(location = 0) flat in uint v_id;
layout(location = 0) out vec4 o_color;
VAT_PUSH Push { float u_green; };
void main() { o_color = vec4(float(v_id), u_green, 0.0, 1.0); }
)GLSL";

constexpr const char* k_point_vertex_glsl = R"GLSL(
layout(location = 0) in vec3 a_pos;
void main() {
    gl_PointSize = 1.0;
    gl_Position = vec4(a_pos, 1.0);
}
)GLSL";

constexpr const char* k_point_fragment_glsl = R"GLSL(
layout(location = 0) out vec4 o_color;
void main() { o_color = vec4(1.0, 0.0, 0.0, 1.0); }
)GLSL";

constexpr const char* k_compute_glsl = R"GLSL(
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer Out { uint data[]; };
layout(std140, binding = 1) uniform Params { uint u_scale; };
VAT_PUSH Push { uint u_offset; };
void main() {
    uint i = gl_GlobalInvocationID.x;
    data[i] = i * u_scale + u_offset;
}
)GLSL";

struct Vertices {
    std::vector<float> positions; // xyz per vertex
    std::vector<uint32_t> ids;
};

// Two CCW triangles covering the lower half (y in [-1, 0]) of the viewport, all with `id`.
Vertices lower_half_quad(uint32_t id, float z = 0.0f) {
    return {{-1, -1, z, 1, -1, z, 1, 0, z, -1, -1, z, 1, 0, z, -1, 0, z}, std::vector<uint32_t>(6, id)};
}

class DeviceTest : public ::testing::TestWithParam<Backend> {
protected:
    void SetUp() override { device = create_device(GetParam()); }

    GraphicsPipelineDesc triangle_pipeline(CompareOp compare, uint32_t samples = 1) const {
        GraphicsPipelineDesc desc;
        desc.vertex_glsl = k_vertex_glsl;
        desc.fragment_glsl = k_fragment_glsl;
        desc.inputs = {{0, 0, VertexFormat::Float3}, {1, 1, VertexFormat::UInt1}};
        desc.color_formats = {Format::RGBA32F};
        desc.depth_compare = compare;
        desc.samples = samples;
        desc.push_constant_bytes = 4;
        return desc;
    }

    std::unique_ptr<ITexture> color_target(uint32_t width, uint32_t height, uint32_t samples = 1) const {
        return device->create_texture({width, height, Format::RGBA32F, samples, RenderTarget | Sampled});
    }

    std::unique_ptr<ITexture> depth_target(uint32_t width, uint32_t height, uint32_t samples = 1) const {
        return device->create_texture({width, height, Format::Depth, samples, DepthTarget});
    }

    // Draws `ranges` ({first, count}) of the vertices in one pass with the given pipeline.
    void draw_ranges(IGraphicsPipeline& pipeline, const Vertices& vertices, ITexture& color, ITexture& depth,
                     const std::vector<std::pair<uint32_t, uint32_t>>& ranges, ITexture* resolve = nullptr,
                     float green = 0.0f) {
        auto position_buffer = device->create_buffer({vertices.positions.size() * sizeof(float), BufferUsage::Vertex},
                                                     bytes_of(vertices.positions));
        auto id_buffer = device->create_buffer({vertices.ids.size() * sizeof(uint32_t), BufferUsage::Vertex},
                                               bytes_of(vertices.ids));
        std::array<IBuffer*, 2> buffers = {position_buffer.get(), id_buffer.get()};

        RenderPassDesc pass;
        pass.color = {&color};
        pass.depth = &depth;
        if (resolve != nullptr) {
            pass.resolve = {resolve};
        }
        auto commands = device->begin();
        commands->begin_render_pass(pass);
        commands->bind_pipeline(pipeline);
        commands->bind_vertex_buffers(buffers);
        commands->push_constants(bytes_of(green));
        for (const auto& [first, count] : ranges) {
            commands->draw(first, count);
        }
        commands->end_render_pass();
        device->submit_and_wait(*commands);
    }

    std::unique_ptr<IDevice> device;
};

float texel(const std::vector<float>& image, uint32_t width, uint32_t column, uint32_t row, uint32_t channel) {
    return image[(row * width + column) * 4 + channel];
}

} // namespace

TEST_P(DeviceTest, ReportsItsBackendAndSaneLimits) {
    EXPECT_EQ(device->backend(), GetParam());
    const Limits limits = device->limits();
    EXPECT_GE(limits.max_texture_size, 1024u);
    EXPECT_GE(limits.max_color_samples, 1u);
    EXPECT_GE(limits.max_depth_samples, 1u);
    EXPECT_EQ(device->clip_correction(), glm::mat4(1.0f));
}

TEST_P(DeviceTest, BufferUploadReadBackRoundTrip) {
    std::vector<uint32_t> data(16);
    std::iota(data.begin(), data.end(), 100u);
    auto buffer = device->create_buffer({data.size() * 4, BufferUsage::Storage, true}, bytes_of(data));
    EXPECT_EQ(buffer->size(), data.size() * 4);

    std::vector<uint32_t> out(16, 0);
    device->read_back(*buffer, std::as_writable_bytes(std::span(out)));
    EXPECT_EQ(out, data);

    // Partial upload in the middle, partial read back.
    const std::array<uint32_t, 2> patch = {7u, 9u};
    buffer->upload(std::as_bytes(std::span(patch)), 4 * 4);
    std::vector<uint32_t> head(8, 0);
    device->read_back(*buffer, std::as_writable_bytes(std::span(head)));
    EXPECT_EQ(head, (std::vector<uint32_t>{100, 101, 102, 103, 7, 9, 106, 107}));
}

TEST_P(DeviceTest, BufferRangeChecks) {
    auto buffer = device->create_buffer({16, BufferUsage::Storage, true});
    std::array<std::byte, 8> eight{};
    EXPECT_THROW(buffer->upload(eight, 12), std::out_of_range);
    std::array<std::byte, 32> big{};
    EXPECT_THROW(device->read_back(*buffer, big), std::out_of_range);
}

TEST_P(DeviceTest, PushConstantBindingIsReserved) {
    static_assert(k_push_constant_binding == 15);
    auto buffer = device->create_buffer({16, BufferUsage::Storage});
    auto pipeline = device->create_pipeline(ComputePipelineDesc{k_compute_glsl, 4});
    auto commands = device->begin();
    Bindings bindings;
    bindings.storage_buffers = {{k_push_constant_binding, buffer.get()}};
    EXPECT_THROW(commands->bind(bindings), std::invalid_argument);
    EXPECT_THROW(commands->dispatch(*pipeline, bindings, {}, 1), std::invalid_argument);
    bindings = {};
    bindings.uniform_buffers = {{k_push_constant_binding, buffer.get()}};
    EXPECT_THROW(commands->bind(bindings), std::invalid_argument);
    auto texture = color_target(1, 1);
    bindings = {};
    bindings.sampled_textures = {{k_push_constant_binding, texture.get()}};
    EXPECT_THROW(commands->bind(bindings), std::invalid_argument);
    device->submit_and_wait(*commands);
}

TEST_P(DeviceTest, UploadAndReadBackAreRejectedWhileACommandListIsOpen) {
    auto buffer = device->create_buffer({16, BufferUsage::Storage, true});
    auto texture = color_target(1, 1);
    std::array<std::byte, 16> bytes{};
    {
        auto commands = device->begin();
        EXPECT_THROW(buffer->upload(bytes), std::logic_error);
        EXPECT_THROW(device->read_back(*buffer, bytes), std::logic_error);
        EXPECT_THROW(device->read_back(*texture), std::logic_error);
        device->submit_and_wait(*commands);
        // Submitted: allowed again even though the list object is still alive.
        EXPECT_NO_THROW(buffer->upload(bytes));
        EXPECT_NO_THROW(device->read_back(*buffer, bytes));
        EXPECT_NO_THROW(device->read_back(*texture));
    }
}

TEST_P(DeviceTest, DestroyingAnUnsubmittedCommandListClosesIt) {
    auto buffer = device->create_buffer({16, BufferUsage::Storage, true});
    std::array<std::byte, 16> bytes{};
    {
        auto first = device->begin();
        auto second = device->begin();
        second.reset();
        EXPECT_THROW(buffer->upload(bytes), std::logic_error); // first is still open
    }
    EXPECT_NO_THROW(buffer->upload(bytes));
    EXPECT_NO_THROW(device->read_back(*buffer, bytes));
}

TEST_P(DeviceTest, SamplePositionsAreStableAcrossCalls) {
    SKIP_UNLESS_MSAA(*device, 4);
    EXPECT_EQ(device->sample_positions(4), device->sample_positions(4));
}

TEST_P(DeviceTest, ClearBufferSetsEveryWord) {
    std::vector<uint32_t> data(32, 1u);
    auto buffer = device->create_buffer({data.size() * 4, BufferUsage::Storage, true}, bytes_of(data));
    auto commands = device->begin();
    commands->clear_buffer(*buffer, 0xDEADBEEFu);
    device->submit_and_wait(*commands);

    std::vector<uint32_t> out(32, 0);
    device->read_back(*buffer, std::as_writable_bytes(std::span(out)));
    EXPECT_TRUE(std::all_of(out.begin(), out.end(), [](uint32_t v) { return v == 0xDEADBEEFu; }));

    commands = device->begin();
    commands->clear_buffer(*buffer);
    device->submit_and_wait(*commands);
    device->read_back(*buffer, std::as_writable_bytes(std::span(out)));
    EXPECT_TRUE(std::all_of(out.begin(), out.end(), [](uint32_t v) { return v == 0u; }));
}

TEST_P(DeviceTest, ComputeDispatchWithStorageUniformAndPushConstants) {
    auto output = device->create_buffer({64 * 4, BufferUsage::Storage, true});
    const uint32_t scale = 3;
    auto params = device->create_buffer({16, BufferUsage::Uniform}, {});
    params->upload(bytes_of(scale));
    auto pipeline = device->create_pipeline(ComputePipelineDesc{k_compute_glsl, 4});

    Bindings bindings;
    bindings.storage_buffers = {{0, output.get()}};
    bindings.uniform_buffers = {{1, params.get()}};
    const uint32_t offset = 1000;
    auto commands = device->begin();
    commands->dispatch(*pipeline, bindings, bytes_of(offset), 1);
    device->submit_and_wait(*commands);

    std::vector<uint32_t> out(64, 0);
    device->read_back(*output, std::as_writable_bytes(std::span(out)));
    for (uint32_t i = 0; i < 64; ++i) {
        ASSERT_EQ(out[i], i * scale + offset) << "invocation " << i;
    }
}

TEST_P(DeviceTest, RenderToTargetReadsBackBottomRowFirst) {
    constexpr uint32_t size = 4;
    auto pipeline = device->create_pipeline(triangle_pipeline(CompareOp::Less));
    auto color = color_target(size, size);
    auto depth = depth_target(size, size);
    const Vertices quad = lower_half_quad(1);
    draw_ranges(*pipeline, quad, *color, *depth, {{0, 6}}, nullptr, 0.5f);

    const std::vector<float> image = device->read_back(*color);
    ASSERT_EQ(image.size(), size_t{size * size * 4});
    for (uint32_t column = 0; column < size; ++column) {
        for (uint32_t row : {0u, 1u}) { // the lower half is in the first rows
            EXPECT_EQ(texel(image, size, column, row, 0), 1.0f) << column << "," << row;
            EXPECT_EQ(texel(image, size, column, row, 1), 0.5f);
            EXPECT_EQ(texel(image, size, column, row, 3), 1.0f);
        }
        for (uint32_t row : {2u, 3u}) {
            EXPECT_EQ(texel(image, size, column, row, 3), 0.0f) << column << "," << row;
        }
    }
}

TEST_P(DeviceTest, RenderClearsToTheGivenColor) {
    constexpr uint32_t size = 2;
    auto pipeline = device->create_pipeline(triangle_pipeline(CompareOp::Less));
    auto color = color_target(size, size);
    auto depth = depth_target(size, size);

    RenderPassDesc pass;
    pass.color = {color.get()};
    pass.depth = depth.get();
    pass.clear_color = glm::vec4(0.25f, 0.5f, 0.75f, 1.0f);
    auto commands = device->begin();
    commands->begin_render_pass(pass);
    commands->end_render_pass();
    device->submit_and_wait(*commands);

    const std::vector<float> image = device->read_back(*color);
    for (uint32_t i = 0; i < size * size; ++i) {
        EXPECT_EQ(image[4 * i + 0], 0.25f);
        EXPECT_EQ(image[4 * i + 1], 0.5f);
        EXPECT_EQ(image[4 * i + 2], 0.75f);
        EXPECT_EQ(image[4 * i + 3], 1.0f);
    }
}

TEST_P(DeviceTest, DepthLessRejectsEqualDepthAndLessEqualAccepts) {
    constexpr uint32_t size = 4;
    // The same triangles twice: ids 1, then ids 2 at exactly the same depth.
    Vertices quad = lower_half_quad(1);
    const Vertices again = lower_half_quad(2);
    quad.positions.insert(quad.positions.end(), again.positions.begin(), again.positions.end());
    quad.ids.insert(quad.ids.end(), again.ids.begin(), again.ids.end());

    for (const auto& [compare, expected_id] :
         {std::pair{CompareOp::Less, 1.0f}, std::pair{CompareOp::LessEqual, 2.0f}}) {
        auto pipeline = device->create_pipeline(triangle_pipeline(compare));
        auto color = color_target(size, size);
        auto depth = depth_target(size, size);
        draw_ranges(*pipeline, quad, *color, *depth, {{0, 6}, {6, 6}});
        const std::vector<float> image = device->read_back(*color);
        EXPECT_EQ(texel(image, size, 1, 0, 0), expected_id) << (compare == CompareOp::Less ? "Less" : "LessEqual");
    }
}

TEST_P(DeviceTest, DepthTestHidesTheFartherTriangle) {
    constexpr uint32_t size = 4;
    // Near (id 1, z = -0.5) first, far (id 2, z = 0.5) second: the far one must lose.
    Vertices scene = lower_half_quad(1, -0.5f);
    const Vertices far = lower_half_quad(2, 0.5f);
    scene.positions.insert(scene.positions.end(), far.positions.begin(), far.positions.end());
    scene.ids.insert(scene.ids.end(), far.ids.begin(), far.ids.end());
    auto pipeline = device->create_pipeline(triangle_pipeline(CompareOp::Less));
    auto color = color_target(size, size);
    auto depth = depth_target(size, size);
    draw_ranges(*pipeline, scene, *color, *depth, {{0, 6}, {6, 6}});
    EXPECT_EQ(texel(device->read_back(*color), size, 2, 1, 0), 1.0f);
}

TEST_P(DeviceTest, BackFacesAreCulledWhenRequested) {
    constexpr uint32_t size = 4;
    Vertices clockwise = lower_half_quad(1);
    // Swap the last two vertices of each triangle: clockwise, so back facing.
    for (size_t tri = 0; tri < 2; ++tri) {
        for (size_t c = 0; c < 3; ++c) {
            std::swap(clockwise.positions[(3 * tri + 1) * 3 + c], clockwise.positions[(3 * tri + 2) * 3 + c]);
        }
    }
    auto color = color_target(size, size);
    auto depth = depth_target(size, size);

    auto culling = device->create_pipeline(triangle_pipeline(CompareOp::Less));
    draw_ranges(*culling, clockwise, *color, *depth, {{0, 6}});
    EXPECT_EQ(texel(device->read_back(*color), size, 1, 0, 3), 0.0f);

    GraphicsPipelineDesc both_sides = triangle_pipeline(CompareOp::Less);
    both_sides.cull_back = false;
    auto not_culling = device->create_pipeline(both_sides);
    draw_ranges(*not_culling, clockwise, *color, *depth, {{0, 6}});
    EXPECT_EQ(texel(device->read_back(*color), size, 1, 0, 3), 1.0f);
}

TEST_P(DeviceTest, PointTopologyWritesOnePixel) {
    constexpr uint32_t size = 4;
    GraphicsPipelineDesc desc;
    desc.vertex_glsl = k_point_vertex_glsl;
    desc.fragment_glsl = k_point_fragment_glsl;
    desc.inputs = {{0, 0, VertexFormat::Float3}};
    desc.topology = Topology::Points;
    desc.color_formats = {Format::RGBA32F};
    auto pipeline = device->create_pipeline(desc);
    auto color = color_target(size, size);
    auto depth = depth_target(size, size);

    // The centre of pixel (column 1, row 2) in NDC.
    const std::vector<float> point = {-0.25f, 0.25f, 0.0f};
    auto buffer = device->create_buffer({point.size() * 4, BufferUsage::Vertex}, bytes_of(point));
    std::array<IBuffer*, 1> buffers = {buffer.get()};
    RenderPassDesc pass;
    pass.color = {color.get()};
    pass.depth = depth.get();
    auto commands = device->begin();
    commands->begin_render_pass(pass);
    commands->bind_pipeline(*pipeline);
    commands->bind_vertex_buffers(buffers);
    commands->draw(0, 1);
    commands->end_render_pass();
    device->submit_and_wait(*commands);

    const std::vector<float> image = device->read_back(*color);
    int written = 0;
    for (uint32_t row = 0; row < size; ++row) {
        for (uint32_t column = 0; column < size; ++column) {
            if (texel(image, size, column, row, 3) != 0.0f) {
                ++written;
                EXPECT_EQ(column, 1u);
                EXPECT_EQ(row, 2u);
            }
        }
    }
    EXPECT_EQ(written, 1);
}

TEST_P(DeviceTest, MsaaResolveGivesTheCoverageWeightedAverage) {
    const uint32_t samples = 4;
    SKIP_UNLESS_MSAA(*device, samples);
    const std::vector<glm::vec2> offsets = device->sample_positions(samples);
    ASSERT_EQ(offsets.size(), size_t{samples});
    float covered = 0;
    for (const glm::vec2& offset : offsets) {
        EXPECT_GE(offset.x, -0.5f);
        EXPECT_LE(offset.x, 0.5f);
        EXPECT_GE(offset.y, -0.5f);
        EXPECT_LE(offset.y, 0.5f);
        ASSERT_NE(offset.y, 0.0f);
        covered += offset.y < 0.0f ? 1.0f : 0.0f; // the quad covers the lower half of the pixel
    }
    ASSERT_GT(covered, 0.0f);
    ASSERT_LT(covered, static_cast<float>(samples));
    const float coverage = covered / static_cast<float>(samples);

    auto pipeline = device->create_pipeline(triangle_pipeline(CompareOp::Less, samples));
    auto multisampled = color_target(1, 1, samples);
    auto depth = depth_target(1, 1, samples);
    auto resolved = color_target(1, 1);
    draw_ranges(*pipeline, lower_half_quad(1), *multisampled, *depth, {{0, 6}}, resolved.get(), 0.5f);

    const std::vector<float> image = device->read_back(*resolved);
    ASSERT_EQ(image.size(), 4u);
    EXPECT_NEAR(image[0], coverage * 1.0f, 1e-6f);
    EXPECT_NEAR(image[1], coverage * 0.5f, 1e-6f);
    EXPECT_NEAR(image[3], coverage, 1e-6f);
}

TEST_P(DeviceTest, SamplePositionsOfOneSampleAreTheCentre) {
    const std::vector<glm::vec2> offsets = device->sample_positions(1);
    ASSERT_EQ(offsets.size(), 1u);
    EXPECT_EQ(offsets[0], glm::vec2(0.0f));
}

TEST_P(DeviceTest, TextureAboveTheLimitThrowsOutOfMemory) {
    const uint32_t too_big = device->limits().max_texture_size + 1;
    EXPECT_THROW(device->create_texture({too_big, 1, Format::RGBA32F, 1, RenderTarget}), OutOfMemory);
    EXPECT_THROW(device->create_texture({1, too_big, Format::Depth, 1, DepthTarget}), OutOfMemory);
}

TEST_P(DeviceTest, AbsurdBufferThrowsOutOfMemory) {
    EXPECT_THROW(device->create_buffer({size_t{1} << 63, BufferUsage::Storage}), OutOfMemory);
}

TEST_P(DeviceTest, InvalidTextureDescriptionsAreRejected) {
    EXPECT_THROW(device->create_texture({0, 4, Format::RGBA32F, 1, RenderTarget}), std::invalid_argument);
    EXPECT_THROW(device->create_texture({4, 4, Format::Depth, 1, RenderTarget}), std::invalid_argument);
    EXPECT_THROW(device->create_texture({4, 4, Format::RGBA32F, 1, DepthTarget}), std::invalid_argument);
}

TEST_P(DeviceTest, RenderPassRejectsMismatchedTargets) {
    auto color = color_target(16, 16);
    auto small_color = color_target(8, 8);
    auto depth = depth_target(16, 16);
    auto small_depth = depth_target(8, 8);
    auto commands = device->begin();

    RenderPassDesc sizes;
    sizes.color = {color.get(), small_color.get()};
    sizes.depth = depth.get();
    EXPECT_THROW(commands->begin_render_pass(sizes), std::invalid_argument);

    RenderPassDesc depth_size;
    depth_size.color = {color.get()};
    depth_size.depth = small_depth.get();
    EXPECT_THROW(commands->begin_render_pass(depth_size), std::invalid_argument);

    RenderPassDesc nothing;
    EXPECT_THROW(commands->begin_render_pass(nothing), std::invalid_argument);
}

TEST_P(DeviceTest, RenderPassRejectsNullTargets) {
    auto color = color_target(16, 16);
    auto commands = device->begin();

    RenderPassDesc null_color;
    null_color.color = {color.get(), nullptr};
    EXPECT_THROW(commands->begin_render_pass(null_color), std::invalid_argument);

    RenderPassDesc null_resolve;
    null_resolve.color = {color.get()};
    null_resolve.resolve = {nullptr};
    EXPECT_THROW(commands->begin_render_pass(null_resolve), std::invalid_argument);
}

TEST_P(DeviceTest, CheckRenderTargetsAcceptsTheConfigurationsOfTheAlgorithms) {
    // Depth only (BinaryShader, CoP).
    for (const uint32_t samples : {1u, 4u}) {
        if (!supports_msaa(*device, samples)) {
            continue;
        }
        auto depth = depth_target(16, 16, samples);
        RenderPassDesc depth_only;
        depth_only.depth = depth.get();
        EXPECT_NO_THROW(device->check_render_targets(depth_only)) << samples << " samples";
    }
    // Colour targets and depth, with and without resolve (pixel path).
    for (const uint32_t samples : {1u, 4u}) {
        if (!supports_msaa(*device, samples)) {
            continue;
        }
        auto color0 = color_target(16, 16, samples);
        auto color1 = color_target(16, 16, samples);
        auto depth = depth_target(16, 16, samples);
        RenderPassDesc pass;
        pass.color = {color0.get(), color1.get()};
        pass.depth = depth.get();
        EXPECT_NO_THROW(device->check_render_targets(pass)) << samples << " samples";
        if (samples > 1) {
            auto resolve0 = color_target(16, 16);
            auto resolve1 = color_target(16, 16);
            pass.resolve = {resolve0.get(), resolve1.get()};
            EXPECT_NO_THROW(device->check_render_targets(pass)) << samples << " samples with resolve";
            EXPECT_NO_THROW(device->check_render_targets(pass)) << "second (cached) call";
        }
    }
}

TEST_P(DeviceTest, CheckRenderTargetsRejectsInconsistentDescriptions) {
    auto color = color_target(16, 16);
    auto small_color = color_target(8, 8);
    auto depth = depth_target(16, 16);
    auto small_depth = depth_target(8, 8);

    RenderPassDesc sizes;
    sizes.color = {color.get(), small_color.get()};
    sizes.depth = depth.get();
    EXPECT_THROW(device->check_render_targets(sizes), std::invalid_argument);

    RenderPassDesc depth_size;
    depth_size.color = {color.get()};
    depth_size.depth = small_depth.get();
    EXPECT_THROW(device->check_render_targets(depth_size), std::invalid_argument);

    RenderPassDesc nothing;
    EXPECT_THROW(device->check_render_targets(nothing), std::invalid_argument);

    RenderPassDesc null_color;
    null_color.color = {color.get(), nullptr};
    EXPECT_THROW(device->check_render_targets(null_color), std::invalid_argument);

    RenderPassDesc resolve_count;
    resolve_count.color = {color.get()};
    resolve_count.resolve = {small_color.get(), small_color.get()};
    EXPECT_THROW(device->check_render_targets(resolve_count), std::invalid_argument);
}

TEST_P(DeviceTest, CheckRenderTargetsIsAllowedWhileACommandListIsOpen) {
    auto color = color_target(16, 16);
    auto depth = depth_target(16, 16);
    RenderPassDesc pass;
    pass.color = {color.get()};
    pass.depth = depth.get();
    auto commands = device->begin();
    commands->begin_render_pass(pass);
    EXPECT_NO_THROW(device->check_render_targets(pass));
    commands->end_render_pass();
    device->submit_and_wait(*commands);
}

TEST_P(DeviceTest, BrokenShadersThrowShaderError) {
    EXPECT_THROW(device->create_pipeline(ComputePipelineDesc{"this is not glsl", 0}), ShaderError);

    GraphicsPipelineDesc broken = triangle_pipeline(CompareOp::Less);
    broken.fragment_glsl = "void main() { undeclared_identifier = 1.0; }";
    try {
        device->create_pipeline(broken);
        FAIL() << "expected ShaderError";
    } catch (const ShaderError& error) {
        EXPECT_NE(std::string(error.what()).find("undeclared_identifier"), std::string::npos) << error.what();
    }

    broken = triangle_pipeline(CompareOp::Less);
    broken.vertex_glsl = "void main() { gl_Position = vec4(0.0) }"; // missing semicolon
    EXPECT_THROW(device->create_pipeline(broken), ShaderError);
}

TEST_P(DeviceTest, SeveralDevicesAreIndependent) {
    auto other = create_device(GetParam());
    std::vector<uint32_t> data(4, 5u);
    auto first = device->create_buffer({16, BufferUsage::Storage, true}, bytes_of(data));
    data.assign(4, 6u);
    auto second = other->create_buffer({16, BufferUsage::Storage, true}, bytes_of(data));
    std::vector<uint32_t> a(4);
    std::vector<uint32_t> b(4);
    device->read_back(*first, std::as_writable_bytes(std::span(a)));
    other->read_back(*second, std::as_writable_bytes(std::span(b)));
    EXPECT_EQ(a, std::vector<uint32_t>(4, 5u));
    EXPECT_EQ(b, std::vector<uint32_t>(4, 6u));
    second.reset(); // resources go before their device
}

#ifdef VAT_TEST_OPENGL
namespace {

// A device of the OpenGL backend together with its context handle.
struct GlDeviceWithWindow {
    std::unique_ptr<IDevice> device;
    GLFWwindow* window;
};

GlDeviceWithWindow make_gl_device() {
    auto device = create_device(Backend::OpenGL);
    // A new device leaves the caller's context current, so learn its window from inside a command list.
    auto commands = device->begin();
    GLFWwindow* window = glfwGetCurrentContext();
    device->submit_and_wait(*commands);
    return {std::move(device), window};
}

std::unique_ptr<IBuffer> storage_buffer(IDevice& device) {
    return device.create_buffer({16, BufferUsage::Storage, true});
}

std::vector<uint32_t> words_of(IDevice& device, const IBuffer& buffer) {
    std::vector<uint32_t> out(4);
    device.read_back(buffer, std::as_writable_bytes(std::span(out)));
    return out;
}

} // namespace

TEST(GlContextScopingTest, ConstructionLeavesThePreviousContextCurrent) {
    auto a = make_gl_device();
    for (GLFWwindow* previous : {a.window, static_cast<GLFWwindow*>(nullptr)}) {
        glfwMakeContextCurrent(previous);
        auto created = make_gl_device();
        EXPECT_EQ(glfwGetCurrentContext(), previous);
        auto buffer = storage_buffer(*created.device);
        EXPECT_EQ(words_of(*created.device, *buffer).size(), 4u);
        EXPECT_EQ(glfwGetCurrentContext(), previous);
    }
}

TEST(GlContextScopingTest, SubmitRestoresThePreviousContext) {
    auto a = make_gl_device();
    auto b = make_gl_device();
    auto buffer = storage_buffer(*a.device);
    vat::gl::GlfwOpenGLContext sentinel(16, 16, "sentinel", false);
    for (GLFWwindow* previous : {sentinel.window(), b.window}) {
        glfwMakeContextCurrent(previous);
        auto commands = a.device->begin();
        EXPECT_EQ(glfwGetCurrentContext(), a.window);
        commands->clear_buffer(*buffer, 3u);
        EXPECT_EQ(glfwGetCurrentContext(), a.window);
        a.device->submit_and_wait(*commands);
        EXPECT_EQ(glfwGetCurrentContext(), previous);
        commands.reset();
        EXPECT_EQ(glfwGetCurrentContext(), previous);
        EXPECT_EQ(words_of(*a.device, *buffer), std::vector<uint32_t>(4, 3u));
        EXPECT_EQ(glfwGetCurrentContext(), previous);
    }
    glfwMakeContextCurrent(nullptr);
}

TEST(GlContextScopingTest, DestroyingAnUnsubmittedListRestoresThePreviousContext) {
    auto a = make_gl_device();
    auto b = make_gl_device();
    for (GLFWwindow* previous : {b.window, static_cast<GLFWwindow*>(nullptr)}) {
        glfwMakeContextCurrent(previous);
        {
            auto first = a.device->begin();
            auto second = a.device->begin();
            // Closing out of order still restores exactly the context from before the first begin().
            first.reset();
            EXPECT_EQ(glfwGetCurrentContext(), a.window);
        }
        EXPECT_EQ(glfwGetCurrentContext(), previous);
    }
}

TEST(GlContextScopingTest, ListSurvivesAnotherDeviceBeingUsedInBetween) {
    auto a = make_gl_device();
    auto b = make_gl_device();
    vat::gl::GlfwOpenGLContext sentinel(16, 16, "sentinel", false);
    auto first = storage_buffer(*a.device);
    auto second = storage_buffer(*a.device);
    auto other = storage_buffer(*b.device);

    glfwMakeContextCurrent(sentinel.window());
    auto commands = a.device->begin();
    commands->clear_buffer(*first, 7u);
    glfwMakeContextCurrent(b.window); // the caller switches to device B and leaves its context current
    words_of(*b.device, *other);
    EXPECT_EQ(glfwGetCurrentContext(), b.window);
    commands->clear_buffer(*second, 9u); // must still run in A's context
    EXPECT_EQ(glfwGetCurrentContext(), a.window);
    a.device->submit_and_wait(*commands);
    EXPECT_EQ(glfwGetCurrentContext(), sentinel.window());
    EXPECT_EQ(words_of(*a.device, *first), std::vector<uint32_t>(4, 7u));
    EXPECT_EQ(words_of(*a.device, *second), std::vector<uint32_t>(4, 9u));
}

TEST(GlContextScopingTest, DeviceCallsKeepAnAlreadyCurrentContextAndRestoreOthers) {
    auto a = make_gl_device();
    auto b = make_gl_device();
    auto buffer = storage_buffer(*a.device);
    glfwMakeContextCurrent(a.window);
    a.device->limits();
    EXPECT_EQ(glfwGetCurrentContext(), a.window);
    EXPECT_EQ(words_of(*a.device, *buffer).size(), 4u);
    EXPECT_EQ(glfwGetCurrentContext(), a.window);
    glfwMakeContextCurrent(b.window);
    a.device->limits();
    EXPECT_EQ(glfwGetCurrentContext(), b.window);
}
#endif

INSTANTIATE_TEST_SUITE_P(Backends, DeviceTest, ::testing::ValuesIn(available_backends()),
                         [](const ::testing::TestParamInfo<Backend>& info) { return to_string(info.param); });
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(DeviceTest);

namespace {

// Restores the process-wide backend selection after each test.
class BackendSelectionTest : public ::testing::Test {
protected:
    void SetUp() override { reset(); }
    void TearDown() override { reset(); }
    static void reset() {
        clear_default_backend();
        set_env("VAT_GPU_BACKEND", "");
    }
};

} // namespace

TEST_F(BackendSelectionTest, ParsesNamesCaseInsensitively) {
    EXPECT_EQ(parse_backend("opengl"), Backend::OpenGL);
    EXPECT_EQ(parse_backend("OpenGL"), Backend::OpenGL);
    EXPECT_EQ(parse_backend("VULKAN"), Backend::Vulkan);
    EXPECT_EQ(parse_backend("vulkan"), Backend::Vulkan);
    EXPECT_FALSE(parse_backend("").has_value());
    EXPECT_FALSE(parse_backend("directx").has_value());
}

TEST_F(BackendSelectionTest, DefaultsToOpenGL) { EXPECT_EQ(default_backend(), Backend::OpenGL); }

TEST_F(BackendSelectionTest, EnvironmentVariableSelectsTheBackend) {
    set_env("VAT_GPU_BACKEND", "VuLkAn");
    EXPECT_EQ(default_backend(), Backend::Vulkan);
    set_env("VAT_GPU_BACKEND", "opengl");
    EXPECT_EQ(default_backend(), Backend::OpenGL);
    set_env("VAT_GPU_BACKEND", "metal");
    EXPECT_THROW(default_backend(), std::invalid_argument);
}

TEST_F(BackendSelectionTest, SetDefaultBackendOverridesTheEnvironmentUntilCleared) {
    set_env("VAT_GPU_BACKEND", "vulkan");
    set_default_backend(Backend::OpenGL);
    EXPECT_EQ(default_backend(), Backend::OpenGL);
    set_default_backend(Backend::Vulkan);
    EXPECT_EQ(default_backend(), Backend::Vulkan);
    set_default_backend(Backend::OpenGL);
    set_env("VAT_GPU_BACKEND", "");
    clear_default_backend();
    EXPECT_EQ(default_backend(), Backend::OpenGL);
}

TEST_F(BackendSelectionTest, OpenGlIsAvailableByDefaultBuild) {
    const std::vector<Backend> backends = available_backends();
    EXPECT_NE(std::find(backends.begin(), backends.end(), Backend::OpenGL), backends.end());
}

TEST_F(BackendSelectionTest, EveryAvailableBackendCanBeCreated) {
    for (Backend backend : available_backends()) {
        std::unique_ptr<IDevice> device;
        ASSERT_NO_THROW(device = create_device(backend)) << to_string(backend);
        ASSERT_NE(device, nullptr);
        EXPECT_EQ(device->backend(), backend);
    }
}

TEST_F(BackendSelectionTest, UnavailableBackendThrowsRuntimeError) {
    const std::vector<Backend> backends = available_backends();
    for (Backend backend : {Backend::OpenGL, Backend::Vulkan}) {
        if (std::find(backends.begin(), backends.end(), backend) == backends.end()) {
            try {
                create_device(backend);
                FAIL() << to_string(backend) << " should not be available";
            } catch (const std::runtime_error& error) {
                EXPECT_NE(std::string(error.what()).find(to_string(backend)), std::string::npos) << error.what();
            }
        }
    }
}

TEST_F(BackendSelectionTest, ToStringNamesBothBackends) {
    EXPECT_EQ(to_string(Backend::OpenGL), "opengl");
    EXPECT_EQ(to_string(Backend::Vulkan), "vulkan");
}

TEST_F(BackendSelectionTest, CreateDeviceUsesTheDefaultBackend) {
    set_default_backend(Backend::OpenGL);
    auto device = create_device();
    EXPECT_EQ(device->backend(), Backend::OpenGL);
}
