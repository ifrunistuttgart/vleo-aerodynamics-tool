cmake_minimum_required(VERSION 3.21...4.1)

# Aktivieren Sie Hot Reload für MSVC-Compiler, sofern unterstützt.
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
        "$<IF:$<AND:$<C_COMPILER_ID:MSVC>,$<CXX_COMPILER_ID:MSVC>>,$<$<CONFIG:Debug,RelWithDebInfo>:EditAndContinue>,$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>>"
    )
endif()

project(Vat)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_MATLAB_BINDINGS "Build MATLAB bindings" OFF)
option(VAT_ENABLE_OPENGL "Build the OpenGL graphics backend" ON)
option(VAT_ENABLE_VULKAN "Build the Vulkan graphics backend" OFF)

# Step 2 of GRAPHICS_BACKEND_PLAN.md removes this guard together with adding the backend.
if(VAT_ENABLE_VULKAN)
    message(
        FATAL_ERROR
        "VAT_ENABLE_VULKAN=ON: the Vulkan backend is not implemented yet (GRAPHICS_BACKEND_PLAN.md step 2)"
    )
endif()

# Keep SPDLOG_DEBUG active in all build configurations (including Release)
add_compile_definitions(SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_DEBUG)

add_subdirectory("src")
add_subdirectory("examples")

if(BUILD_MATLAB_BINDINGS)
    add_subdirectory("bindings/matlab")
endif()

if(CMAKE_PROJECT_NAME STREQUAL Vat AND BUILD_TESTING)
    enable_testing()
    add_subdirectory("test")
endif()
