find_package(spdlog REQUIRED CONFIG)
find_package(OpenGL REQUIRED)
find_package(glfw3 REQUIRED CONFIG)
find_package(GLEW REQUIRED)
find_package(glm REQUIRED CONFIG)

add_library(
    gl
    gl_command_list.cpp
    gl_device.cpp
    gl_device_internal.h
    gl_pipelines.cpp
    gl_resources.cpp
    gl_device.h
    glsl_preamble.cpp
    glsl_preamble.h
    gl_helpers.cpp
    gl_helpers.h
    glfw_opengl_context.cpp
    glfw_opengl_context.h
    scoped_context.h
    texture_2d.cpp
    texture_2d.h
)

target_compile_features(gl PRIVATE cxx_std_20)
target_include_directories(
    gl
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)

# PUBLIC: glfw_opengl_context.h and gl_helpers.h expose GL, GLEW and GLFW types.
# Vat::gpu: gl implements its interfaces and uses ShaderSource.
# glm is only used in the .cpp files, so it stays PRIVATE.
target_link_libraries(gl PUBLIC OpenGL::GL glfw GLEW::GLEW Vat::gpu)
target_link_libraries(gl PRIVATE glm::glm spdlog::spdlog)

add_library(Vat::gl ALIAS gl)
