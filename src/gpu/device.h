#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

namespace vat::gpu {

/**
 * @brief Binding number reserved for the push-constant block (`VAT_PUSH` in the shader preamble).
 *
 * It must not be used in Bindings.
 */
inline constexpr uint32_t k_push_constant_binding = 15;

/** @brief Graphics API a device is built on. */
enum class Backend { OpenGL, Vulkan };

/** @brief Texel format of a texture. Depth is GL D24 and, on Vulkan, D32F. */
enum class Format { RGBA32F, R32F, Depth };
/** @brief What a buffer is used for. */
enum class BufferUsage { Vertex, Storage, Uniform };
/** @brief Bit mask of what a texture is used for; combine with `|`. */
enum TextureUsage : uint32_t { RenderTarget = 1, DepthTarget = 2, Sampled = 4, Storage = 8 };
/** @brief Primitive type of a draw. */
enum class Topology { Triangles, Points };
/** @brief Depth comparison of a graphics pipeline. */
enum class CompareOp { Less, LessEqual };
/** @brief Format of one vertex attribute. */
enum class VertexFormat { Float3, UInt1 };

/** @brief Thrown when the device cannot allocate a buffer or texture of the requested size. */
class OutOfMemory : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** @brief Thrown when a shader does not compile or a program does not link; what() holds the log. */
class ShaderError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** @brief Device limits that algorithms clamp their settings to. */
struct Limits {
    uint32_t max_texture_size;  /**< Largest width and height of a texture. */
    uint32_t max_color_samples; /**< Largest sample count of a colour target. */
    uint32_t max_depth_samples; /**< Largest sample count of a depth target. */
};

/** @brief Description of a buffer. */
struct BufferDesc {
    size_t size_bytes;          /**< Size in bytes. */
    BufferUsage usage;          /**< What the buffer is bound as. */
    bool host_readable = false; /**< Whether IDevice::read_back will be used on it. */
};

/** @brief Description of a texture. */
struct TextureDesc {
    uint32_t width;       /**< Width in texels. */
    uint32_t height;      /**< Height in texels. */
    Format format;        /**< Texel format. */
    uint32_t samples = 1; /**< Samples per texel; > 1 is multisampled. */
    uint32_t usage;       /**< Combination of TextureUsage bits. */
};

/** @brief One vertex attribute of a graphics pipeline. */
struct VertexInput {
    uint32_t location;    /**< `layout(location = N)` of the attribute in the vertex shader. */
    uint32_t buffer_slot; /**< Index into the span given to ICommandList::bind_vertex_buffers. */
    VertexFormat format;  /**< Attribute format; tightly packed in its buffer. */
};

/** @brief Description of a graphics pipeline. */
struct GraphicsPipelineDesc {
    std::string vertex_glsl;         /**< Vertex shader without a `#version` line; the backend adds the preamble. */
    std::string fragment_glsl;       /**< Fragment shader without a `#version` line. */
    std::vector<VertexInput> inputs; /**< Vertex attributes. */
    Topology topology = Topology::Triangles;   /**< Primitive type. */
    bool cull_back = true;                     /**< Cull back faces; CCW is front. */
    CompareOp depth_compare = CompareOp::Less; /**< Depth test function. */
    bool depth_write = true;                   /**< Whether passing fragments write depth. */
    std::vector<Format> color_formats;         /**< Formats of the colour targets, in order. */
    uint32_t samples = 1;                      /**< Samples of the render targets. */
    uint32_t push_constant_bytes = 0;          /**< Size of the push block, at most 128. */
};

/** @brief Description of a compute pipeline. */
struct ComputePipelineDesc {
    std::string glsl;                 /**< Compute shader without a `#version` line. */
    uint32_t push_constant_bytes = 0; /**< Size of the push block, at most 128. */
};

/** @brief GPU buffer. Must not outlive the device that created it. */
class IBuffer {
public:
    virtual ~IBuffer() = default;
    /** @brief Size in bytes. */
    virtual size_t size() const = 0;
    /**
     * @brief Overwrites part of the buffer.
     * @param data Bytes to copy.
     * @param offset Destination offset in bytes.
     * @throws std::out_of_range if the range does not fit.
     * @throws std::logic_error if a command list is open on the device.
     */
    virtual void upload(std::span<const std::byte> data, size_t offset = 0) = 0;
};

/** @brief GPU texture. Must not outlive the device that created it. */
class ITexture {
public:
    virtual ~ITexture() = default;
    /** @brief The description the texture was created with. */
    virtual const TextureDesc& desc() const = 0;
};

/** @brief Compiled graphics pipeline. Must not outlive the device that created it. */
class IGraphicsPipeline {
public:
    virtual ~IGraphicsPipeline() = default;
};

/** @brief Compiled compute pipeline. Must not outlive the device that created it. */
class IComputePipeline {
public:
    virtual ~IComputePipeline() = default;
};

/**
 * @brief Resources a draw or dispatch reads and writes.
 *
 * One binding namespace (Vulkan set 0), so every number is unique across the four lists.
 * Binding k_push_constant_binding (15) is reserved for the push-constant block and must not
 * appear in any list; a backend throws std::invalid_argument if it does.
 */
struct Bindings {
    std::vector<std::pair<uint32_t, IBuffer*>> uniform_buffers;         /**< `layout(binding = N) uniform` blocks. */
    std::vector<std::pair<uint32_t, IBuffer*>> storage_buffers;         /**< `layout(binding = N) buffer` blocks. */
    std::vector<std::pair<uint32_t, const ITexture*>> sampled_textures; /**< `layout(binding = N) uniform sampler2D`. */
    std::vector<std::pair<uint32_t, ITexture*>> storage_images;         /**< `layout(binding = N) uniform image2D`. */
};

/** @brief Targets and clear values of one render pass. */
struct RenderPassDesc {
    std::vector<ITexture*> color;   /**< Colour targets, all of the same size and sample count. */
    ITexture* depth = nullptr;      /**< Depth target or null. */
    std::vector<ITexture*> resolve; /**< Optional single-sample targets the colour targets are averaged into. */
    glm::vec4 clear_color{0.0f};    /**< Clear value of every colour target. */
    float clear_depth = 1.0f;       /**< Clear value of the depth target. */
};

/**
 * @brief Recorded commands; the backend inserts conservative barriers between commands.
 *
 * Must not outlive the device that created it.
 *
 * Ordering contract: a list is open from IDevice::begin() until IDevice::submit_and_wait().
 * (a) The host must not modify (IBuffer::upload) any buffer used by a list while it is open.
 * (b) Results of the list (IDevice::read_back) are only defined after submit_and_wait() of the
 * list that wrote them. (c) A list that is never submitted has unspecified effect; destroying
 * one just closes it. Backends that execute immediately (OpenGL) enforce (a) and (b) by
 * throwing std::logic_error, so code must not rely on that immediacy.
 */
class ICommandList {
public:
    virtual ~ICommandList() = default;
    /**
     * @brief Starts a render pass and clears its targets; the viewport is the full target.
     * @throws std::invalid_argument for an inconsistent description.
     * @throws OutOfMemory if the targets cannot be rendered into (see IDevice::check_render_targets).
     */
    virtual void begin_render_pass(const RenderPassDesc&) = 0;
    /** @brief Makes a pipeline current for the following draws. */
    virtual void bind_pipeline(IGraphicsPipeline&) = 0;
    /** @brief Binds buffer i to the vertex inputs whose buffer_slot is i. */
    virtual void bind_vertex_buffers(std::span<IBuffer* const>) = 0;
    /** @brief Binds uniform and storage buffers and textures for the following draws. */
    virtual void bind(const Bindings&) = 0;
    /**
     * @brief Sets the push block (at most 128 bytes) of the current pipeline.
     *
     * The block occupies binding k_push_constant_binding (15), which Bindings must not use.
     */
    virtual void push_constants(std::span<const std::byte>) = 0;
    /** @brief Draws vertices [first_vertex, first_vertex + vertex_count). */
    virtual void draw(uint32_t first_vertex, uint32_t vertex_count) = 0;
    /** @brief Ends the render pass and performs the resolve, if any. */
    virtual void end_render_pass() = 0;
    /** @brief Sets every 32-bit word of the buffer to `value`. */
    virtual void clear_buffer(IBuffer&, uint32_t value = 0) = 0;
    /** @brief Runs a compute pipeline on x * y * z work groups with the given bindings and push block. */
    virtual void dispatch(IComputePipeline&, const Bindings&, std::span<const std::byte> push, uint32_t x,
                          uint32_t y = 1, uint32_t z = 1) = 0;
};

/**
 * @brief A GPU device: creates resources and pipelines and runs command lists.
 *
 * Each device owns its own resources. Callers never deal with API contexts. Resources, pipelines and
 * command lists must be destroyed before the device.
 *
 * Thread safety: a device and everything created from it (buffers, textures, pipelines,
 * command lists) must be used from one thread at a time. Whether different devices may be used
 * from different threads is backend-specific. The OpenGL backend requires all devices to be
 * created, used and destroyed on the main thread (GLFW restriction).
 *
 * Ordering: see the contract on ICommandList. Do not upload to buffers or read back results
 * while a command list is open (begun and not yet submitted).
 */
class IDevice {
public:
    virtual ~IDevice() = default;
    /** @brief The API this device is built on. */
    virtual Backend backend() const = 0;
    /** @brief Device limits. */
    virtual Limits limits() const = 0;
    /**
     * @brief Positions of the samples of an MSAA target, relative to the pixel centre.
     * @param samples Sample count.
     * @return `samples` offsets in pixels relative to the pixel centre, y pointing up (bottom-up
     * rows, the same convention as read_back(ITexture&)).
     *
     * Y convention: sample_positions(), clip_correction(), the fragment-stage dFdx/dFdy and
     * read_back(const ITexture&) all use one convention, y up with row 0 at the bottom. Sample
     * offsets are in the same window-space axes as the fragment derivatives, so a backend that
     * flips y (Vulkan) must flip all of them consistently.
     * @throws OutOfMemory if the sample count is unsupported or cannot be allocated.
     */
    virtual std::vector<glm::vec2> sample_positions(uint32_t samples) const = 0;
    /** @brief Matrix to multiply a projection with: GL identity; Vulkan maps z [-1,1] to [0,1]. */
    virtual glm::mat4 clip_correction() const = 0;
    /**
     * @brief Creates a buffer.
     * @param desc Size and usage.
     * @param init Optional initial contents, at most desc.size_bytes.
     * @throws OutOfMemory if the allocation fails.
     */
    virtual std::unique_ptr<IBuffer> create_buffer(const BufferDesc& desc, std::span<const std::byte> init = {}) = 0;
    /** @brief Creates a texture. @throws OutOfMemory if the allocation fails or the size exceeds the limits. */
    virtual std::unique_ptr<ITexture> create_texture(const TextureDesc&) = 0;
    /** @brief Compiles a graphics pipeline. @throws ShaderError with the compiler log. */
    virtual std::unique_ptr<IGraphicsPipeline> create_pipeline(const GraphicsPipelineDesc&) = 0;
    /** @brief Compiles a compute pipeline. @throws ShaderError with the compiler log. */
    virtual std::unique_ptr<IComputePipeline> create_pipeline(const ComputePipelineDesc&) = 0;
    /**
     * @brief Checks that the backend can render into this combination of targets.
     *
     * Lets callers that fall back to fewer samples find out at set-up time, not at the first
     * draw, that a sample count is unusable. Does no upload or readback and may be called
     * while a command list is open; the clear values of `pass` are ignored.
     * @throws OutOfMemory if the backend cannot render into this combination of colour, depth
     * and resolve targets (unsupported or unallocatable, e.g. an incomplete framebuffer).
     * @throws std::invalid_argument for an inconsistent description (same validation as
     * ICommandList::begin_render_pass).
     */
    virtual void check_render_targets(const RenderPassDesc& pass) = 0;
    /** @brief Starts a command list; it is open until submit_and_wait() or its destruction. */
    virtual std::unique_ptr<ICommandList> begin() = 0;
    /** @brief Runs a command list, waits for it and closes it; a no-op where commands run immediately (OpenGL). */
    virtual void submit_and_wait(ICommandList&) = 0;
    /**
     * @brief Copies the first out.size() bytes of a buffer into `out`.
     * @throws std::out_of_range if too large.
     * @throws std::logic_error if a command list is open.
     */
    virtual void read_back(const IBuffer&, std::span<std::byte> out) = 0;
    /**
     * @brief Reads a single-sample colour texture as floats, row 0 at the bottom on every backend.
     * @return width * height * channels floats.
     * @throws std::logic_error for a multisample or depth texture, or if a command list is open.
     */
    virtual std::vector<float> read_back(const ITexture&) = 0;
};

} // namespace vat::gpu
