> **For the original MATLAB/panel-method implementation** described in
> Geyer et al., *"Aerodynamic attitude control of very-low-earth-orbit
> satellites: simulative analysis and insights into nonlinear system
> properties,"* CEAS Space Journal (2025).
> [https://doi.org/10.1007/s12567-025-00684-x](https://doi.org/10.1007/s12567-025-00684-x)
> please visit: [the `legacy-matlab-panel-method` branch](https://github.com/ifrunistuttgart/vleo-aerodynamics-tool/tree/legacy-matlab-panel-method)
> (see tag [`paper-v1.0`](https://github.com/ifrunistuttgart/vleo-aerodynamics-tool/releases/tag/paper-v1.0)). Development has
> since moved to a faster, GPU-accelerated toolbox.

# VLEO Aerodynamics Tool (VAT)

The VLEO Aerodynamics Tool provides algorithms for fast calculations of panel shadowing and force/torque calculations in free-molecular flow (FMF) conditions based on classical graphics pipelines ([OpenGL](https://www.opengl.org/)).


![A CubeSat with deployed panels, showing the resulting drag and lift vectors](docs/figures/drag-lift-visualized.png)

## Main features
- **Six GSI models**, interchangeable at runtime: Sentman, Maxwell, Cook, Schaaf–Chambre,
  Storch, Newton.
- **Two shading algorithms**, Binary and CoP, with the raster resolution as a single
  accuracy/runtime knob.
- **Two load calculators**: Hybrid evaluates the GSI model per visible triangle; Pixel
  integrates it per pixel on the GPU, so partly shaded triangles count with exactly their
  exposed part and the result does not depend on the meshing.
- **Projected area** along any direction, with shadowing, from the same per-pixel GPU pass
  (`PixelProjectedArea`).
- **Articulated geometry** — individual meshes (solar arrays, panels for aerodynamic actuation) can be rotated
  about an arbitrary hinge axis between evaluations.
- **Remeshing** of imported models into near-equilateral triangles of one size, keeping every
  part, sharp edge and panel rim, with the raster resolution then chosen to match.
- **A C++20 library and MATLAB bindings** over the same pipeline, so exploratory work in MATLAB
  and production sweeps in C++ give identical numbers.


## Why VAT is so fast
This toolbox does the visibility test (*shadowing analysis*) on the GPU, by rasterizing the mesh along the flow direction.
Geometry and models are initialized once; each subsequent change in flow direction or mesh rotation costs one render pass plus the GSI evaluation (per visible triangle or per pixel). This removes the need for precomputation ("Databases").


## Requirements

- **Windows 10/11.** (Linux/MacOS support is WIP)
- **Visual Studio 2022 Build Tools** (C++ workload). The one dependency you install by hand:
  conda-forge can locate an installed compiler but may not redistribute `cl.exe` itself.
- **A GPU and driver supporting OpenGL 4.3 core profile.** OpenGL is the only GPU backend so
  far; see [GPU backends](#gpu-backends).
- **[pixi](https://pixi.sh)**, which provisions everything else — CMake, Ninja, VTK, assimp,
  GLEW, GLFW (both used only inside the OpenGL backend), glm, spdlog, CGAL — into a
  project-local environment.
- **MATLAB R2024a or newer**, optional, only for the MATLAB bindings.

## Install and run

### C++

```powershell
pixi install                                   # one-time: resolve and download dependencies
pixi run build                                 # build the library and examples
pixi run run-example compute_force_and_torque  # force/torque on a shuttlecock geometry
pixi run run-example compute_force_and_torque_pixel  # the same with the per-pixel calculator
pixi run run-example import_and_visualize      # load a mesh and view it
pixi run run-example remesh_obj                # remesh a sliver-ridden mesh and save it
pixi run test                                  # build and run the GoogleTest suites
pixi run clean                                 # remove out/ and matlab/bin
```



## How it works

![The satellite, the flow vector, and the raster grid used for the visibility test](docs/figures/toolbox-visualized-annotated.png)

An orthographic camera is placed along the flow direction, looking at the geometry, and the
mesh is rendered into an `n_pixels × n_pixels` buffer in which each triangle draws its own ID.
Any triangle whose ID survives to the final image is exposed to the flow; anything hidden behind
another part of the spacecraft is not. The GSI model is then evaluated per triangle, weighted by
that visibility, and summed into a total force and torque.

`num_pixel` is the accuracy knob: higher resolution resolves finer geometry, at the cost of
render time. Leave it out and the pipeline picks it from the mesh.

`PixelForceTorqueCalculator` goes one step further: it evaluates the GSI model in every pixel
the flow reaches, on the GPU, and sums force and torque there. Shadow edges then cut through
triangles instead of switching whole triangles on or off. Surfaces facing away from the flow are
still evaluated per triangle. With the constructor argument `num_msaa_samples` (MATLAB:
`NumMsaaSamples`) above 1, a pixel an edge cuts through counts with its covered fraction.

**Flow direction convention.** `v_rel_B__m_per_s` is the velocity of the *geometry relative to
the atmosphere*, expressed in the body frame — the orange vector above.

**Architecture.** Geometry, shading pipeline, shading algorithm and GSI model sit behind four
interfaces, so any one of them can be replaced without touching the others. See
[docs/architecture.md](docs/architecture.md) for the class diagram and a walkthrough of how a
single evaluation flows through them.

## GPU backends

All GPU work goes through the backend-neutral layer `vat::gpu` (`src/gpu/`); only the backend
itself includes graphics API headers. Today the one backend is `opengl` (OpenGL 4.3 core); a
`vulkan` backend is planned and is rejected with an error until it is built in. The backend is
chosen when an object that needs the GPU (a shading pipeline or a calculator) is created, and
each such object keeps its own device. In order of precedence:

```cpp
vat::gpu::set_default_backend(vat::gpu::Backend::OpenGL);   // C++, before creating objects
```

```matlab
vat.setBackend("opengl")     % MATLAB, case-insensitive; vat.getBackend() returns the current one
```

```powershell
$env:VAT_GPU_BACKEND = "opengl"                              # environment variable, the default
```

`vat::gpu::available_backends()` lists what was compiled in. An unavailable backend is reported
as an error when the object is created, not when it is selected.

## Minimal example (C++)

```cpp
using namespace vat;   // or qualify each name: vat::gsi_models::Sentman, ...

auto geometry = std::make_unique<geometry::RotatableMeshGeometry>("shuttlecock_15k.obj");
auto gsi_model = std::make_unique<gsi_models::Sentman>(1, 0.9f);   // temperature ratio method, alpha_e

// The pipeline is built once; shading any further direction is then cheap.
auto pipeline = std::make_unique<shading::ShadingPipeline>(
    *geometry, shading::ShadingAlgorithmType::CoP, /*num_pixel=*/4000);

auto calculator = std::make_unique<loads::HybridForceTorqueCalculator>(
    *geometry, *pipeline, *gsi_model);

AeroConditions conditions{
    .density__kg_per_m3 = 1.2482e-11f,
    .T_atmospheric__K   = 934.0f,
    .particle_mass__kg  = 16 * 1.6605390689252e-27f,
};

glm::vec3 v_rel__m_per_s(0.0f, -7800.0f, 0.0f);
glm::vec3 force__N(0.0f), torque__Nm(0.0f);
calculator->calc_aero_torque_force(
    v_rel__m_per_s, /*surface_temp__K=*/300.0f, conditions, torque__Nm, force__N);
```

The full program, including visualization of the shading result, is in
[examples/compute_force_and_torque/](examples/compute_force_and_torque/).

To integrate per pixel instead, swap the calculator; it needs no shading pipeline:

```cpp
auto calculator = std::make_unique<loads::PixelForceTorqueCalculator>(
    *geometry, *gsi_model, /*num_pixel=*/2000);
```

## From MATLAB

To use the toolbox in Matlab, you need to build it first (this also automatically builds the C++ toolbox):

```powershell
pixi run build-matlab
```

Now from Matlab you can add everything to path by double clicking on `matlab\Vat.prj` or by adding the following folders to path:

```matlab
addpath('<repo_root>\matlab')
addpath('<repo_root>\matlab\bin')
```

The examples in [matlab/examples](matlab/examples) build on each other; read them in order.
Validation against analytic solutions is in [matlab/examples/benchmarks](matlab/examples/benchmarks).

| Script | Shows |
|---|---|
| [ex01_quickstart.m](matlab/examples/ex01_quickstart.m) | atmosphere, GSI model, geometry, shading pipeline and calculator: force and torque |
| [ex02_geometry_and_hinges.m](matlab/examples/ex02_geometry_and_hinges.m) | which mesh is which, defining and checking hinges, turning parts |
| [ex03_remeshing.m](matlab/examples/ex03_remeshing.m) | mesh quality, remeshing, saving the remeshed mesh, automatic `num_pixel` |
| [ex04_gsi_models.m](matlab/examples/ex04_gsi_models.m) | the six GSI models side by side, changing a model parameter |
| [ex05_shading.m](matlab/examples/ex05_shading.m) | Binary and CoP shading, per-triangle visibility |
| [ex06_attitude_sweep.m](matlab/examples/ex06_attitude_sweep.m) | drag, lift and pitch torque over the angle of attack |
| [ex07_wing_deflection.m](matlab/examples/ex07_wing_deflection.m) | drag and pitch torque over wing angles |
| [ex08_soar_torque_map.m](matlab/examples/ex08_soar_torque_map.m) | torque over all flow directions for a satellite with a turned panel |

## Gas–surface interaction models

All six implement the same `IGSIModel` interface and can be substituted for one another without
touching the rest of the pipeline. Parameters can also be set by name at runtime, via
`set_gsi_parameter` / `get_gsi_parameter`.

| Model | Constructor | Parameters |
|---|---|---|
| `Sentman` | `Sentman(temperature_ratio_method, alpha_e)` | energy accommodation |
| `Maxwell` | `Maxwell(alpha_e)` | energy accommodation |
| `Cook` | `Cook(alpha_e)` | energy accommodation |
| `SchaafChambre` | `SchaafChambre(sigma_n, sigma_t)` | normal and tangential momentum accommodation |
| `Storch` | `Storch(V_w, sigma_n, sigma_t)` | Average normal velocity of diffusely reflected molecules, normal and tangential momentum accommodation |
| `Newton` | `Newton()` | none |


## Status

Actively developed research code. Be aware, bugs might still exist.

## Contributing

C++, CMake and MATLAB code is formatted automatically, and C++ and MATLAB are linted. All
tools are pinned in `pixi.lock` and run through pixi:

| Language | Formatter | Linter |
|---|---|---|
| C/C++ | clang-format | clang-tidy |
| CMake | gersemi | — |
| MATLAB | MISS_HIT (`mh_style`) | MATLAB `codeIssues` |

```powershell
pixi run -e format setup-hooks                # one-time: format staged files on every commit
pixi run -e format format                     # format the whole repository
pixi run -e matlab lint-matlab                # lint matlab/+vat (needs MATLAB on PATH)
pixi run build; pixi run -e tidy lint-cpp     # lint the C++ sources with clang-tidy
```

See [LINTING.md](LINTING.md) for the configuration, how to run a single tool, and the known
limitations.

**Documentation comments.** Document C++ code in Javadoc style: `/** ... */` blocks with
`@brief`, `@param`, `@return` and `@throws` tags.

**Naming conventions (C++).**

| Kind | Convention | Example |
|---|---|---|
| Classes, structs, enums, type aliases | `PascalCase` | `PixelForceTorqueCalculator`, `MeshData` |
| Interfaces | `I` + `PascalCase` | `IGSIModel`, `IShadingPipeline` |
| Enum values | `PascalCase` | `FlowRegime::Hyperthermal`, `BufferUsage::StaticDraw` |
| Functions and methods | `snake_case` | `calc_aero_torque_force()`, `get_num_pixel()` |
| Variables and parameters | `snake_case` | `num_msaa_samples`, `triangle_ids` |
| Private data members | `m_` + `snake_case` | `m_gsi_model`, `m_num_pixel` |
| Public struct fields | `snake_case`, no prefix | `RemeshOptions::target_edge_length__m` |
| Constants (`constexpr`, `static const`) | `UPPER_SNAKE_CASE` | `MAX_AUTO_NUM_PIXEL`, `NORMAL_OFFSET` |
| Macros | `UPPER_SNAKE_CASE` | `VAT_SQRT_PI` |
| Namespaces | lowercase, named after the module folder | `vat::loads`, `vat::gsi_models` |
| Files | `snake_case`; interface headers `I` + `snake_case` | `shading_pipeline.h`, `Igsi_model.h` |

Physical quantities carry their unit after a double underscore, with `_per_` for division:
`density__kg_per_m3`, `aero_torque__Nm`, `area__m2`. Unit vectors end in `_hat` (`axis_hat`).
Vectors are in the body frame unless their name says otherwise. If a name needs a frame suffix, put
it before the unit (`v_rel_B__m_per_s`). Established physics symbols keep their capitalisation
(`T_atmospheric__K`, `V_w`, `alpha_e`).

There is one exception. GLSL source strings embedded in C++ (`vertex_shader`, `force_per_projected_area`)
are `snake_case`, because they stand in for shader files. Identifiers inside the GLSL code follow
GLSL conventions, and the C++ rules don't apply to them. Names that come from external libraries
(assimp, VTK, GLFW, MATLAB) keep their own style. gtest suite and test names are `PascalCase`, as
gtest expects (`TEST(RepairTest, CleanMeshIsLeftAlone)`).

## Citation

If VAT contributes to published work, please cite:

> Geyer et al., *"Aerodynamic attitude control of very-low-earth-orbit satellites: simulative
> analysis and insights into nonlinear system properties,"* CEAS Space Journal (2025).
> [doi.org/10.1007/s12567-025-00684-x](https://doi.org/10.1007/s12567-025-00684-x)

That paper describes the original MATLAB panel-method implementation, which lives on the
[`legacy-matlab-panel-method`](https://github.com/ifrunistuttgart/vleo-aerodynamics-tool/tree/legacy-matlab-panel-method)
branch at tag [`paper-v1.0`](https://github.com/ifrunistuttgart/vleo-aerodynamics-tool/releases/tag/paper-v1.0).
Use that branch to reproduce the
paper; this one is its GPU-accelerated successor.

## FAQ

### `pixi run build-matlab` fails while MATLAB is open

A MATLAB session that has called into the toolbox keeps `MexGateway.mexw64` memory-mapped, and
Windows will not let the build overwrite a mapped file. The build stops with:

```
could not write these files into ...\matlab\bin:
    MexGateway.mexw64
They are locked by a running MATLAB that has loaded the toolbox.
Run  clear mex  in MATLAB -- you do not need to close it -- and build again.
```

Run `clear mex` and build again. Closing MATLAB is not necessary, and deleting the DLLs in
`matlab/bin` does not help.

### I rebuilt, but MATLAB still runs the old code

Same cause: MATLAB keeps the previously loaded mex file mapped until you `clear mex`. Run it
after a successful rebuild too, or the changes will not be visible in that session.

### How do I turn down the logging?

Logging defaults to DEBUG, which is slow because every message crosses into the MATLAB engine.
Turn it down with `vat.setLogLevel("warn")` before benchmarking.

### How do I give the toolbox to someone without a checkout?

`matlab/` holds only MATLAB code — the `vat` package, the examples and the staged binaries.
The gateway's C++ sources live in `bindings/matlab/` so they stay out of what you ship.

`matlab/` is self-contained on purpose: `matlab/bin` holds `MexGateway.mexw64` plus every DLL it
resolves, including the MSVC runtime, so the target machine needs neither a pixi environment nor
the VC++ redistributable. It does still need MATLAB and a GPU driver offering OpenGL 4.3. Copy
`matlab/` as it stands and run:

```matlab
addpath('<folder>'); addpath('<folder>\bin')
```

`matlab/bin` is generated and is in `.gitignore`, so build once with `pixi run build-matlab`
before copying — a `git clone` will not provide it.

## License

GNU General Public License v3.0 — see [LICENSE](LICENSE).
