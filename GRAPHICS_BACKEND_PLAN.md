# Plan: decouple AeroSat from OpenGL, then add Vulkan

> **First action after approval:** save this document unchanged as `GRAPHICS_BACKEND_PLAN.md` in the repository root, next to `README.md` and `todo.md`. It is not committed unless you ask.

## Context

All GPU work is tied to OpenGL 4.3 core (GLEW + GLFW):
- **Visibility:** `ShadingPipeline` with `BinaryShader` / `CoPShader`.
- **Per-pixel loads:** `PixelForceTorqueCalculator` with `PixelLoadIntegrator`.
- **GLSL-vs-C++ test.**

Each GPU object creates its own hidden GLFW context, and GL types leak through public headers (`shading_pipeline.h`).

**Goal**
1. Move OpenGL into one isolated backend behind a small, purpose-built device layer (a thin "RHI", rendering hardware interface). All algorithms are then written once against that layer.
2. Add a Vulkan 1.3 backend that implements the same layer.

The backend is chosen at one central point at runtime, never per class.

**Decisions taken with the user**
- Selection is a runtime global default (plus an env var, plus `vat.setBackend` in MATLAB). Both backends are compiled in.
- A thin RHI, not per-algorithm backend classes.
- Vulkan 1.3: dynamic rendering, dynamic depth state, synchronization2.

---

## 1. Inventory: every place GL is used

### 1a. Backend code (`src/gl/`, namespace `vat::gl`, target `Vat::gl`)

The loader is **GLEW**. glad is not used anywhere.

| File | What it does with GL | Leaks GL into its header? |
|---|---|---|
| `glfw_opengl_context.{h,cpp}` | `glfwInit` / `WindowHint(4.3 core, hidden)` / `CreateWindow` / `MakeContextCurrent` / `Terminate`, `glewInit`. Static `s_liveContexts` and `s_glewInitialized` (not thread-safe). | **Yes.** `<GL/glew.h>`, `<GLFW/glfw3.h>`, `GLFWwindow*` |
| `scoped_context.h` | `glfwGetCurrentContext` / `glfwMakeContextCurrent`, saving and restoring the current context | **Yes** |
| `gl_helpers.{h,cpp}` | `GLCall`, `glGetError` | **Yes.** `<GL/glew.h>` |
| `vertex_buffer_layout.h` | `GL_FLOAT`, `GL_UNSIGNED_INT` in the header | **Yes.** `<GL/glew.h>` |
| `vertex_array.cpp` | `glGen/BindVertexArray`, `glVertexAttrib(I)Pointer`. The VAO is never deleted (leak). | Transitive |
| `vertex_buffer.cpp` | `glGenBuffers`, `glBufferData(GL_ARRAY_BUFFER, STATIC_DRAW)` | No |
| `frame_buffer.cpp` | FBO plus a depth **renderbuffer** `GL_DEPTH_COMPONENT24` (MSAA or not), `glFramebufferTexture2D`, `glDrawBuffers`, `glCheckFramebufferStatus`, `glClear(DEPTH)`, `glBlitFramebuffer` (MSAA resolve) | Raw GL enums passed as `unsigned` |
| `texture_2d.cpp` | `glTexStorage2D[Multisample]`, `glTexParameteri`, `glBindImageTexture`, `glClearTexImage` (gated on `GLEW_VERSION_4_4`, otherwise a scratch-FBO clear), `glGetTexImage` (row 0 at the bottom) | Raw GL enums in the ctor, `get_texture_id()` |
| `shader.cpp`, `compute_shader.cpp` | Compile and link, `glUniform*` **by name**, `glDispatchCompute`. Link status is never checked. | API is name-based |
| `shader_storage_buffer.cpp` | `glBufferData(SSBO)`, `glBindBufferBase`, `glClearBufferData`, `glGetBufferSubData` | `get_buffer_id()` |
| `memory_barrier.cpp` | `glMemoryBarrier` | No (already abstract) |
| `flow_camera.cpp` | Pure glm, but in GL convention: `glm::ortho` gives NDC z in [-1, 1], y up | No |
| `shader_source.cpp` | Pure `${}` templating | No |

### 1b. Algorithm code that calls GL or GL wrappers directly

**`src/shading/shading_pipeline.{h,cpp}`**
- Owns a `GlfwOpenGLContext`; its header leaks glew/glfw to every includer, including the MEX gateway.
- `glGetIntegerv(GL_MAX_TEXTURE_SIZE / GL_MAX_RENDERBUFFER_SIZE)` (cpp:45-55).
- `ScopedCurrentContext` in `shade()`.

**`src/shading/binary_shader/binary_shader.{h,cpp}`**
- `glGetIntegerv(GL_MAX_SAMPLES)`.
- Global state: `GL_MULTISAMPLE`, `GL_DEPTH_TEST`, cull back, CCW.
- `DepthStateGuard`.
- Two passes (`GL_LESS` with writes, then `GL_LEQUAL` without), with `glDrawArrays` per mesh.
- Members are `gl::FrameBuffer` / `Shader` / `VertexArray`.
- Shader: `shaders/id_shader.h`.

**`src/shading/cop_shader/cop_shader.{h,cpp}`**
- Same structure as Binary, plus a `GL_POINTS` pass.
- No `gl_PointSize` write; it relies on GL's default of 1 px.

**`src/shading/visibility_reducer.{h,cpp}`**
- An SSBO of `uint`.
- Unused `reduce(GL texture name)` plus a compute shader.

**`src/loads/pixel_force_torque_calculator.cpp`**
- Own context.
- `glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES / GL_MAX_SAMPLES)`.
- `glGetMultisamplefv(GL_SAMPLE_POSITION)`.
- `glViewport`, cull/depth/multisample state, per-mesh uniforms, `glDrawArrays`.
- G-buffer of 2-3 RGBA32F targets (MSAA), with a blit resolve.
- The header is clean (pimpl `GpuState`).

**`src/loads/pixel_load_integrator.{h,cpp}`**
- **Its header exposes `gl::ComputeShader` / `ShaderStorageBuffer` / `Texture2D`.**
- Sampler uniforms set by name, `glBindImageTexture` (R32F), `glDispatchCompute`, `glMemoryBarrier`, `glGetBufferSubData`, `glGetTexImage`.

### 1c. GLSL, and the GL-shaped contract with the GSI models

**Shader sources** (`#version 430 [core]`, no extensions, embedded as `R"GLSL(...)"` headers):
- `src/loads/shaders/pixel_loads_glsl.h`: G-buffer VS/FS and the integration CS.
- `src/shading/{binary,cop}_shader/shaders/id_shader.h`.
- The VisibilityReducer CS.

**Problems for Vulkan:**
- Every uniform is a plain uniform, set by name. This includes `u_sample_offsets[N]`.
- Varyings have no `location`.
- Samplers have no binding.

**GSI contract** (`src/loads/Igsi_model.h:14-100`):
- `GlslUniform{name, variant<float,int>}`, plus `glsl_force_per_projected_area()` / `glsl_uniforms(aero)`.
- Each model GLSL snippet **declares its own loose `uniform u_gsi_*`**:
  - `src/gsi_models/shaders/{cook,maxwell,newton,schaaf_chambre,sentman,storch}_glsl.h`
  - `common_glsl.h`
  - `src/projected_area/shaders/projected_area_glsl.h`
- Maxwell, Schaaf–Chambre and Sentman read the host's `u_min_cos_delta`.
- The models themselves make no GL calls. The only consumers are `pixel_force_torque_calculator.cpp:271-281` and `test_glsl_matches_cpp.cpp:110-120`.

### 1d. Build, tests, bindings, docs

**Build**
- `pixi.toml:17-18` (`glew`, `glfw`).
- `src/gl/CMakeLists.txt:2-4,46` (PUBLIC `OpenGL::GL glfw GLEW::GLEW`).
- `src/shading/CMakeLists.txt:22` (PUBLIC `Vat::gl`).
- `src/loads/CMakeLists.txt:27` (PRIVATE `Vat::gl`).
- `pixel_sizing.cpp`, which is pure CPU, lives in `shading`. So `remesh_obj` and the MEX gateway pull in GL only for `suggest_num_pixel`.

**Tests**

| File | GL use |
|---|---|
| `test/gl/CMakeLists.txt`, `test/shading/CMakeLists.txt` | `find_package` GL / glfw / GLEW directly |
| `test/gl/test_texture_2d.cpp` | Raw `glTexSubImage2D`, GL enums |
| `test/shading/test_binary_shader.cpp`, `test_cop_shader.cpp`, `test_viewport.cpp` | Three copies of a hand-rolled `glfwInit` / `glewInit` / `glfwTerminate` fixture, which bypasses the context refcount |
| `test/gsi_models/test_glsl_matches_cpp.cpp` | Compute harness with name-based uniforms |
| `test/shading/test_pixel_sizing.cpp` | Not built; raw `glGetIntegerv` |

- There is no skip-if-no-GPU logic anywhere.
- These go through the GPU only indirectly: `test/loads/*`, `unit_test_pipeline.cpp`, `integration_test_pipeline.cpp`, `test_pixel_projected_area.cpp`.

**Bindings and examples**
- `bindings/matlab/mex_gateway.cpp` gets GL only transitively through `shading_pipeline.h:10`. `none.setLogLevel` (:893) is the model for a global setter.
- `matlab/+vat/setLogLevel.m` is the model for `vat.setBackend`.
- Examples make no direct GL calls.
- `cmake/stage_matlab_bin.cmake:66-74` would stage a conda `vulkan-1.dll`.

**Docs**
- README :12, :45-47, :226-229, :280.
- `docs/architecture.md` :39, :101-109, :136-149, :185-241, :261-278, :299-352.
- `.claude/CLAUDE.md` (Architecture: GPU shading, Pixel).
- `AGENTS.md` (stale).

**Environment:** the pixi env already contains `libvulkan-loader`, `shaderc`, `glslang` and `spirv-tools`, but only transitively (through VTK, then ffmpeg). It has **no `libvulkan-headers`**.

---

## 1.5 Could an existing open-source library make this cheaper?

**Hard requirements** a library must meet (taken from the inventory above):
- **R1:** RGBA32F multisampled render targets with an *averaging* resolve.
- **R2:** fragment-shader writes to storage buffers, plus `early_fragment_tests` (Binary/CoP).
- **R3:** shaders compiled **at runtime** from injected text (`${gsi_model}`).
- **R4:** compute with shared memory and `barrier()` (the deterministic reduction).
- **R5:** headless, with synchronous readback.
- **R6:** `gl_SampleMaskIn` plus known sample positions.
- **R7:** usable from pixi/conda-forge on Windows and shippable next to the MATLAB mex file.

| Library | GL | Vulkan | conda-forge | Verdict |
|---|---|---|---|---|
| **wgpu-native** (WebGPU, Rust, C API) | yes (downlevel, WGL) | yes (+ D3D12) | **yes** (29.0.1) | **Only real candidate.** One implementation covers Vulkan, D3D12 and GL. Shaders: our GLSL goes through shaderc to SPIR-V, then naga. Open points that would need a prototype first: R1 is outside the WebGPU core (rgba32float MSAA/resolve needs the native *adapter-specific format features*), naga's acceptance of `early_fragment_tests`, `invariant` and `SampleMask`, and push constants (a native feature). The C API is still changing between releases. |
| Diligent Engine | yes | yes | no (vendored, large) | Good feature fit (runtime GLSL, pixel-shader UAVs, resolve), but a heavy dependency with a long build. Its GL backend needs a native window or attaching to a context. More dependency than the code it saves. |
| bgfx | yes | yes | no | Its own shader dialect, compiled by an offline tool (conflicts with R3), and readback is asynchronous and frame-delayed (R5). Ruled out. |
| LLGL | yes | yes | no | Light, but a small community and thin docs; SPIR-V would still be compiled by us. Saves little. |
| NVRHI | **no** | yes (+ D3D) | no | No OpenGL. Ruled out. |
| sokol_gfx | yes | **no** | – | No Vulkan. Ruled out. |
| Kompute | no | compute only | no | No rasterisation. Ruled out. |

**Vulkan helper libraries:**
- On conda-forge: **VMA** (`vulkan-memory-allocator` 3.5), **volk**, **shaderc**, `libvulkan-headers`, `spirv-reflect`.
- `vk-bootstrap` is not packaged. It is small and MIT-licensed, so FetchContent would do.

### 1.6 Costs and benefits of reusing a solution

**Baseline (measured, lines including comments)**
- `src/gl` wrappers: about 1,490.
- GL-using algorithm code: `src/shading` about 1,060, pixel path about 650.
- GLSL harness test: 220.

The line counts below are **rough estimates**. Use them to compare the options, not as a schedule.

**Common to options A-C: step 1.** It costs the same whichever second backend is chosen:
- RHI headers and backend selection: about 500 lines.
- `GlDevice` adapter over the existing wrappers: about 700.
- Algorithm ports: roughly net zero, since GL calls become RHI calls.
- New tests (`test/gpu`, golden, shader-compile): about 600.

| | **A: raw Vulkan** | **B: Vulkan + helper libs** (VMA, volk, shaderc, vk-bootstrap) | **C: wgpu-native** as 2nd backend | **D: full library** replaces RHI and GL (e.g. Diligent) |
|---|---|---|---|---|
| New backend code we write and maintain | ~4,000-5,000 lines | ~2,500-3,500 lines | ~1,200-1,800 lines | No RHI or backends, but the ~1,700 lines of algorithm code are rewritten against its API, plus ~200 lines of build glue |
| What the library takes over | nothing | memory allocation (VMA), function loading (volk), instance/device/queue selection (vk-bootstrap), GLSL→SPIR-V (shaderc) | all of B, **plus** barriers and image layouts (automatic), descriptor pools, submission, validation; D3D12 comes free | everything, including GL |
| What we still write ourselves | everything: sync, layouts, descriptors, staging, render passes | sync2 barriers, image layouts, descriptor sets, dynamic rendering, resolve, staging/readback | mapping `IDevice` onto WebGPU objects (bind-group layouts, encoders, map/poll readback); shaderc stays ours | integration only |
| Typical bug class | Vulkan sync and layout bugs (hard to find) | same, but fewer (no allocator, no init code) | mostly API-usage errors, which wgpu reports with clear messages | the library's own behaviour |
| New dependency | Vulkan loader + headers | + 3 small, stable C/C++ libs (VMA, volk on conda-forge; vk-bootstrap via FetchContent) | + one Rust-built DLL; **its C API still changes between releases** | very large source tree, not on conda-forge, long build |
| Bit-exact OpenGL golden reference kept? | yes | yes | yes | **no** (the GL path becomes the library's) |
| Feature risk (R1-R6) | none: full Vulkan | none | **open**: RGBA32F MSAA resolve, naga's handling of our GLSL (would need a prototype first) | low, but a large adoption effort |

**Runtime: what changes, and what does not**
- **GPU time per evaluation is the same in A-C.** The same shaders run in the same passes: rasterisation, resolve, compute reduction.
  - wgpu adds bounds checks to shader buffer access by default, which may cost a few percent of shader time (not measured).
- **CPU overhead per evaluation** is recording, submit and wait-for-readback. It only matters when the GPU part is small (small `num_pixel`, few triangles, many evaluations in a MATLAB loop). At typical sizes (`num_pixel` ≥ ~1000) the GPU work dominates.
  - **A/B:** the lowest overhead possible. Command buffers can be pre-recorded and only re-submitted. One fence wait per evaluation.
  - **C:** wgpu's validation and resource tracking on every command, plus an asynchronous `map` + `poll(wait)` for readback. That is more CPU time per evaluation than native Vulkan.
- **Startup (constructor):** every Vulkan-capable option compiles GLSL to SPIR-V with shaderc. C additionally translates SPIR-V through naga. This is a one-off cost per object, reduced by caching.
- **Determinism:** kept in every option. The reductions stay free of atomics, and only the API underneath changes.
- **Deployment (`matlab/bin`):**
  - A/B: the shaderc DLL. The Vulkan loader comes from the GPU driver.
  - C: also `wgpu_native.dll`.
  - D: the library's DLLs.

**Benefits of reuse**
- Less code to write and maintain, especially the error-prone Vulkan parts (synchronisation, memory).
- Mature, tested libraries.
- With C: automatic barriers and good validation messages, and D3D12 at no extra cost.

**Costs of reuse**
- Dependencies to pin and update; with C, API changes between releases.
- Less control: a feature the library does not expose (R1 on wgpu) is a blocker or needs a workaround.
- With C: an extra shader translation layer, which makes shader bugs harder to trace.
- Possibly more CPU overhead per evaluation (C).
- The library's API has to be learned.

**Decision (2026-12-08): option B.** The comparison above is kept as the rationale.
1. **Keep the thin RHI and our own OpenGL backend.** The GL backend stays the bit-exact reference.
2. **The second backend is native Vulkan 1.3** in `src/vk`. It reuses these libraries:

   | Library | Source | Job |
   |---|---|---|
   | **vk-bootstrap** | FetchContent, MIT | instance, physical-device and queue selection, validation-layer setup |
   | **volk** | conda-forge | function loading |
   | **VMA** | conda-forge `vulkan-memory-allocator` | buffer and image memory |
   | **shaderc** | conda-forge | runtime GLSL → SPIR-V |
   | **libvulkan-headers**, **libvulkan-loader** | conda-forge | Vulkan API and loader |

   We still write ourselves: synchronization2 barriers and image layouts, descriptor sets, dynamic rendering and resolve, staging/readback (estimated 2,500-3,500 lines).
3. **Not chosen:**
   - **C (wgpu-native):** open feature risk on R1 and R6, a C API that still changes, and more CPU overhead per evaluation.
   - **D (full library):** a much larger dependency, the golden reference is lost, and all algorithm code would still be rewritten.
   - **No prototype phase is needed.** Option B has no feature risk: everything it uses is core Vulkan 1.3.

---

## 2. Target architecture

### 2.0 Diagrams

Today: GL reaches into every GPU consumer and into public headers.

```mermaid
flowchart LR
    subgraph today["Today"]
        SP["shading::ShadingPipeline<br/>(owns GlfwOpenGLContext)"] --> BS["BinaryShader / CoPShader<br/>(gl::FrameBuffer, Shader, VAO)"]
        PFC["loads::PixelForceTorqueCalculator<br/>(owns GlfwOpenGLContext)"] --> PLI["PixelLoadIntegrator<br/>(gl::ComputeShader, SSBO, Texture2D)"]
        GSI["gsi_models::*<br/>GLSL with loose uniforms"] -. "glsl_uniforms() by name" .-> PFC
        BS --> GL["src/gl wrappers<br/>GLEW + GLFW + OpenGL 4.3"]
        PLI --> GL
        PFC --> GL
        SP --> GL
        MEX["MATLAB mex / examples / tests"] -- "includes shading_pipeline.h<br/>(leaks glew/glfw)" --> SP
        TST["test/shading fixtures"] -- "raw glfwInit/glewInit" --> GL
    end
```

Target: the algorithms see only `vat::gpu`, and one central factory picks the backend.

```mermaid
flowchart TB
    USER["User code / MATLAB<br/>vat::gpu::set_default_backend()<br/>vat.setBackend('vulkan')<br/>env VAT_GPU_BACKEND"]
    subgraph algorithms["Backend-independent algorithms"]
        SP["shading::ShadingPipeline"] --> BIN["BinaryShader / CoPShader"]
        PFC["loads::PixelForceTorqueCalculator"] --> PLI["PixelLoadIntegrator"]
        PPA["projected_area::PixelProjectedArea"] --> PFC
        GSI["gsi_models::* (GLSL body + parameter list)"] -.-> PFC
    end
    subgraph gpu["src/gpu  (vat::gpu, no graphics headers)"]
        IF["IDevice, IBuffer, ITexture,<br/>IGraphicsPipeline, IComputePipeline, ICommandList"]
        SEL["backend.h: set_default_backend()<br/>default_backend()"]
        UTIL["ShaderSource, FlowCamera"]
    end
    RT["gpu_runtime: create_device()<br/>THE central selection point"]
    subgraph backends["Backends (only place with API headers)"]
        GLB["src/gl: GlDevice<br/>GLEW + GLFW, own hidden context"]
        VKB["src/vk: VkDevice<br/>Vulkan 1.3 + vk-bootstrap, volk, VMA, shaderc"]
    end
    USER --> SEL
    BIN --> IF
    PLI --> IF
    SP -- "constructor" --> RT
    PFC -- "constructor" --> RT
    RT --> SEL
    RT -- "Backend::OpenGL" --> GLB
    RT -- "Backend::Vulkan" --> VKB
    GLB -. implements .-> IF
    VKB -. implements .-> IF
```

RHI interfaces (detail in 2a):

```mermaid
classDiagram
    class IDevice {
        <<interface>>
        +backend() Backend
        +limits() Limits
        +sample_positions(n) vector~vec2~
        +clip_correction() mat4
        +create_buffer(BufferDesc) IBuffer
        +create_texture(TextureDesc) ITexture
        +create_pipeline(GraphicsPipelineDesc) IGraphicsPipeline
        +create_pipeline(ComputePipelineDesc) IComputePipeline
        +begin() ICommandList
        +submit_and_wait(ICommandList)
        +read_back(IBuffer, span)
        +read_back(ITexture) vector~float~
    }
    class ICommandList {
        <<interface>>
        +begin_render_pass(RenderPassDesc)
        +bind_pipeline(IGraphicsPipeline)
        +bind_vertex_buffers(span)
        +bind(Bindings)
        +push_constants(span)
        +draw(first, count)
        +end_render_pass()
        +clear_buffer(IBuffer)
        +dispatch(IComputePipeline, Bindings, push, x, y, z)
    }
    class IBuffer { <<interface>> +size() +upload(span, offset) }
    class ITexture { <<interface>> +desc() TextureDesc }
    class GlDevice
    class VkDevice
    IDevice <|.. GlDevice
    IDevice <|.. VkDevice
    IDevice ..> ICommandList : creates
    IDevice ..> IBuffer : creates
    IDevice ..> ITexture : creates
    ShadingPipeline --> IDevice : owns
    PixelForceTorqueCalculator --> IDevice : owns
    BinaryShader --> IDevice : uses
    PixelLoadIntegrator --> IDevice : uses
```

Migration order (every arrow is a commit point with all tests green):

```mermaid
flowchart LR
    M0["M0 golden test"] --> M1["M1 hygiene,<br/>header leaks"] --> M2["M2 Vulkan-compatible GLSL<br/>(still GL)"] --> M3["M3 src/gpu + GlDevice"] --> M4["M4 GLSL harness"] --> M5["M5 shading"] --> M6["M6 pixel path"] --> M7["M7 seal boundary,<br/>set_default_backend"]
    M7 --> V1["V1 build plumbing<br/>(vulkan, volk, VMA, shaderc, vk-bootstrap)"] --> V2["V2 VkDevice core:<br/>buffers, compute"] --> V3["V3 graphics:<br/>MSAA, resolve, pipelines"] --> V4["V4 pixel path,<br/>parity tests"] --> V5["V5 Vulkan on by default<br/>in builds, MATLAB, docs"]
```

### 2.1 Module layout

```
core ── geometry
gpu            (NEW, vat::gpu)    interfaces + Backend selection + ShaderSource + FlowCamera; links glm/spdlog only
gl             (vat::gl)          OpenGL backend: today's wrappers + GlDevice : gpu::IDevice    (glew, glfw, OpenGL)
vk             (NEW, vat::vk)     Vulkan 1.3 backend: VkDevice : gpu::IDevice (vulkan, volk, VMA, vk-bootstrap, shaderc)
gpu_runtime    (NEW target in src/gpu/) gpu::create_device(): links gpu PUBLIC, backends PRIVATE (breaks the cycle)
shading, loads link gpu + gpu_runtime; nobody else links a backend
```

- **No GL or Vulkan type appears in any header outside `src/gl` and `src/vk`.** This is enforced by a prek/CTest grep check: no `#include <GL/`, `GLFW`, `vulkan` outside those folders.
- Each consumer gets its own device. A GL device owns one hidden context, exactly as today, so the MATLAB multi-object behaviour is unchanged. The Vulkan devices share one refcounted `VkInstance` / `VkDevice` internally and each has its own command pool and fence.
- `ScopedCurrentContext` moves *inside* `GlDevice`: every device call scopes the context. Consumers never see contexts again.

### 2a. Proposed interfaces (`src/gpu/`, namespace `vat::gpu`)

```cpp
enum class Backend { OpenGL, Vulkan };
enum class Format { RGBA32F, R32F, Depth };          // Depth: GL D24 (as today), VK D32F
enum class BufferUsage { Vertex, Storage, Uniform };
enum TextureUsage : uint32_t { RenderTarget=1, DepthTarget=2, Sampled=4, Storage=8 };
enum class ShaderStage { Vertex, Fragment, Compute };
enum class Topology { Triangles, Points };
enum class CompareOp { Less, LessEqual };
enum class VertexFormat { Float3, UInt1 };

struct Limits { uint32_t max_texture_size, max_color_samples, max_depth_samples; };
struct BufferDesc  { size_t size_bytes; BufferUsage usage; bool host_readable = false; };
struct TextureDesc { uint32_t width, height; Format format; uint32_t samples = 1; uint32_t usage; };
struct VertexInput { uint32_t location, buffer_slot; VertexFormat format; };
struct GraphicsPipelineDesc {
    std::string vertex_glsl, fragment_glsl;            // no #version; backend adds the preamble
    std::vector<VertexInput> inputs; Topology topology = Topology::Triangles;
    bool cull_back = true;                             // CCW front, as today
    CompareOp depth_compare = CompareOp::Less; bool depth_write = true;
    std::vector<Format> color_formats; uint32_t samples = 1; uint32_t push_constant_bytes = 0;
};
struct ComputePipelineDesc { std::string glsl; uint32_t push_constant_bytes = 0; };

class IBuffer  { public: virtual ~IBuffer() = default; virtual size_t size() const = 0;
                 virtual void upload(std::span<const std::byte>, size_t offset = 0) = 0; };
class ITexture { public: virtual ~ITexture() = default; virtual const TextureDesc& desc() const = 0; };
class IGraphicsPipeline { public: virtual ~IGraphicsPipeline() = default; };
class IComputePipeline  { public: virtual ~IComputePipeline() = default; };

struct Bindings {                                     // one binding namespace (Vulkan set 0), unique numbers
    std::vector<std::pair<uint32_t, IBuffer*>>  uniform_buffers, storage_buffers;
    std::vector<std::pair<uint32_t, ITexture*>> sampled_textures, storage_images;
};
struct RenderPassDesc {
    std::vector<ITexture*> color; ITexture* depth = nullptr;
    std::vector<ITexture*> resolve;                    // optional: MSAA average-resolve targets
    glm::vec4 clear_color{0.0f}; float clear_depth = 1.0f;
};

class ICommandList {   // recorded in order; the backend inserts conservative barriers between commands
public:
    virtual ~ICommandList() = default;
    virtual void begin_render_pass(const RenderPassDesc&) = 0;  // viewport = full target
    virtual void bind_pipeline(IGraphicsPipeline&) = 0;
    virtual void bind_vertex_buffers(std::span<IBuffer* const>) = 0;
    virtual void bind(const Bindings&) = 0;
    virtual void push_constants(std::span<const std::byte>) = 0;   // <= 128 B
    virtual void draw(uint32_t first_vertex, uint32_t vertex_count) = 0;
    virtual void end_render_pass() = 0;                          // performs the resolve, if any
    virtual void clear_buffer(IBuffer&, uint32_t value = 0) = 0;
    virtual void dispatch(IComputePipeline&, const Bindings&, std::span<const std::byte> push,
                          uint32_t x, uint32_t y = 1, uint32_t z = 1) = 0;
};

class IDevice {
public:
    virtual ~IDevice() = default;
    virtual Backend backend() const = 0;
    virtual Limits limits() const = 0;
    virtual std::vector<glm::vec2> sample_positions(uint32_t samples) const = 0; // offsets from pixel centre, in pixels
    virtual glm::mat4 clip_correction() const = 0;      // GL: identity; VK: z [-1,1] -> [0,1]
    virtual std::unique_ptr<IBuffer>  create_buffer(const BufferDesc&, std::span<const std::byte> init = {}) = 0;
    virtual std::unique_ptr<ITexture> create_texture(const TextureDesc&) = 0;  // throws gpu::OutOfMemory
    virtual std::unique_ptr<IGraphicsPipeline> create_pipeline(const GraphicsPipelineDesc&) = 0; // throws ShaderError
    virtual std::unique_ptr<IComputePipeline>  create_pipeline(const ComputePipelineDesc&) = 0;
    virtual std::unique_ptr<ICommandList> begin() = 0;
    virtual void submit_and_wait(ICommandList&) = 0;    // GL: no-op; VK: submit + fence
    virtual void read_back(const IBuffer&, std::span<std::byte>) = 0;
    virtual std::vector<float> read_back(const ITexture&) = 0; // row 0 = bottom on every backend
};
```

**Rationale**
- The layer covers exactly what Binary, CoP, Pixel, the integration CS and the GLSL harness need, and nothing more.
- Binary's two passes become two pipelines that share one vertex module, so `invariant gl_Position` still holds.
- The "halve MSAA samples until allocation succeeds" loops catch `gpu::OutOfMemory`.
- `FlowCamera` multiplies its projection by `device.clip_correction()`.

### 2b. Where the backend is selected (the central point)

New in `src/gpu/backend.{h,cpp}`:

```cpp
namespace vat::gpu {
void set_default_backend(Backend);          // THE switch; atomic; affects objects created afterwards
Backend default_backend();                  // set value, else env VAT_GPU_BACKEND=opengl|vulkan, else OpenGL
std::vector<Backend> available_backends();  // compiled in (CMake VAT_ENABLE_OPENGL / VAT_ENABLE_VULKAN)
std::unique_ptr<IDevice> create_device(std::optional<Backend> = std::nullopt); // in gpu_runtime
}
```

**Who calls `create_device()`**
- `ShadingPipeline`, `PixelForceTorqueCalculator` and the GLSL test harness call it once, in their constructors.
- **Their public signatures do not change.**
- An object keeps its backend for its lifetime.
- An unavailable backend throws `std::runtime_error` with a clear message.

**MATLAB**
- `matlab/+vat/setBackend.m` and `getBackend.m` (copied from `setLogLevel.m`).
- These call `none.setBackend` / `none.getBackend` in `mex_gateway.cpp`, next to :893.

**CMake**
- Root `option(VAT_ENABLE_OPENGL ON)` and `option(VAT_ENABLE_VULKAN OFF→ON in step 2)` next to `BUILD_MATLAB_BINDINGS` (:16).
- They become compile definitions in `gpu_runtime` only.

### 2c. Shader strategy

1. **One GLSL source per shader for both backends.**
   - The sources are written in a Vulkan-compatible subset of GLSL and contain no `#version`.
   - The backend adds a preamble:
     - GL: `#version 430 core` + `#define VAT_GL 1` + `#define VAT_PUSH layout(std140, binding = 15) uniform`
     - VK: `#version 450` + `#define VAT_VULKAN 1` + `#define VAT_PUSH layout(push_constant) uniform`
   - Keep GL 4.3; no version bump is needed.
2. **Rules for those sources:**
   - No loose uniforms. Per-frame data goes in a `std140` UBO. Per-draw data (`u_model`, `u_normal_matrix`, Binary's `u_mark`) goes in a `VAT_PUSH` block of at most 128 B.
     - On GL that block is a small UBO, updated per draw by `GlDevice::push_constants`.
     - Each block has a C++ mirror struct with `alignas` and a `static_assert` on its size.
   - Explicit `layout(location)` on every varying, and `binding` on every UBO, SSBO, sampler and image.
     - Binding numbers are unique within a program, because Vulkan shares one namespace; GL is fine with that too.
     - `set` is omitted, which defaults to 0.
   - CoP's point VS writes `gl_PointSize = 1.0`. GL core ignores it.
3. **Templating:** keep `ShaderSource` `${}` (moved to `vat::gpu`) for the variants (`VAT_MSAA_SAMPLES`, `VAT_WRITE_PRESSURE`) and for `${gsi_model}`.
   - **MSAA sample offsets** become a `const vec2[]` literal generated from `device.sample_positions(n)` and printed with `%.9g`, so they round-trip exactly. That removes the uniform array and its std140 stride problem.
   - GL takes them from `glGetMultisamplefv`. VK uses the spec's standard sample locations (requires `standardSampleLocations`).
   - Each backend reports them in its own framebuffer y convention, which is consistent with its `dFdy`.
4. **GSI model parameters:** the change for the models is minimal.
   - The snippets **drop their `uniform` lines**.
   - At construction, the host calls `glsl_uniforms(AeroConditions{})` once and generates `layout(std140, binding = B) uniform GsiParameters { float u_gsi_density; ... int u_gsi_temperature_ratio_method; };`. Member names are unchanged, so the function bodies stay untouched.
   - Each evaluation packs the values into a UBO in that order (4 B each). It throws if the names, types or count change between calls.
   - When there are no parameters (ProjectedArea), no block is generated.
   - `u_min_cos_delta` moves into the host's frame UBO.
   - The doc comment in `Igsi_model.h` changes from "declares every uniform it reads" to "must not declare uniforms".
5. **Compilation:**
   - GL compiles the GLSL text, as today.
   - VK uses **runtime shaderc** to produce SPIR-V (target vulkan1.3), with an in-memory cache keyed by a hash of the source. It has to be runtime, because the `${gsi_model}` injection rules out precompiling.
   - Declare `shaderc`, `libvulkan-loader` and `libvulkan-headers` explicitly in `pixi.toml`.
6. **Early validation, no GPU needed:** a new test, `test/gpu/test_shader_compile.cpp`. For every shader, variant (MSAA 1/4/8 × pressure 0/1) and GSI model, it assembles the final source and compiles it with shaderc twice: once for target **opengl4.3** and once for **vulkan1.3**. This proves the sources are Vulkan-ready in step 1, before any Vulkan code exists.

---

## 3. Migration steps (each step ends with `pixi run test` green)

**Step 1: decouple from OpenGL (GL is the only backend)**

**M0. Safety net.**
- Add `test/regression/test_gpu_golden.cpp`, ctest label `golden`.
- It records the current GL outputs for fixed inputs: Binary and CoP visibility vectors (MSAA 1/4), Pixel force/torque/wetted area (MSAA 1/4, with pressure), and projected area. It uses fixtures from `test/*/geometries`.
- Values are compared **exactly**, because GL reductions are deterministic.
- Run `ctest --preset dev -L golden` after every later step. Steps M1-M7 must not change a single bit.

**M1. Hygiene, no behaviour change.**
- Fix the leaks:
  - `shading_pipeline.h` forward-declares the context or uses a pimpl.
  - Move `pixel_load_integrator.h` to private.
  - Take `vertex_buffer_layout.h` off `<GL/glew.h>`.
- Fix the VAO leak and add link-status checks.
- Replace the three hand-rolled GLFW test fixtures with one shared `test/support/gpu_test_context.h` that uses `GlfwOpenGLContext`.
- Build or delete `test_pixel_sizing.cpp`.
- Delete the unused `VisibilityReducer::reduce()` and its CS (todo.md item).
- Optionally move `pixel_sizing` out of `shading`, so `remesh_obj` drops GL.

**M2. Make the shaders Vulkan-compatible GLSL, still on GL.**
- Add `gl::UniformBuffer`.
- Convert every shader to the rules in 2c.2 and 2c.3: frame UBOs, the push block emulated as a UBO, locations, bindings, constant sample offsets.
- Change the GSI snippets plus the host block generation (2c.4) in `pixel_force_torque_calculator.cpp` and `test_glsl_matches_cpp.cpp`.
- Add `shaderc` to pixi and the shader-compile test (2c.6).
- Green check: all tests, the golden test unchanged, and every variant compiles for vulkan1.3.

**M3. Add the `src/gpu` layer.**
- Interfaces plus backend selection. Move `ShaderSource` and `FlowCamera` there (`vat::gpu`).
- `gl::GlDevice` implements `IDevice` on top of the existing wrappers. `gpu_runtime` provides `create_device()`, OpenGL only.
- New `test/gpu/` tests: buffer roundtrip, texture readback orientation, compute dispatch, MSAA resolve average, clear. They are parameterized over `available_backends()` and port the substance of `test/gl/test_texture_2d.cpp`.

**M4. Port the GLSL harness** (`test_glsl_matches_cpp.cpp`) to `gpu::IDevice`. It is the smallest consumer.

**M5. Port shading.**
- `VisibilityReducer`, `BinaryShader`, `CoPShader` and `ShadingPipeline` (limits come from `device.limits()`) move to `IDevice`. Their headers drop all `gl::` members.
- Shading tests use the shared fixture, now `gpu::create_device()`.
- The golden test must be bit-exact.

**M6. Port the pixel path.**
- `PixelLoadIntegrator` and `PixelForceTorqueCalculator::GpuState` (device, textures, pipelines; resolve through `RenderPassDesc::resolve`).
- The golden test must be bit-exact.

**M7. Seal the boundary.**
- `shading` and `loads` link `Vat::gpu` + `Vat::gpu_runtime` only. `Vat::gl` becomes PRIVATE to `gpu_runtime`.
- `test/gl` and `test/shading` CMake drop `find_package(OpenGL/glfw/GLEW)`.
- Add the include-boundary check to prek.
- Add `vat::gpu::set_default_backend`, plus MATLAB `vat.setBackend` / `getBackend` (OpenGL only for now).
- Update the docs: README, `docs/architecture.md`, `.claude/CLAUDE.md`.

**Step 2: Vulkan 1.3 backend (`src/vk`, option B)**

**V1. Build plumbing.**
- pixi:
  - Add `libvulkan-headers`, `libvulkan-loader`, `shaderc`, `vulkan-memory-allocator` and `volk`, all from conda-forge, with pinned versions.
  - `shaderc` is already in pixi from M2.
- vk-bootstrap: add via `FetchContent`, pinned to a tag, in `src/vk/CMakeLists.txt`.
- CMake: `VAT_ENABLE_VULKAN`, still OFF by default.
- Exclude `vulkan-1.dll` in `stage_matlab_bin.cmake`, so the driver's loader is used.

**V2. Device core.**
- **vk-bootstrap:** headless instance (no surface), physical-device selection that prefers a discrete GPU (with an env override), one graphics+compute queue. Validation layers, including sync validation, are on in `dev` builds.
- **volk:** loads the instance and device functions.
- **VMA:** allocates buffers and images. Readback goes through a persistent host-visible staging buffer.
- One command pool and a fence per `VkDevice`. A process-wide shared, reference-counted instance and logical device.
- shaderc compile with an in-memory SPIR-V cache. Descriptor sets are built from `Bindings`, with a pooled allocator reset after each `submit_and_wait`. Push constants.
- Required features: `fragmentStoresAndAtomics`, `standardSampleLocations`, dynamic rendering, `synchronization2`.
- Green check: the `test/gpu` suite and `test_glsl_matches_cpp` pass on Vulkan.

**V3. Graphics.**
- Images (RGBA32F/R32F, D32F), MSAA, dynamic rendering with `VK_RESOLVE_MODE_AVERAGE_BIT` for the resolve.
- Pipelines with the fixed state, point topology.
- Negative viewport height to keep GL's y-up and CCW winding, plus `clip_correction()` for z.
- Readback rows flipped to bottom-first.
- Green check: the shading tests on Vulkan.

**V4. Pixel path on Vulkan.**
- The loads, projected-area and accuracy tests pass on Vulkan.
- A new cross-backend test, `test/gpu/test_backend_parity.cpp`: the same inputs on both devices, compared with tolerances (visibility identical except for a documented number of edge triangles; force/torque relative ≤ 1e-5).

**V5. Make it the user's choice.**
- Flip `VAT_ENABLE_VULKAN` to ON.
- A `--backend` flag in `perf_probe`, for a performance comparison.
- MATLAB `vat.setBackend("vulkan")` and docs.

**Running the suite on each backend**
- Every GPU test executable is registered twice: `gtest_discover_tests(... TEST_SUFFIX ".vulkan" PROPERTIES ENVIRONMENT VAT_GPU_BACKEND=vulkan LABELS vulkan)`.
- The Vulkan copies call `GTEST_SKIP` if no Vulkan 1.3 device exists. That is the only skip-if-no-GPU logic.

---

## 4. Risks

| Risk | Mitigation |
|---|---|
| **The MSAA resolve must be an exact average** (the physics depends on it). The GL blit is driver-defined. In VK, `vkCmdResolveImage` is implementation-defined for float formats. | VK: render-pass resolve with `VK_RESOLVE_MODE_AVERAGE_BIT`. A `test/gpu` resolve test checks the averaging on both backends. Fallback: an explicit compute resolve. |
| **RGBA32F MSAA support and sample counts differ by device.** | `Limits` from `framebufferColorSampleCounts` ∩ `framebufferDepthSampleCounts`. The existing clamp-and-halve loops stay in place. |
| **Clip space, y-flip and winding** (culling, pressure-image orientation, CoP's z = 2 sentinel). | Negative viewport height keeps GL winding. `clip_correction()` handles z. Readback is defined as bottom-first. Covered by an orientation test plus parity tests. |
| **MSAA sample positions:** Vulkan has no query. | Spec standard locations (require `standardSampleLocations`). Each backend's offsets are in its own framebuffer y convention, consistent with its `dFdy`. |
| **GL and VK are not bit-identical** (different compilers, FMA contraction). Determinism is still guaranteed per backend, because the reductions stay atomic-free. | Exact golden values for GL only. Parity tests use tolerances. The determinism rule in CLAUDE.md holds per backend. |
| **Depth format:** AMD lacks D24 in Vulkan. A different depth precision can flip near-coplanar ties (two-sided plates). | VK uses D32F. The `GL_LEQUAL` second pass and `invariant gl_Position` (same VS module in both pipelines) keep ties stable. Parity tests include the two-sided plate fixtures. |
| **Fragment shaders write to SSBOs** (Binary/CoP visibility). | Require `fragmentStoresAndAtomics` (universal on desktop). |
| **Runtime shaderc:** dependency size and first-construction latency. | In-memory cache. Declare it explicitly in pixi; it is only transitively present today, through ffmpeg. |
| **GL context semantics** (current-context juggling with several objects in MATLAB, static GLFW counters, test fixtures calling `glfwTerminate`). | Every `GlDevice` call scopes its own context. Shared test fixture (M1). Still single-threaded, as documented. |
| **Per-draw "push constants" emulated as a UBO on GL** could add a stall per mesh. | Few meshes per model. If profiling shows a cost, switch to `glBufferSubData` with orphaning. The golden test proves identical results. |
| **Hand-written Vulkan synchronisation and image layouts** (the main source of bugs that remains with option B). | One conservative full barrier (synchronization2) between consecutive commands in `ICommandList`; optimise only if profiling shows a need. Validation layers including sync validation always on in `dev` builds and in the `vulkan` test label. |
| **Third-party helpers** (vk-bootstrap via FetchContent, VMA/volk from conda-forge) change or disappear. | Pin versions (FetchContent tag, pixi versions). All are small and stable, and could be vendored if needed. |
| **The RHI grows into a general engine.** | Rule: add to `IDevice` only what an existing algorithm needs. Review against this list. |
| **Vulkan sync and submit overhead per evaluation** (one submit + fence wait). | One command list per evaluation, a persistent staging buffer, and measurement with `perf_probe`. |
| **The conda `vulkan-1.dll` gets staged into `matlab/bin`,** shadowing the driver's loader. | Exclude it in `stage_matlab_bin.cmake` (V1). |

---

## 5. Critical files

**New**
- `src/gpu/{device.h, backend.{h,cpp}, device_factory.cpp, shader_source.*, flow_camera.*, CMakeLists.txt}`
- `src/gl/gl_device.{h,cpp}`
- `src/vk/*` (step 2)
- `test/gpu/*`, `test/regression/test_gpu_golden.cpp`, `test/support/gpu_test_context.h`
- `matlab/+vat/setBackend.m`, `getBackend.m`

**Changed**
- Shading: `src/shading/shading_pipeline.{h,cpp}`, `binary_shader/*`, `cop_shader/*`, `visibility_reducer.*`
- Loads: `src/loads/pixel_force_torque_calculator.cpp`, `pixel_load_integrator.*`, `shaders/pixel_loads_glsl.h`, `Igsi_model.h`
- GSI models: `src/gsi_models/shaders/*_glsl.h`, `src/projected_area/shaders/projected_area_glsl.h`
- Build: root, `src/` and `test/` `CMakeLists.txt`; `pixi.toml`; `cmake/stage_matlab_bin.cmake`
- MATLAB: `bindings/matlab/mex_gateway.cpp`
- Docs: README, `docs/architecture.md`, `.claude/CLAUDE.md`

**Reuse rather than rewrite**
- The `src/gl` wrappers (they become `GlDevice`'s internals)
- `gl::ShaderSource` (moves to `gpu`)
- `make_flow_camera`
- The `suggest_num_pixel` / `pixel_sizing` logic
- `leeward_classification.h`
- The MSAA clamp-and-halve loops

## 6. Verification

- After every step:
  - `pixi run test` must be all green.
  - `pixi run ctest --preset dev -L golden` must be bit-exact (M1-M7).
  - `pixi run -e format format` and `pixi run build; pixi run -e tidy lint-cpp`.
- **Step 1 done when:**
  - A grep for `GL/|GLFW|glew` outside `src/gl` finds nothing.
  - The `test_shader_compile` Vulkan targets pass.
  - `pixi run build-matlab` works and `vat.getBackend()` returns `"opengl"`.
  - `pixi run run-example compute_force_and_torque_pixel` gives unchanged output.
- **Step 2 done when:**
  - The `-L vulkan` suite passes, and the parity tests pass within tolerance.
  - `VAT_GPU_BACKEND=vulkan pixi run run-example compute_force_and_torque_pixel` matches OpenGL within tolerance.
  - The MATLAB `ex01_quickstart` runs after `vat.setBackend("vulkan")`.
  - The `perf_probe` comparison is recorded.
