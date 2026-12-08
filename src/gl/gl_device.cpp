#include "gl_device.h"

#define FMT_UNICODE 0 // aviod error: 'Unicode support requires compiling with /utf-8'
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <initializer_list>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "gl_helpers.h"
#include "glfw_opengl_context.h"
#include "glsl_preamble.h"
#include "scoped_context.h"
#include "shader_source.h"
#include "texture_2d.h"

namespace vat::gl {

namespace {

static_assert(gpu::k_push_constant_binding == 15, "VAT_PUSH in the GL preamble uses binding 15");
constexpr size_t k_max_push_bytes = 128;

template <class T, class I>
std::conditional_t<std::is_const_v<I>, const T, T>& checked_cast(I& object, const char* what) {
    using Result = std::conditional_t<std::is_const_v<I>, const T, T>;
    Result* result = dynamic_cast<Result*>(&object);
    if (result == nullptr) {
        throw std::invalid_argument(std::string("GlDevice: ") + what + " was not created by a GlDevice");
    }
    return *result;
}

GLenum to_gl_depth_func(gpu::CompareOp op) { return op == gpu::CompareOp::Less ? GL_LESS : GL_LEQUAL; }

GLenum to_gl_topology(gpu::Topology topology) { return topology == gpu::Topology::Points ? GL_POINTS : GL_TRIANGLES; }

/** @brief Compiles one stage; throws gpu::ShaderError with the log and the numbered source. */
GLuint compile_stage(GLenum type, const char* stage_name, const std::string& body) {
    const std::string source = with_glsl_preamble(body);
    const GLuint id = glCreateShader(type);
    const char* text = source.c_str();
    glShaderSource(id, 1, &text, nullptr);
    glCompileShader(id);
    GLint ok = GL_FALSE;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (ok == GL_FALSE) {
        GLint length = 0;
        glGetShaderiv(id, GL_INFO_LOG_LENGTH, &length);
        std::string log(static_cast<size_t>(std::max(length, 1)), '\0');
        glGetShaderInfoLog(id, length, &length, log.data());
        glDeleteShader(id);
        throw gpu::ShaderError(std::string(stage_name) + " shader failed to compile:\n" + log.c_str() + "\n" +
                               gpu::ShaderSource::numbered(source));
    }
    return id;
}

/** @brief Links the compiled stages into a program, deleting the stage objects. Throws gpu::ShaderError. */
GLuint link_program(std::initializer_list<GLuint> stages) {
    const GLuint program = glCreateProgram();
    for (GLuint stage : stages) {
        glAttachShader(program, stage);
    }
    glLinkProgram(program);
    GLint ok = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    std::string log;
    if (ok == GL_FALSE) {
        GLint length = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
        log.assign(static_cast<size_t>(std::max(length, 1)), '\0');
        glGetProgramInfoLog(program, length, &length, log.data());
    }
    for (GLuint stage : stages) {
        glDeleteShader(stage);
    }
    if (ok == GL_FALSE) {
        glDeleteProgram(program);
        throw gpu::ShaderError(std::string("shader program failed to link:\n") + log.c_str());
    }
    return program;
}

std::atomic<uint64_t> g_next_serial{1ull << 32};

} // namespace

/** @brief Context, push block and framebuffer cache shared by one device and its objects. */
struct GlDevice::State {
    using FboKey = std::pair<int, std::vector<uint64_t>>;
    static constexpr int k_pass_fbo = 0;
    static constexpr int k_resolve_fbo = 1;

    GlfwOpenGLContext context{64, 64, "GL device", false};
    GLuint push_buffer = 0;
    std::map<FboKey, GLuint> fbo_cache;
    int open_lists = 0; // command lists begun and neither submitted nor destroyed
    std::map<uint32_t, std::vector<glm::vec2>> sample_position_cache;

    /** @brief Throws std::logic_error if a command list is open; `what` names the operation. */
    void require_no_open_list(const char* what) const {
        if (open_lists > 0) {
            throw std::logic_error(std::string(what) +
                                   ": not allowed while a command list is open (between begin() and "
                                   "submit_and_wait())");
        }
    }

    State() {
        GLCall(glGenBuffers(1, &push_buffer));
        GLCall(glBindBuffer(GL_UNIFORM_BUFFER, push_buffer));
        GLCall(glBufferData(GL_UNIFORM_BUFFER, k_max_push_bytes, nullptr, GL_DYNAMIC_DRAW));
        GLCall(glBindBuffer(GL_UNIFORM_BUFFER, 0));
    }

    /** @brief Deletes the cached framebuffers and the push block; the context must be current. */
    void release() {
        for (auto& entry : fbo_cache) {
            glDeleteFramebuffers(1, &entry.second);
        }
        fbo_cache.clear();
        if (push_buffer != 0) {
            glDeleteBuffers(1, &push_buffer);
            push_buffer = 0;
        }
    }

    /** @brief Deletes every cached framebuffer that uses the texture; the context must be current. */
    void evict(uint64_t serial) {
        for (auto it = fbo_cache.begin(); it != fbo_cache.end();) {
            const std::vector<uint64_t>& ids = it->first.second;
            if (std::find(ids.begin(), ids.end(), serial) != ids.end()) {
                glDeleteFramebuffers(1, &it->second);
                it = fbo_cache.erase(it);
            } else {
                ++it;
            }
        }
    }
};

namespace {

using State = GlDevice::State;

class GlBuffer final : public gpu::IBuffer {
public:
    GlBuffer(State& state, const gpu::BufferDesc& desc, std::span<const std::byte> init)
        : m_state(state), m_size(desc.size_bytes) {
        if (init.size() > desc.size_bytes) {
            throw std::invalid_argument("GlDevice::create_buffer: init is larger than the buffer");
        }
        if (desc.size_bytes > static_cast<size_t>(std::numeric_limits<GLsizeiptr>::max())) {
            throw gpu::OutOfMemory("GlDevice::create_buffer: " + std::to_string(desc.size_bytes) +
                                   " bytes exceeds what OpenGL can address");
        }
        ScopedCurrentContext scope(m_state.context);
        GLCall(glGenBuffers(1, &m_id));
        GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, m_id));
        GLClearError();
        glBufferData(GL_COPY_WRITE_BUFFER, static_cast<GLsizeiptr>(desc.size_bytes),
                     init.size() == desc.size_bytes && !init.empty() ? init.data() : nullptr,
                     desc.host_readable ? GL_DYNAMIC_READ : GL_DYNAMIC_DRAW);
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR) {
            GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
            GLCall(glDeleteBuffers(1, &m_id));
            throw gpu::OutOfMemory("GlDevice::create_buffer: could not allocate " + std::to_string(desc.size_bytes) +
                                   " bytes (GL error " + std::to_string(error) + ")");
        }
        if (!init.empty() && init.size() < desc.size_bytes) {
            GLCall(glBufferSubData(GL_COPY_WRITE_BUFFER, 0, static_cast<GLsizeiptr>(init.size()), init.data()));
        }
        GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
    }

    ~GlBuffer() override {
        ScopedCurrentContext scope(m_state.context);
        glDeleteBuffers(1, &m_id);
    }

    size_t size() const override { return m_size; }

    void upload(std::span<const std::byte> data, size_t offset = 0) override {
        if (offset > m_size || data.size() > m_size - offset) {
            throw std::out_of_range("GlBuffer::upload: range does not fit in the buffer");
        }
        m_state.require_no_open_list("GlBuffer::upload");
        if (data.empty()) {
            return;
        }
        ScopedCurrentContext scope(m_state.context);
        GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, m_id));
        GLCall(glBufferSubData(GL_COPY_WRITE_BUFFER, static_cast<GLintptr>(offset),
                               static_cast<GLsizeiptr>(data.size()), data.data()));
        GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
    }

    GLuint id() const { return m_id; }

private:
    State& m_state;
    size_t m_size;
    GLuint m_id = 0;
};

class GlTexture final : public gpu::ITexture {
public:
    GlTexture(State& state, const gpu::TextureDesc& desc, uint32_t max_texture_size)
        : m_state(state), m_desc(desc), m_serial(g_next_serial++) {
        const bool is_depth = desc.format == gpu::Format::Depth;
        if (desc.width == 0 || desc.height == 0 || desc.samples == 0) {
            throw std::invalid_argument("GlDevice::create_texture: width, height and samples must be positive");
        }
        if (is_depth != ((desc.usage & gpu::DepthTarget) != 0) ||
            (is_depth && (desc.usage & (gpu::Sampled | gpu::Storage | gpu::RenderTarget)) != 0)) {
            throw std::invalid_argument(
                "GlDevice::create_texture: Format::Depth needs exactly the DepthTarget usage, colour formats "
                "must not have it");
        }
        if ((desc.usage & gpu::Storage) != 0 && desc.samples > 1) {
            throw std::invalid_argument("GlDevice::create_texture: a multisample texture cannot be a storage image");
        }
        if (desc.width > max_texture_size || desc.height > max_texture_size) {
            throw gpu::OutOfMemory("GlDevice::create_texture: " + std::to_string(desc.width) + "x" +
                                   std::to_string(desc.height) + " exceeds the maximum texture size " +
                                   std::to_string(max_texture_size));
        }

        ScopedCurrentContext scope(m_state.context);
        if (is_depth) {
            GLCall(glGenRenderbuffers(1, &m_depth_renderbuffer));
            GLCall(glBindRenderbuffer(GL_RENDERBUFFER, m_depth_renderbuffer));
            GLClearError();
            if (desc.samples > 1) {
                glRenderbufferStorageMultisample(GL_RENDERBUFFER, static_cast<GLsizei>(desc.samples),
                                                 GL_DEPTH_COMPONENT24, static_cast<GLsizei>(desc.width),
                                                 static_cast<GLsizei>(desc.height));
            } else {
                glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, static_cast<GLsizei>(desc.width),
                                      static_cast<GLsizei>(desc.height));
            }
            const GLenum error = glGetError();
            GLCall(glBindRenderbuffer(GL_RENDERBUFFER, 0));
            if (error != GL_NO_ERROR) {
                GLCall(glDeleteRenderbuffers(1, &m_depth_renderbuffer));
                m_depth_renderbuffer = 0;
                throw gpu::OutOfMemory("GlDevice::create_texture: could not allocate the depth buffer (GL error " +
                                       std::to_string(error) + ")");
            }
            return;
        }

        const bool rgba = desc.format == gpu::Format::RGBA32F;
        m_color = std::make_unique<Texture2D>(static_cast<int>(desc.width), static_cast<int>(desc.height),
                                              rgba ? GL_RGBA32F : GL_R32F, rgba ? GL_RGBA : GL_RED, GL_FLOAT,
                                              static_cast<int>(desc.samples));
        if (!m_color->is_valid()) {
            throw gpu::OutOfMemory("GlDevice::create_texture: could not allocate " + std::to_string(desc.width) + "x" +
                                   std::to_string(desc.height) + " with " + std::to_string(desc.samples) +
                                   " sample(s)");
        }
    }

    ~GlTexture() override {
        ScopedCurrentContext scope(m_state.context);
        m_state.evict(m_serial);
        m_color.reset();
        if (m_depth_renderbuffer != 0) {
            glDeleteRenderbuffers(1, &m_depth_renderbuffer);
        }
    }

    const gpu::TextureDesc& desc() const override { return m_desc; }

    uint64_t serial() const { return m_serial; }
    /** @brief The colour texture; null for a depth target. */
    Texture2D* color() const { return m_color.get(); }
    GLuint depth_renderbuffer() const { return m_depth_renderbuffer; }

private:
    State& m_state;
    gpu::TextureDesc m_desc;
    uint64_t m_serial;
    std::unique_ptr<Texture2D> m_color;
    GLuint m_depth_renderbuffer = 0;
};

class GlGraphicsPipeline final : public gpu::IGraphicsPipeline {
public:
    GlGraphicsPipeline(State& state, const gpu::GraphicsPipelineDesc& desc) : m_state(state), m_desc(desc) {
        if (desc.push_constant_bytes > k_max_push_bytes) {
            throw std::invalid_argument("GlDevice::create_pipeline: push constants are limited to 128 bytes");
        }
        ScopedCurrentContext scope(m_state.context);
        const GLuint vertex = compile_stage(GL_VERTEX_SHADER, "vertex", desc.vertex_glsl);
        GLuint fragment = 0;
        try {
            fragment = compile_stage(GL_FRAGMENT_SHADER, "fragment", desc.fragment_glsl);
        } catch (...) {
            glDeleteShader(vertex);
            throw;
        }
        m_program = link_program({vertex, fragment});

        GLCall(glGenVertexArrays(1, &m_vao));
        GLCall(glBindVertexArray(m_vao));
        for (const gpu::VertexInput& input : desc.inputs) {
            GLCall(glEnableVertexAttribArray(input.location));
        }
        GLCall(glBindVertexArray(0));
    }

    ~GlGraphicsPipeline() override {
        ScopedCurrentContext scope(m_state.context);
        glDeleteVertexArrays(1, &m_vao);
        glDeleteProgram(m_program);
    }

    const gpu::GraphicsPipelineDesc& desc() const { return m_desc; }
    GLuint program() const { return m_program; }
    GLuint vao() const { return m_vao; }

private:
    State& m_state;
    gpu::GraphicsPipelineDesc m_desc;
    GLuint m_program = 0;
    GLuint m_vao = 0;
};

class GlComputePipeline final : public gpu::IComputePipeline {
public:
    GlComputePipeline(State& state, const gpu::ComputePipelineDesc& desc) : m_state(state) {
        if (desc.push_constant_bytes > k_max_push_bytes) {
            throw std::invalid_argument("GlDevice::create_pipeline: push constants are limited to 128 bytes");
        }
        ScopedCurrentContext scope(m_state.context);
        m_program = link_program({compile_stage(GL_COMPUTE_SHADER, "compute", desc.glsl)});
    }

    ~GlComputePipeline() override {
        ScopedCurrentContext scope(m_state.context);
        glDeleteProgram(m_program);
    }

    GLuint program() const { return m_program; }

private:
    State& m_state;
    GLuint m_program = 0;
};

void check_no_push_binding(uint32_t binding) {
    if (binding == gpu::k_push_constant_binding) {
        throw std::invalid_argument("GlDevice: binding " + std::to_string(gpu::k_push_constant_binding) +
                                    " is reserved for the push-constant block");
    }
}

void bind_resources(const gpu::Bindings& bindings) {
    for (const auto& entry : bindings.uniform_buffers) {
        check_no_push_binding(entry.first);
    }
    for (const auto& entry : bindings.storage_buffers) {
        check_no_push_binding(entry.first);
    }
    for (const auto& entry : bindings.sampled_textures) {
        check_no_push_binding(entry.first);
    }
    for (const auto& entry : bindings.storage_images) {
        check_no_push_binding(entry.first);
    }
    for (const auto& [binding, buffer] : bindings.uniform_buffers) {
        GLCall(glBindBufferBase(GL_UNIFORM_BUFFER, binding, checked_cast<GlBuffer>(*buffer, "buffer").id()));
    }
    for (const auto& [binding, buffer] : bindings.storage_buffers) {
        GLCall(glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, checked_cast<GlBuffer>(*buffer, "buffer").id()));
    }
    for (const auto& [binding, texture] : bindings.sampled_textures) {
        const Texture2D* color = checked_cast<GlTexture>(*texture, "texture").color();
        if (color == nullptr) {
            throw std::invalid_argument("GlDevice::bind: a depth target cannot be sampled");
        }
        color->bind(binding);
    }
    for (const auto& [binding, texture] : bindings.storage_images) {
        const Texture2D* color = checked_cast<GlTexture>(*texture, "texture").color();
        if (color == nullptr || color->is_multisample()) {
            throw std::invalid_argument("GlDevice::bind: a storage image must be a single-sample colour texture");
        }
        color->bind_as_image(binding, GL_READ_WRITE);
    }
}

void upload_push(State& state, std::span<const std::byte> bytes) {
    if (bytes.size() > k_max_push_bytes) {
        throw std::invalid_argument("GlDevice: push constants are limited to 128 bytes");
    }
    GLCall(glBindBuffer(GL_UNIFORM_BUFFER, state.push_buffer));
    if (!bytes.empty()) {
        GLCall(glBufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(bytes.size()), bytes.data()));
    }
    GLCall(glBindBufferBase(GL_UNIFORM_BUFFER, gpu::k_push_constant_binding, state.push_buffer));
}

class GlCommandList final : public gpu::ICommandList {
public:
    explicit GlCommandList(State& state) : m_state(state) { ++m_state.open_lists; }

    ~GlCommandList() override { close(); }

    /** @brief Marks the list as submitted; harmless if already closed. */
    void close() {
        if (m_open) {
            m_open = false;
            --m_state.open_lists;
        }
    }

    void begin_render_pass(const gpu::RenderPassDesc& pass) override {
        if (m_in_pass) {
            throw std::logic_error("GlCommandList::begin_render_pass: a render pass is already active");
        }
        if (pass.color.empty() && pass.depth == nullptr) {
            throw std::invalid_argument("GlCommandList::begin_render_pass: no render target");
        }
        if (!pass.resolve.empty() && pass.resolve.size() != pass.color.size()) {
            throw std::invalid_argument("GlCommandList::begin_render_pass: one resolve target per colour target");
        }

        ScopedCurrentContext scope(m_state.context);
        std::vector<GlTexture*> colors;
        colors.reserve(pass.color.size());
        for (gpu::ITexture* texture : pass.color) {
            colors.push_back(&checked_cast<GlTexture>(*texture, "texture"));
        }
        GlTexture* depth = pass.depth != nullptr ? &checked_cast<GlTexture>(*pass.depth, "texture") : nullptr;
        std::vector<GlTexture*> resolves;
        resolves.reserve(pass.resolve.size());
        for (gpu::ITexture* texture : pass.resolve) {
            resolves.push_back(&checked_cast<GlTexture>(*texture, "texture"));
        }

        const gpu::TextureDesc& reference = colors.empty() ? depth->desc() : colors.front()->desc();
        for (const GlTexture* color : colors) {
            if (color->color() == nullptr || color->desc().width != reference.width ||
                color->desc().height != reference.height || color->desc().samples != reference.samples ||
                (color->desc().usage & gpu::RenderTarget) == 0) {
                throw std::invalid_argument(
                    "GlCommandList::begin_render_pass: colour targets must be RenderTarget textures of one size "
                    "and sample count");
            }
        }
        if (depth != nullptr &&
            (depth->depth_renderbuffer() == 0 || depth->desc().width != reference.width ||
             depth->desc().height != reference.height || depth->desc().samples != reference.samples)) {
            throw std::invalid_argument(
                "GlCommandList::begin_render_pass: the depth target must match the colour targets");
        }
        for (const GlTexture* resolve : resolves) {
            if (resolve->color() == nullptr || resolve->desc().samples != 1 ||
                resolve->desc().width != reference.width || resolve->desc().height != reference.height) {
                throw std::invalid_argument(
                    "GlCommandList::begin_render_pass: resolve targets must be single-sample colour textures of the "
                    "target size");
            }
        }

        const GLuint fbo = pass_framebuffer(colors, depth);
        GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
        GLCall(glViewport(0, 0, static_cast<GLsizei>(reference.width), static_cast<GLsizei>(reference.height)));
        GLCall(glDepthMask(GL_TRUE)); // glClear honours the depth write mask
        GLCall(glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE));
        for (size_t i = 0; i < colors.size(); ++i) {
            GLCall(glClearBufferfv(GL_COLOR, static_cast<GLint>(i), &pass.clear_color[0]));
        }
        if (depth != nullptr) {
            GLCall(glClearBufferfv(GL_DEPTH, 0, &pass.clear_depth));
        }

        m_in_pass = true;
        m_colors = std::move(colors);
        m_resolves = std::move(resolves);
        m_pass_framebuffer = fbo;
        m_pipeline = nullptr;
    }

    void bind_pipeline(gpu::IGraphicsPipeline& pipeline) override {
        GlGraphicsPipeline& gl_pipeline = checked_cast<GlGraphicsPipeline>(pipeline, "pipeline");
        ScopedCurrentContext scope(m_state.context);
        const gpu::GraphicsPipelineDesc& desc = gl_pipeline.desc();
        GLCall(glUseProgram(gl_pipeline.program()));
        GLCall(glBindVertexArray(gl_pipeline.vao()));
        if (desc.cull_back) {
            GLCall(glEnable(GL_CULL_FACE));
            GLCall(glCullFace(GL_BACK));
            GLCall(glFrontFace(GL_CCW));
        } else {
            GLCall(glDisable(GL_CULL_FACE));
        }
        GLCall(glEnable(GL_DEPTH_TEST));
        GLCall(glDepthFunc(to_gl_depth_func(desc.depth_compare)));
        GLCall(glDepthMask(desc.depth_write ? GL_TRUE : GL_FALSE));
        GLCall(glEnable(GL_MULTISAMPLE)); // no effect on a single-sample framebuffer
        GLCall(glBindBufferBase(GL_UNIFORM_BUFFER, gpu::k_push_constant_binding, m_state.push_buffer));
        m_pipeline = &gl_pipeline;
    }

    void bind_vertex_buffers(std::span<gpu::IBuffer* const> buffers) override {
        if (m_pipeline == nullptr) {
            throw std::logic_error("GlCommandList::bind_vertex_buffers: no pipeline is bound");
        }
        ScopedCurrentContext scope(m_state.context);
        for (const gpu::VertexInput& input : m_pipeline->desc().inputs) {
            if (input.buffer_slot >= buffers.size() || buffers[input.buffer_slot] == nullptr) {
                throw std::invalid_argument("GlCommandList::bind_vertex_buffers: no buffer for slot " +
                                            std::to_string(input.buffer_slot));
            }
            GlBuffer& buffer = checked_cast<GlBuffer>(*buffers[input.buffer_slot], "buffer");
            GLCall(glBindBuffer(GL_ARRAY_BUFFER, buffer.id()));
            if (input.format == gpu::VertexFormat::Float3) {
                GLCall(glVertexAttribPointer(input.location, 3, GL_FLOAT, GL_FALSE, 0, nullptr));
            } else {
                GLCall(glVertexAttribIPointer(input.location, 1, GL_UNSIGNED_INT, 0, nullptr));
            }
        }
        GLCall(glBindBuffer(GL_ARRAY_BUFFER, 0));
    }

    void bind(const gpu::Bindings& bindings) override {
        ScopedCurrentContext scope(m_state.context);
        bind_resources(bindings);
    }

    void push_constants(std::span<const std::byte> bytes) override {
        ScopedCurrentContext scope(m_state.context);
        upload_push(m_state, bytes);
    }

    void draw(uint32_t first_vertex, uint32_t vertex_count) override {
        if (!m_in_pass || m_pipeline == nullptr) {
            throw std::logic_error("GlCommandList::draw: needs an active render pass and a bound pipeline");
        }
        ScopedCurrentContext scope(m_state.context);
        GLCall(glDrawArrays(to_gl_topology(m_pipeline->desc().topology), static_cast<GLint>(first_vertex),
                            static_cast<GLsizei>(vertex_count)));
    }

    void end_render_pass() override {
        if (!m_in_pass) {
            throw std::logic_error("GlCommandList::end_render_pass: no render pass is active");
        }
        ScopedCurrentContext scope(m_state.context);
        if (!m_resolves.empty()) {
            resolve();
        }
        GLCall(glBindFramebuffer(GL_FRAMEBUFFER, 0));
        GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
        m_in_pass = false;
        m_colors.clear();
        m_resolves.clear();
        m_pipeline = nullptr;
    }

    void clear_buffer(gpu::IBuffer& buffer, uint32_t value = 0) override {
        GlBuffer& gl_buffer = checked_cast<GlBuffer>(buffer, "buffer");
        if (gl_buffer.size() % 4 != 0) {
            throw std::invalid_argument("GlCommandList::clear_buffer: the size must be a multiple of 4 bytes");
        }
        ScopedCurrentContext scope(m_state.context);
        GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, gl_buffer.id()));
        GLCall(glClearBufferData(GL_COPY_WRITE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &value));
        GLCall(glBindBuffer(GL_COPY_WRITE_BUFFER, 0));
        GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
    }

    void dispatch(gpu::IComputePipeline& pipeline, const gpu::Bindings& bindings, std::span<const std::byte> push,
                  uint32_t x, uint32_t y = 1, uint32_t z = 1) override {
        GlComputePipeline& gl_pipeline = checked_cast<GlComputePipeline>(pipeline, "pipeline");
        ScopedCurrentContext scope(m_state.context);
        GLCall(glUseProgram(gl_pipeline.program()));
        bind_resources(bindings);
        upload_push(m_state, push);
        GLCall(glDispatchCompute(x, y, z));
        GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
    }

private:
    /** @brief The cached framebuffer of an attachment set; a context must be current. */
    GLuint pass_framebuffer(const std::vector<GlTexture*>& colors, const GlTexture* depth) {
        std::vector<uint64_t> ids;
        ids.reserve(colors.size() + 1);
        for (const GlTexture* color : colors) {
            ids.push_back(color->serial());
        }
        ids.push_back(depth != nullptr ? depth->serial() : 0);
        const State::FboKey key{State::k_pass_fbo, ids};
        if (auto it = m_state.fbo_cache.find(key); it != m_state.fbo_cache.end()) {
            return it->second;
        }

        GLuint fbo = 0;
        GLCall(glGenFramebuffers(1, &fbo));
        GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
        std::vector<GLenum> draw_buffers;
        for (size_t i = 0; i < colors.size(); ++i) {
            const GLenum attachment = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
            GLCall(glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, colors[i]->color()->get_target(),
                                          colors[i]->color()->get_texture_id(), 0));
            draw_buffers.push_back(attachment);
        }
        if (depth != nullptr) {
            GLCall(glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                             depth->depth_renderbuffer()));
        }
        if (draw_buffers.empty()) {
            GLCall(glDrawBuffer(GL_NONE));
        } else {
            GLCall(glDrawBuffers(static_cast<GLsizei>(draw_buffers.size()), draw_buffers.data()));
        }
        GLCall(glReadBuffer(GL_NONE));
        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            GLCall(glBindFramebuffer(GL_FRAMEBUFFER, 0));
            GLCall(glDeleteFramebuffers(1, &fbo));
            throw std::runtime_error("GlCommandList::begin_render_pass: the framebuffer is incomplete (status " +
                                     std::to_string(status) + ")");
        }
        m_state.fbo_cache.emplace(key, fbo);
        return fbo;
    }

    /** @brief The cached framebuffer holding the resolve targets as attachments 0..n-1. */
    GLuint resolve_framebuffer() {
        std::vector<uint64_t> ids;
        ids.reserve(m_resolves.size());
        for (const GlTexture* resolve : m_resolves) {
            ids.push_back(resolve->serial());
        }
        const State::FboKey key{State::k_resolve_fbo, ids};
        if (auto it = m_state.fbo_cache.find(key); it != m_state.fbo_cache.end()) {
            return it->second;
        }
        GLuint fbo = 0;
        GLCall(glGenFramebuffers(1, &fbo));
        GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
        for (size_t i = 0; i < m_resolves.size(); ++i) {
            GLCall(glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i), GL_TEXTURE_2D,
                                          m_resolves[i]->color()->get_texture_id(), 0));
        }
        m_state.fbo_cache.emplace(key, fbo);
        return fbo;
    }

    /** @brief Blits colour attachment i of the pass into resolve target i, as FrameBuffer::resolve_color_into does. */
    void resolve() {
        const GLuint resolve_fbo = resolve_framebuffer();
        const gpu::TextureDesc& desc = m_colors.front()->desc();
        const auto width = static_cast<GLint>(desc.width);
        const auto height = static_cast<GLint>(desc.height);
        GLCall(glBindFramebuffer(GL_READ_FRAMEBUFFER, m_pass_framebuffer));
        GLCall(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_fbo));
        for (size_t i = 0; i < m_colors.size(); ++i) {
            const GLenum attachment = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
            GLCall(glReadBuffer(attachment));
            GLCall(glDrawBuffer(attachment));
            GLCall(glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST));
        }
        // Leave the pass framebuffer as pass_framebuffer() set it up.
        GLCall(glReadBuffer(GL_NONE));
    }

    State& m_state;
    bool m_open = true;
    bool m_in_pass = false;
    std::vector<GlTexture*> m_colors;
    std::vector<GlTexture*> m_resolves;
    GLuint m_pass_framebuffer = 0;
    GlGraphicsPipeline* m_pipeline = nullptr;
};

} // namespace

GlDevice::GlDevice() : m_state(std::make_unique<State>()) {}

GlDevice::~GlDevice() {
    if (m_state) {
        {
            ScopedCurrentContext scope(m_state->context);
            m_state->release();
        }
        m_state.reset();
    }
}

gpu::Limits GlDevice::limits() const {
    ScopedCurrentContext scope(m_state->context);
    GLint max_texture = 1;
    GLint max_renderbuffer = 1;
    GLint max_color_samples = 1;
    GLint max_samples = 1;
    GLCall(glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture));
    GLCall(glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &max_renderbuffer));
    GLCall(glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &max_color_samples));
    GLCall(glGetIntegerv(GL_MAX_SAMPLES, &max_samples));
    gpu::Limits limits{};
    limits.max_texture_size = static_cast<uint32_t>(std::max(1, std::min(max_texture, max_renderbuffer)));
    limits.max_color_samples = static_cast<uint32_t>(std::max(1, std::min(max_color_samples, max_samples)));
    limits.max_depth_samples = static_cast<uint32_t>(std::max(1, max_samples));
    return limits;
}

std::vector<glm::vec2> GlDevice::sample_positions(uint32_t samples) const {
    if (samples == 0) {
        throw std::invalid_argument("GlDevice::sample_positions: samples must be positive");
    }
    if (samples == 1) {
        return {glm::vec2(0.0f)};
    }
    if (auto cached = m_state->sample_position_cache.find(samples); cached != m_state->sample_position_cache.end()) {
        return cached->second;
    }
    ScopedCurrentContext scope(m_state->context);
    // The positions belong to the sample count of the framebuffer, so query a minimal one.
    Texture2D texture(1, 1, GL_RGBA32F, GL_RGBA, GL_FLOAT, static_cast<int>(samples));
    if (!texture.is_valid()) {
        throw gpu::OutOfMemory("GlDevice::sample_positions: " + std::to_string(samples) + " samples are not supported");
    }
    GLint previous_fbo = 0;
    GLCall(glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_fbo));
    GLuint fbo = 0;
    GLCall(glGenFramebuffers(1, &fbo));
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, fbo));
    GLCall(glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture.get_target(), texture.get_texture_id(),
                                  0));
    std::vector<glm::vec2> offsets(samples);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        for (uint32_t s = 0; s < samples; ++s) {
            GLfloat position[2] = {0.5f, 0.5f};
            GLCall(glGetMultisamplefv(GL_SAMPLE_POSITION, s, position));
            offsets[s] = glm::vec2(position[0], position[1]) - 0.5f;
        }
    }
    GLCall(glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_fbo)));
    GLCall(glDeleteFramebuffers(1, &fbo));
    if (!complete) {
        throw gpu::OutOfMemory("GlDevice::sample_positions: " + std::to_string(samples) + " samples are not supported");
    }
    m_state->sample_position_cache.emplace(samples, offsets);
    return offsets;
}

std::unique_ptr<gpu::IBuffer> GlDevice::create_buffer(const gpu::BufferDesc& desc, std::span<const std::byte> init) {
    return std::make_unique<GlBuffer>(*m_state, desc, init);
}

std::unique_ptr<gpu::ITexture> GlDevice::create_texture(const gpu::TextureDesc& desc) {
    return std::make_unique<GlTexture>(*m_state, desc, limits().max_texture_size);
}

std::unique_ptr<gpu::IGraphicsPipeline> GlDevice::create_pipeline(const gpu::GraphicsPipelineDesc& desc) {
    return std::make_unique<GlGraphicsPipeline>(*m_state, desc);
}

std::unique_ptr<gpu::IComputePipeline> GlDevice::create_pipeline(const gpu::ComputePipelineDesc& desc) {
    return std::make_unique<GlComputePipeline>(*m_state, desc);
}

std::unique_ptr<gpu::ICommandList> GlDevice::begin() { return std::make_unique<GlCommandList>(*m_state); }

void GlDevice::submit_and_wait(gpu::ICommandList& commands) {
    checked_cast<GlCommandList>(commands, "command list").close();
}

void GlDevice::read_back(const gpu::IBuffer& buffer, std::span<std::byte> out) {
    const GlBuffer& gl_buffer = checked_cast<const GlBuffer>(buffer, "buffer");
    m_state->require_no_open_list("GlDevice::read_back");
    if (out.size() > gl_buffer.size()) {
        throw std::out_of_range("GlDevice::read_back: more bytes requested than the buffer holds");
    }
    if (out.empty()) {
        return;
    }
    ScopedCurrentContext scope(m_state->context);
    GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
    GLCall(glBindBuffer(GL_COPY_READ_BUFFER, gl_buffer.id()));
    GLCall(glGetBufferSubData(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(out.size()), out.data()));
    GLCall(glBindBuffer(GL_COPY_READ_BUFFER, 0));
}

std::vector<float> GlDevice::read_back(const gpu::ITexture& texture) {
    const GlTexture& gl_texture = checked_cast<const GlTexture>(texture, "texture");
    m_state->require_no_open_list("GlDevice::read_back");
    if (gl_texture.color() == nullptr) {
        throw std::logic_error("GlDevice::read_back: a depth target cannot be read back");
    }
    ScopedCurrentContext scope(m_state->context);
    GLCall(glMemoryBarrier(GL_ALL_BARRIER_BITS));
    return gl_texture.color()->read_back_float();
}

} // namespace vat::gl
