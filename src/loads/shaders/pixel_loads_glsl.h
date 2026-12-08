#pragma once

namespace vat::loads::pixel_glsl {

// Pass 1: G-buffer of the per-pixel loads of the front-most surface.
//
// The GSI model is evaluated in the fragment shader, once per pixel and triangle with the
// triangle's exact normal, and the loads are written to the G-buffer. With MSAA the GPU
// copies the result into every sample the triangle covers and wins the depth test in, and
// the hardware resolve averages the samples, uncovered ones (cleared to
// 0) included. So a pixel on a crease gets the sample-weighted mean of its faces' loads,
// exactly what evaluating every sample would give: averaging the normals first and
// evaluating the model once would not, because the model is nonlinear in the normal.
// Without MSAA there is nothing to resolve; the coverage is 1 or 0.
//
// The binding numbers and workgroup sizes are defined once, in pixel_shader_sources.h, and substituted
// through placeholders (${frame_binding} here), so the C++ side cannot drift from the GLSL.
// All stages are gpu::ShaderSource templates without a #version line: the backend's device
// prepends it and defines VAT_PUSH. The fragment shader has the placeholders
// ${num_msaa_samples} (VAT_MSAA_SAMPLES), ${write_pressure} (VAT_WRITE_PRESSURE, 0 or 1),
// ${sample_offsets} (the declaration of u_sample_offsets, empty without MSAA) and
// ${gsi_model}, the model's GLSL (IGSIModel::glsl_force_per_projected_area()).
// The per-frame values are the `Frame` block (binding ${frame_binding}, declared identically in both stages),
// the per-draw ones the `PushConstants` block.
// The targets and what they resolve to:
//   0: (force per projected area f, 1)      -> (mean f, coverage c)
//   1: (r x f, 1 / max(cos_d, min_cos))     -> (mean r x f, wetted-area weight)
//   2: (pressure, 0, 0, 0)                  -> (mean pressure), only if VAT_WRITE_PRESSURE
// Leeward fragments still occlude but write zeros; they are evaluated on the CPU.
inline constexpr const char* g_buffer_vertex_shader = R"GLSL(
layout (location = 0) in vec3 a_position;
layout (location = 1) in vec3 a_normal;

VAT_PUSH PushConstants
{
    mat4 u_model;
    mat3 u_normal_matrix;
};

layout(std140, binding = ${frame_binding}) uniform Frame
{
    mat4 u_view_projection;
    vec3 u_v_rel__m_per_s;
    float u_surface_temp__K;
    float u_min_cos_delta;
    float u_edge_on_threshold; // vat::edge_on_threshold(|v_rel|), the leeward classification the CPU uses too.
};

layout (location = 0) out vec3 v_position;
layout (location = 1) flat out vec3 v_normal;

void main()
{
    vec4 body_position = u_model * vec4(a_position, 1.0);
    v_position = body_position.xyz;
    v_normal = normalize(u_normal_matrix * a_normal);
    gl_Position = u_view_projection * body_position;
}
)GLSL";

inline constexpr const char* g_buffer_fragment_shader = R"GLSL(
#define VAT_MSAA_SAMPLES ${num_msaa_samples}
#define VAT_WRITE_PRESSURE ${write_pressure}

layout(std140, binding = ${frame_binding}) uniform Frame
{
    mat4 u_view_projection;
    vec3 u_v_rel__m_per_s;
    float u_surface_temp__K;
    float u_min_cos_delta;
    float u_edge_on_threshold; // vat::edge_on_threshold(|v_rel|), the leeward classification the CPU uses too.
};
// Sample positions relative to the pixel centre, in pixels (GL_SAMPLE_POSITION - 0.5), as a
// constant array: const vec2 u_sample_offsets[VAT_MSAA_SAMPLES] = vec2[](...); (MSAA only).
${sample_offsets}

// The GSI model: vec3 gsi_force_per_projected_area(vec3 n, vec3 v_rel, float surface_temp)
// and its own uniforms.
${gsi_model}

layout (location = 0) in vec3 v_position;
layout (location = 1) flat in vec3 v_normal;

layout (location = 0) out vec4 g_force;
layout (location = 1) out vec4 g_torque;
#if VAT_WRITE_PRESSURE
layout (location = 2) out vec4 g_pressure;
#endif

void main()
{
#if VAT_MSAA_SAMPLES > 1
    // The position at the mean of the samples the triangle covers. It is affine across the
    // triangle and r x f is linear in r, so this gives the torque of shading every sample.
    vec2 offset_sum = vec2(0.0);
    float count = 0.0;
    for (int s = 0; s < VAT_MSAA_SAMPLES; ++s)
    {
        if ((gl_SampleMaskIn[0] & (1 << s)) != 0)
        {
            offset_sum += u_sample_offsets[s];
            count += 1.0;
        }
    }
    vec2 offset = offset_sum / max(count, 1.0);
    vec3 position = v_position + dFdx(v_position) * offset.x + dFdy(v_position) * offset.y;
#else
    vec3 position = v_position; // the pixel centre, the only sample
#endif

    g_force = vec4(0.0);
    g_torque = vec4(0.0);
#if VAT_WRITE_PRESSURE
    g_pressure = vec4(0.0);
#endif
    float n_dot_v = dot(v_normal, u_v_rel__m_per_s);
    // Culling goes by winding, so a triangle whose normal disagrees with it can still land
    // here; leeward triangles are evaluated on the CPU.
    if (n_dot_v > u_edge_on_threshold)
    {
        float cos_d = n_dot_v / length(u_v_rel__m_per_s);
        vec3 f = gsi_force_per_projected_area(v_normal, u_v_rel__m_per_s, u_surface_temp__K);
        g_force = vec4(f, 1.0);
        g_torque = vec4(cross(position, f), 1.0 / max(cos_d, u_min_cos_delta));
#if VAT_WRITE_PRESSURE
        g_pressure = vec4(-dot(f, v_normal) * cos_d, 0.0, 0.0, 0.0);
#endif
    }
}
)GLSL";

// Pass 2: sum the loads over the pixels. A gpu::ShaderSource template (no #version line) with the
// placeholder ${write_pressure} (VAT_WRITE_PRESSURE, 0 or 1) and the layout constants of
// pixel_shader_sources.h: ${workgroup_size}, ${pixels_per_invocation_axis}, ${tile_size},
// ${num_invocations}, ${first_stride} and the binding numbers ${partials_binding},
// ${force_sampler_binding}, ${torque_sampler_binding}, ${pressure_sampler_binding} and
// ${pressure_image_binding}.
//
// The G-buffer read here is the single-sample one of pass 1 (resolved, with MSAA). It
// already holds the loads, so this pass only scales and sums them.
//
// Each workgroup (${workgroup_size}^2 invocations) covers a ${tile_size}^2 pixel tile (every invocation sums its
// own ${pixels_per_invocation_axis}^2 block in a fixed order); the workgroup then reduces its ${num_invocations} sums
// as a binary tree in shared memory.
// All orders are fixed, so the result is bit-for-bit reproducible on a given GPU and driver.
// One partial sum per workgroup is written out and summed on the CPU in double.
inline constexpr const char* integration_shader = R"GLSL(
#define VAT_WRITE_PRESSURE ${write_pressure}

layout(local_size_x = ${workgroup_size}, local_size_y = ${workgroup_size}) in;

// Per dispatch (a push block: it is one float, updated every call).
VAT_PUSH PushConstants
{
    float u_pixel_area;
};

// Binding numbers are unique across the program (Vulkan has one namespace). (On the OpenGL
// backend a sampler binding is its texture unit and an image binding its image unit.)
layout(binding = ${force_sampler_binding}) uniform sampler2D u_g_force;
layout(binding = ${torque_sampler_binding}) uniform sampler2D u_g_torque;
#if VAT_WRITE_PRESSURE
layout(binding = ${pressure_sampler_binding}) uniform sampler2D u_g_pressure;
#endif

// Two entries per workgroup: (force, wetted area) and (torque, windward pixels, each
// weighted by its coverage).
layout(std430, binding = ${partials_binding}) buffer Partials
{
    vec4 partials[];
};

#if VAT_WRITE_PRESSURE
layout(r32f, binding = ${pressure_image_binding}) uniform writeonly image2D u_pressure;
#endif

shared vec4 s_force[${num_invocations}];
shared vec4 s_torque[${num_invocations}];

// The loads of pass 1, with MSAA the means over all samples, so a pixel the windward
// surface covers only partly already carries only that part of the load.
void accumulate_pixel(ivec2 pixel, inout vec4 force, inout vec4 torque)
{
    ivec2 size = textureSize(u_g_force, 0);
    if (pixel.x >= size.x || pixel.y >= size.y)
    {
        return;
    }

    float pressure = 0.0;
    vec4 force_mean = texelFetch(u_g_force, pixel, 0);
    float coverage = force_mean.w;
    if (coverage > 0.0)
    {
        vec4 torque_mean = texelFetch(u_g_torque, pixel, 0);
        force += vec4(force_mean.xyz, torque_mean.w) * u_pixel_area;
        torque += vec4(torque_mean.xyz * u_pixel_area, coverage);
#if VAT_WRITE_PRESSURE
        // The pressure is a property of the surface, so it is not scaled by the coverage.
        pressure = texelFetch(u_g_pressure, pixel, 0).x / coverage;
#endif
    }
#if VAT_WRITE_PRESSURE
    imageStore(u_pressure, pixel, vec4(pressure));
#endif
}

void main()
{
    uint local_index = gl_LocalInvocationIndex;

    vec4 force = vec4(0.0);
    vec4 torque = vec4(0.0);
    ivec2 block = ivec2(gl_WorkGroupID.xy) * ${tile_size} + ivec2(gl_LocalInvocationID.xy) * ${pixels_per_invocation_axis};
    accumulate_pixel(block + ivec2(0, 0), force, torque);
    accumulate_pixel(block + ivec2(1, 0), force, torque);
    accumulate_pixel(block + ivec2(0, 1), force, torque);
    accumulate_pixel(block + ivec2(1, 1), force, torque);

    s_force[local_index] = force;
    s_torque[local_index] = torque;
    barrier();

    for (uint stride = ${first_stride}u; stride > 0u; stride >>= 1u)
    {
        if (local_index < stride)
        {
            s_force[local_index] += s_force[local_index + stride];
            s_torque[local_index] += s_torque[local_index + stride];
        }
        barrier();
    }

    if (local_index == 0u)
    {
        uint group = gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x;
        partials[2u * group] = s_force[0];
        partials[2u * group + 1u] = s_torque[0];
    }
}
)GLSL";

} // namespace vat::loads::pixel_glsl
