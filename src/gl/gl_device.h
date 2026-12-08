#pragma once
#include <memory>

#include "device.h"

namespace vat::gl {

/**
 * @brief OpenGL 4.3 implementation of gpu::IDevice, built on the wrappers of this module.
 *
 * Owns one hidden GLFW window and its context. Every public method of the device and of the
 * resources, pipelines and command lists it hands out makes that context current for the
 * duration of the call and restores the previous one, so callers never deal with contexts.
 *
 * OpenGL runs commands immediately, so a command list executes while it is recorded and
 * submit_and_wait() does nothing. A conservative glMemoryBarrier(GL_ALL_BARRIER_BITS) follows
 * every dispatch, clear_buffer and end_render_pass.
 *
 * Resources, pipelines and command lists must not outlive the device: they release their GL
 * objects in the device's context. Not thread safe.
 *
 * Although commands run immediately, the ordering contract of gpu::ICommandList is enforced:
 * IBuffer::upload and read_back throw std::logic_error while a command list is open.
 */
class GlDevice final : public gpu::IDevice {
public:
    /**
     * @brief Creates the hidden window and context.
     * @throws std::runtime_error if the context cannot be created.
     */
    GlDevice();
    ~GlDevice() override;

    GlDevice(const GlDevice&) = delete;
    GlDevice& operator=(const GlDevice&) = delete;

    /** @brief Always gpu::Backend::OpenGL. */
    gpu::Backend backend() const override { return gpu::Backend::OpenGL; }
    /**
     * @brief max_texture_size is min(GL_MAX_TEXTURE_SIZE, GL_MAX_RENDERBUFFER_SIZE), max_color_samples
     * min(GL_MAX_COLOR_TEXTURE_SAMPLES, GL_MAX_SAMPLES) and max_depth_samples GL_MAX_SAMPLES.
     */
    gpu::Limits limits() const override;
    /** @brief GL_SAMPLE_POSITION of a multisampled framebuffer with `samples` samples, minus 0.5. */
    std::vector<glm::vec2> sample_positions(uint32_t samples) const override;
    /** @brief Identity: GL clip space z is already [-1, 1]. */
    glm::mat4 clip_correction() const override { return glm::mat4(1.0f); }
    std::unique_ptr<gpu::IBuffer> create_buffer(const gpu::BufferDesc& desc,
                                                std::span<const std::byte> init = {}) override;
    std::unique_ptr<gpu::ITexture> create_texture(const gpu::TextureDesc& desc) override;
    /** @brief Prepends the GL preamble to both bodies; compile and link errors become gpu::ShaderError. */
    std::unique_ptr<gpu::IGraphicsPipeline> create_pipeline(const gpu::GraphicsPipelineDesc& desc) override;
    /** @brief Prepends the GL preamble to the body; compile and link errors become gpu::ShaderError. */
    std::unique_ptr<gpu::IComputePipeline> create_pipeline(const gpu::ComputePipelineDesc& desc) override;
    std::unique_ptr<gpu::ICommandList> begin() override;
    /** @brief Closes the list; commands already ran. */
    void submit_and_wait(gpu::ICommandList& commands) override;
    void read_back(const gpu::IBuffer& buffer, std::span<std::byte> out) override;
    std::vector<float> read_back(const gpu::ITexture& texture) override;

    /** @brief Implementation state shared with the resources; defined in gl_device.cpp. */
    struct State;

private:
    std::unique_ptr<State> m_state;
};

} // namespace vat::gl
