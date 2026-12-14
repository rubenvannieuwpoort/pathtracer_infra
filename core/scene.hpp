#pragma once

#include "gpu_types.hpp"
#include "vec3.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

struct Camera
{
    Vec3 position;
    Vec3 target;
    float verticalFovDegrees = 45.0f;
};

struct Sun
{
    Vec3 direction; // Towards the sun.
    Vec3 color;
};

struct Scene
{
    Camera camera;
    Sun sun;
    std::vector<gpu::Material> materials;
    std::vector<gpu::Sphere> spheres;
    std::vector<gpu::Plane> planes;

    uint32_t addMaterial(const gpu::Material& material);
    void addSphere(Vec3 center, float radius, uint32_t material);
    void addPlane(Vec3 normal, float offset, uint32_t material);
};

// The scene's storage buffers, in binding order starting at gpu::kFirstSceneBufferBinding.
// Hosts upload these as-is; they don't need to know what is in them.
constexpr size_t kSceneBufferCount = 3;
std::array<std::span<const std::byte>, kSceneBufferCount> sceneBuffers(const Scene& scene);

gpu::FrameParams makeFrameParams(const Scene& scene, uint32_t width, uint32_t height, float time,
                                 uint32_t frameIndex);

// A few spheres on a checkered floor.
Scene makeDemoScene();
// Moves the demo scene's camera along its orbit.
void animateDemoScene(Scene& scene, float time);
