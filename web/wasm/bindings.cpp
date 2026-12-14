// C API exposing core/ to web/renderer.js. Data is returned as pointers into WebAssembly memory
// plus byte sizes; JavaScript copies those bytes into GPU buffers without interpreting them.

#include "scene.hpp"

#include <emscripten/emscripten.h>

#include <cstddef>
#include <cstdint>

namespace
{

Scene g_scene;
gpu::FrameParams g_frameParams;

} // namespace

extern "C"
{

EMSCRIPTEN_KEEPALIVE void scene_init()
{
    g_scene = makeDemoScene();
}

EMSCRIPTEN_KEEPALIVE uint32_t scene_buffer_count()
{
    return kSceneBufferCount;
}

// Scene buffer i is bound at gpu::kFirstSceneBufferBinding + i.
EMSCRIPTEN_KEEPALIVE uint32_t scene_buffer_first_binding()
{
    return gpu::kFirstSceneBufferBinding;
}

EMSCRIPTEN_KEEPALIVE const std::byte* scene_buffer_data(uint32_t index)
{
    return sceneBuffers(g_scene)[index].data();
}

EMSCRIPTEN_KEEPALIVE uint32_t scene_buffer_size(uint32_t index)
{
    return static_cast<uint32_t>(sceneBuffers(g_scene)[index].size());
}

// Animates the scene to `time` and returns the frame's uniform data (frame_params_size() bytes).
// The pointer stays valid until the next call.
EMSCRIPTEN_KEEPALIVE const gpu::FrameParams* frame_params(uint32_t width, uint32_t height, float time,
                                                          uint32_t frameIndex)
{
    animateDemoScene(g_scene, time);
    g_frameParams = makeFrameParams(g_scene, width, height, time, frameIndex);
    return &g_frameParams;
}

EMSCRIPTEN_KEEPALIVE uint32_t frame_params_size()
{
    return sizeof(gpu::FrameParams);
}

} // extern "C"
