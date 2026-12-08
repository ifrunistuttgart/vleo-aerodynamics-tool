find_package(spdlog REQUIRED CONFIG)
find_package(OpenGL REQUIRED)
find_package(glfw3 REQUIRED CONFIG)
find_package(GLEW REQUIRED)
find_package(glm REQUIRED CONFIG)

add_library(
    gl
    compute_shader.cpp
    compute_shader.h
    gl_device.cpp
    gl_device.h
    glsl_preamble.cpp
    glsl_preamble.h
    frame_buffer.cpp
    frame_buffer.h
    gl_helpers.cpp
    gl_helpers.h
    glfw_opengl_context.cpp
    glfw_opengl_context.h
    memory_barrier.cpp
    memory_barrier.h
    scoped_context.h
    shader.cpp
    shader.h
    shader_storage_buffer.cpp
    shader_storage_buffer.h
    texture_2d.cpp
    uniform_buffer.cpp
    uniform_buffer.h
    texture_2d.h
    vertex_array.cpp
    vertex_array.h
    vertex_buffer.cpp
    vertex_buffer.h
    vertex_buffer_layout.h
)

target_compile_features(gl PRIVATE cxx_std_20)
target_include_directories(
    gl
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)

# PUBLIC because the wrapper headers expose GL and glm types to their users.
# Vat::gpu: gl implements its interfaces and uses ShaderSource.
target_link_libraries(
    gl
    PUBLIC OpenGL::GL glfw GLEW::GLEW glm::glm Vat::gpu
)
target_link_libraries(gl PRIVATE spdlog::spdlog)

add_library(Vat::gl ALIAS gl)
