# Architecture

This is a GPU path tracer with two front ends: a native app (Vulkan) and a web app (WebGPU). Both
draw the same scene with the same shaders. The guiding rule is to **write everything once unless it
talks to a graphics API**. Only the code that creates GPU objects and records commands is written
twice.

```
                 ┌──────────────────────────────┐      ┌──────────────────────────────┐
                 │ core/  (C++23)               │      │ shaders/  (Slang)            │
                 │ scene, camera, GPU layout    │      │ trace.slang, present.slang   │
                 └──────┬────────────────┬──────┘      └──────┬────────────────┬──────┘
             clang++    │                │ em++        slangc │                │ slangc
              (linked)  ▼                ▼ (wasm)      SPIR-V ▼                ▼ WGSL
 ┌──────────────────────────────┐  ┌──────────────────────────────┐
 │ native/src/  (C++23)         │  │ web/  (HTML + JS)            │
 │ GLFW window, Vulkan, ImGui   │  │ canvas, WebGPU, DOM overlay  │
 └──────────────────────────────┘  └──────────────────────────────┘
```

## Directory layout

| Path | What | Built into |
|---|---|---|
| `core/` | Platform-independent C++: scene description, camera math, GPU data layout | Native binary; `core.wasm` for the web |
| `shaders/` | All shader code, in Slang | SPIR-V (native), WGSL (web) |
| `native/src/` | Native host: window, Vulkan setup, frame loop, ImGui | `build/native/pathtracer` |
| `web/` | Web host: page, WebGPU setup, frame loop | Copied to `build/web/` |
| `web/wasm/` | C API that exposes `core/` to JavaScript | Compiled into `core.wasm` along with `core/` |
| `third_party/` | Fetched by `make deps`: Slang, Dear ImGui, Emscripten SDK (not committed) | — |
| `build/` | All build outputs (not committed) | — |

### `core/`

- `vec3.hpp`: a minimal `Vec3` with the math the scene code needs.
- `gpu_types.hpp`: structs whose bytes go straight to the GPU (`Material`, `Sphere`, `Plane`,
  `Camera`, `FrameParams`), plus the binding numbers. **This is the contract with
  `shaders/shared.slang`**; see [The GPU data contract](#the-gpu-data-contract).
- `scene.hpp/.cpp`: the `Scene` (camera, sun, material/sphere/plane lists) and:
  - `sceneBuffers(scene)`: the scene's storage buffers as raw byte spans, in binding order.
  - `makeFrameParams(scene, width, height, time, frameIndex)`: the per-frame uniform data. It
    computes the camera basis from position/target/FOV.
  - `makeDemoScene()` / `animateDemoScene()`: the current placeholder scene and its camera orbit.

`core/` must not include anything platform- or API-specific (no Vulkan, GLFW or Emscripten headers),
because the same files are compiled by clang++ and by em++.

### `shaders/`

- `shared.slang`: a module with the GPU structs (mirroring `gpu_types.hpp`) and small helpers.
- `trace.slang`: compute shader. For each pixel it generates a camera ray and computes radiance
  against the scene buffers. It writes linear HDR radiance to the radiance buffer. Currently a
  Whitted-style ray tracer (sun shadows, mirror and Fresnel reflections, procedural sky) standing in
  for the path tracer.
- `present.slang`: a fullscreen triangle that reads the radiance buffer, tonemaps it, encodes sRGB
  and writes the result to the swapchain/canvas.

### `native/src/`

- `vulkan_context.*`: instance (with MoltenVK portability and optional validation), device and queue
  selection, surface and swapchain (re)creation. Knows nothing about rendering.
- `renderer.*`: pipelines, descriptor set, buffers, frames in flight, command recording, ImGui's
  Vulkan backend.
- `main.cpp`: GLFW window, ImGui context, the `App` frame loop and the stats overlay.

### `web/`

- `index.html`: canvas plus an HTML overlay (FPS, resolution, GPU, pause).
- `main.js`: page logic. It sizes the canvas in device pixels (`ResizeObserver`), runs the
  `requestAnimationFrame` loop and updates the overlay.
- `renderer.js`: the WebGPU counterpart of `native/src/renderer.cpp`. It loads `core.wasm` and the
  WGSL, creates buffers/pipelines/bind groups, and encodes each frame.
- `wasm/bindings.cpp`: `extern "C"` functions (`scene_init`, `scene_buffer_data/size`,
  `frame_params`, …). They return **pointers into wasm memory plus byte counts**. JavaScript copies
  those bytes into GPU buffers without interpreting them, so the JS never needs to know a struct
  layout.

## The frame

Both hosts do the same thing every frame:

1. **Advance time** (unless paused) and call `animateDemoScene` (native directly; web inside
   `frame_params`).
2. **Handle resize.** If the drawable size changed, recreate the radiance buffer (and, natively, the
   swapchain).
3. **Build `FrameParams`** with `makeFrameParams` and write it to the uniform buffer.
4. **Trace:** dispatch `trace` in 8×8 workgroups over the drawable. It writes one `float4` of
   radiance per pixel into the radiance buffer.
5. **Present:** draw a fullscreen triangle with `present`, which tonemaps the radiance buffer into
   the swapchain image/canvas texture. Natively, ImGui is drawn on top in the same rendering pass.
6. **Submit and present.**

The scene buffers (materials, spheres, planes) are uploaded **once at startup**. Only `FrameParams`
changes per frame, which is why the demo animates the camera and not the geometry.

### Resources and bindings

Everything lives in descriptor set / bind group 0:

| Binding | Resource | Type | Used by | Lifetime |
|---|---|---|---|---|
| 0 | `FrameParams` | uniform buffer, 112 bytes | trace, present | Rewritten every frame |
| 1 | radiance | storage buffer, `float4` × width × height | trace (write), present (read) | Recreated on resize |
| 2 | materials | storage buffer, `Material[]` | trace | Uploaded once |
| 3 | spheres | storage buffer, `Sphere[]` | trace | Uploaded once |
| 4 | planes | storage buffer, `Plane[]` | trace | Uploaded once |

Bindings 2 and up are exactly `sceneBuffers()` in order, starting at `gpu::kFirstSceneBufferBinding`.
Both hosts iterate over them generically. Empty scene buffers are allocated at a minimum size,
because storage buffers can't be empty.

The radiance buffer is a storage *buffer* rather than an image on purpose. WebGPU only allows
read-write storage textures for single-channel formats, and progressive accumulation needs to read
and write the same `float4` pixel.

### Synchronization

- **Web:** WebGPU orders `queue.writeBuffer` calls and passes within a submission automatically.
  There is nothing to manage.
- **Native:** two frames in flight, each with its own command buffer, fence and
  image-available semaphore. Render-finished semaphores are per swapchain image. A single queue
  handles graphics, compute and present. Each frame's command buffer contains:
  1. a barrier making the previous frame's shader accesses complete before this frame touches the
     params and radiance buffers;
  2. `vkCmdUpdateBuffer` of `FrameParams`, followed by a transfer→uniform-read barrier. Because the
     update happens inside the command stream, one params buffer serves all frames in flight, like
     `queue.writeBuffer`;
  3. the trace dispatch, then a compute-write→fragment-read barrier, plus the swapchain image
     transition to color attachment;
  4. dynamic rendering of the present triangle and ImGui, then the transition to present.

  The submission waits for the acquired image only at the color-attachment stage, so the trace can
  start before the swapchain image is available.

### Color pipeline

`trace` outputs **linear HDR radiance**. `present` applies the Narkowicz ACES fit (with its 0.6
exposure pre-scale), then encodes sRGB **in the shader**. The swapchain and canvas use **UNORM**
formats, not sRGB. That is what Dear ImGui expects, and it keeps both backends identical.

## The GPU data contract

`core/gpu_types.hpp` and `shaders/shared.slang` describe the same bytes and must be kept in step by
hand.

- Every struct is padded explicitly into 16-byte groups (`float3` + 4-byte scalar). This makes
  std140 (uniform), std430 (storage) and WGSL layouts all agree. Don't use `float3`/`uint3` padding
  arrays in Slang: they are 16-byte aligned and shift the following fields.
- `static_assert`s in `gpu_types.hpp` pin the C++ sizes.
- To check the shader side, look at Slang's reflection:
  `third_party/slang/bin/slangc shaders/trace.slang -entry main -target spirv -reflection-json out.json`
  and compare field offsets.
- Shader binding numbers (`[[vk::binding(n, 0)]]`) must match `gpu::k*Binding` and the order of
  `sceneBuffers()`.

## Build

`make` drives everything. Outputs go to `build/`.

| Target | Steps |
|---|---|
| `make` / `make native` | clang++ compiles `native/src/*.cpp`, `core/*.cpp` and ImGui, then links against GLFW and Vulkan (via pkg-config). `slangc` compiles each shader entry point to its own SPIR-V file (`<file>.<entry>.spv`, entry names preserved). |
| `make web` | Copies `web/` (except `web/wasm/`) to `build/web/`. `slangc` compiles each `.slang` file into one WGSL module. em++ compiles `core/*.cpp` plus `web/wasm/*.cpp` into `core.js` + `core.wasm` (an ES module exporting `createCore()`). |
| `make run` / `make serve` | Build, then run the binary or serve `build/web` on `localhost:8000`. |
| `make deps` | Fetches pinned Slang, ImGui and emsdk into `third_party/`. |

Every shader output depends on every `.slang` file, since modules are shared through `import`.

Debug builds (no `-DNDEBUG`) enable the Vulkan validation layer when it's available. Keep it on
while changing native rendering code.

## Conventions

- **World space:** right-handed, Y up, arbitrary units. The camera basis is
  `right = cross(forward, +Y)`, `up = cross(right, forward)`.
- **Pixels:** (0, 0) is the top-left corner in both backends; `pixelIndex = y * width + x`.
- **Camera rays:** `ndc = (pixel + 0.5 - resolution / 2) / height`, so the vertical extent is
  [-1, 1] scaled by `focalLength = 1 / tan(fovY / 2)`.
- **Materials** are referenced by index. `MaterialKind` values match the `kMaterial*` constants in
  `shared.slang`.

## Extending

**New primitive type** (e.g. triangles):

1. Add the struct to `gpu_types.hpp` and `shared.slang` (padded, with a size `static_assert`), and
   a count to `FrameParams` if the shader needs one.
2. Add a `std::vector` and an `add…` method to `Scene`, and append it to `sceneBuffers()`; bump
   `kSceneBufferCount`.
3. Add a `[[vk::binding(n, 0)]] StructuredBuffer<…>` in `trace.slang` and intersect it in
   `traceScene`.

Neither host needs changes: both iterate over `sceneBuffers()`.

**New material property:** extend `gpu::Material` and `Material` in `shared.slang` (keeping 16-byte
groups), then use it in `trace.slang`.

**New per-frame parameter:** add it to `FrameParams` on both sides and fill it in `makeFrameParams`.
If it comes from user input, thread it through `makeFrameParams`' arguments and the matching wasm
binding.

**New host-side logic** (scene loading, BVH building, camera controls): put it in `core/` so both
backends get it. Expose results to the web through `web/wasm/bindings.cpp` as pointer + size pairs.

## Current limitations and likely next steps

- The scene is static after upload. Animating geometry would need per-frame buffer updates (or a
  re-upload path) in both hosts.
- No accumulation yet. `frameIndex` is already passed in for seeding RNGs, and the radiance buffer
  is read-write, but nothing resets accumulation when the camera moves.
- Intersection is brute force over all primitives. A BVH (built in `core/`) is the obvious next step
  once triangle meshes arrive.
- No user camera control. The camera is driven by `animateDemoScene`.
- The web overlay is plain HTML, while native uses ImGui. They show the same stats but share no UI
  code.
