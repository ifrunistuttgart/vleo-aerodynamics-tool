#include <algorithm>
#include <initializer_list>

#include "gl_device_internal.h"
#include "glsl_preamble.h"
#include "scoped_context.h"
#include "shader_source.h"

namespace vat::gl::detail {

namespace {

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

} // namespace

GlGraphicsPipeline::GlGraphicsPipeline(State& state, const gpu::GraphicsPipelineDesc& desc)
    : m_state(state), m_desc(desc) {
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

GlGraphicsPipeline::~GlGraphicsPipeline() {
    ScopedCurrentContext scope(m_state.context);
    glDeleteVertexArrays(1, &m_vao);
    glDeleteProgram(m_program);
}

GlComputePipeline::GlComputePipeline(State& state, const gpu::ComputePipelineDesc& desc) : m_state(state) {
    if (desc.push_constant_bytes > k_max_push_bytes) {
        throw std::invalid_argument("GlDevice::create_pipeline: push constants are limited to 128 bytes");
    }
    ScopedCurrentContext scope(m_state.context);
    m_program = link_program({compile_stage(GL_COMPUTE_SHADER, "compute", desc.glsl)});
}

GlComputePipeline::~GlComputePipeline() {
    ScopedCurrentContext scope(m_state.context);
    glDeleteProgram(m_program);
}

} // namespace vat::gl::detail
