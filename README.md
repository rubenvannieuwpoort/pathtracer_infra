# Path tracer

Two backends that render the same scene:

| Backend | Stack | Source |
|---|---|---|
| Native | C++23, Vulkan 1.3, GLFW, Dear ImGui | `native/` |
| Web | WebGPU, HTML, JavaScript | `web/` |
| Shared | C++23 core (scene, GPU data layout); linked natively, WebAssembly on the web | `core/` |
| Shared | Slang shaders, compiled to SPIR-V (native) and WGSL (web) | `shaders/` |

Both use the same frame structure: a compute pass (`trace`) writes linear HDR radiance into a
storage buffer (one `vec4` per pixel), then a fullscreen pass (`present`) tonemaps it, encodes sRGB
and draws it to a UNORM swapchain/canvas. On native, ImGui is drawn on top in the same pass.

The scene (geometry, materials, camera, sun) is defined in `core/scene.cpp`. `core/gpu_types.hpp`
defines the bytes the shaders see and must match `shaders/shared.slang`. Both hosts upload the
scene buffers once and rebuild the `FrameParams` uniform (camera, resolution, ...) every frame with
`makeFrameParams`. The web host reaches the core through the small C API in `web/wasm/bindings.cpp`
and copies the bytes it returns straight into GPU buffers, so it doesn't need to know their layout.

Bindings (set/group 0): 0 = `FrameParams`, 1 = radiance buffer, 2.. = scene buffers in the order of
`sceneBuffers()`. Only the graphics-API code (`native/src/renderer.*`, `web/renderer.js`) is
written twice.

## Setup

System libraries (macOS):

```sh
brew install glfw vulkan-headers vulkan-loader molten-vk vulkan-validationlayers
```

On Linux: `libglfw3-dev libvulkan-dev vulkan-validationlayers` (or your distro's equivalents) plus `pkg-config`.

Slang, Dear ImGui and the Emscripten SDK are fetched into `third_party/` (pinned versions in the `Makefile`):

```sh
make deps
```

## Building and running

```sh
make run      # native: builds build/native/pathtracer + SPIR-V, then runs it
make serve    # web: builds build/web (core.wasm + WGSL) and serves http://localhost:8000
```

`make clean` removes `build/`; `make distclean` also removes `third_party/`.

Builds without `-DNDEBUG` enable `VK_LAYER_KHRONOS_validation` when it's available. On macOS,
Homebrew's layer manifest references its dylib without a path, so `make run` sets
`DYLD_FALLBACK_LIBRARY_PATH`. When you launch the binary directly, the app runs without validation
if the layer can't be loaded. For an optimized build without validation: `make CXXFLAGS="-O2 -DNDEBUG"`.

The web backend needs a browser with WebGPU (recent Chrome, Edge, Safari or Firefox).
