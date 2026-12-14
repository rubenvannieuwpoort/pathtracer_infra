#include "scene.hpp"

#include <cmath>
#include <numbers>

uint32_t Scene::addMaterial(const gpu::Material& material)
{
    materials.push_back(material);
    return static_cast<uint32_t>(materials.size() - 1);
}

void Scene::addSphere(Vec3 center, float radius, uint32_t material)
{
    spheres.push_back({.center = center, .radius = radius, .material = material, .pad = {}});
}

void Scene::addPlane(Vec3 normal, float offset, uint32_t material)
{
    planes.push_back({.normal = normalize(normal), .offset = offset, .material = material, .pad = {}});
}

std::array<std::span<const std::byte>, kSceneBufferCount> sceneBuffers(const Scene& scene)
{
    return {
        std::as_bytes(std::span(scene.materials)),
        std::as_bytes(std::span(scene.spheres)),
        std::as_bytes(std::span(scene.planes)),
    };
}

gpu::FrameParams makeFrameParams(const Scene& scene, uint32_t width, uint32_t height, float time,
                                 uint32_t frameIndex)
{
    const Camera& camera = scene.camera;
    Vec3 forward = normalize(camera.target - camera.position);
    Vec3 right = normalize(cross(forward, {0.0f, 1.0f, 0.0f}));
    Vec3 up = cross(right, forward);
    float halfFov = 0.5f * camera.verticalFovDegrees * std::numbers::pi_v<float> / 180.0f;

    return {
        .resolution = {width, height},
        .time = time,
        .frameIndex = frameIndex,
        .camera =
            {
                .position = camera.position,
                .focalLength = 1.0f / std::tan(halfFov),
                .right = right,
                .pad0 = 0.0f,
                .up = up,
                .pad1 = 0.0f,
                .forward = forward,
                .pad2 = 0.0f,
            },
        .sunDirection = normalize(scene.sun.direction),
        .sphereCount = static_cast<uint32_t>(scene.spheres.size()),
        .sunColor = scene.sun.color,
        .planeCount = static_cast<uint32_t>(scene.planes.size()),
    };
}

Scene makeDemoScene()
{
    using gpu::MaterialKind;

    Scene scene;
    scene.camera = {.position = {6.0f, 2.5f, 0.0f}, .target = {0.0f, 0.8f, 0.0f}, .verticalFovDegrees = 45.0f};
    scene.sun = {.direction = {0.6f, 0.7f, 0.4f}, .color = {1.6f, 1.5f, 1.35f}};

    uint32_t floor = scene.addMaterial({.albedo = {0.8f, 0.8f, 0.8f},
                                        .kind = MaterialKind::Checker,
                                        .albedo2 = {0.25f, 0.25f, 0.25f},
                                        .checkerScale = 1.0f});
    uint32_t mirror = scene.addMaterial({.albedo = {0.9f, 0.92f, 0.95f}, .kind = MaterialKind::Mirror});
    uint32_t orange = scene.addMaterial({.albedo = {0.9f, 0.45f, 0.1f}, .kind = MaterialKind::Diffuse});
    uint32_t teal = scene.addMaterial({.albedo = {0.1f, 0.7f, 0.65f}, .kind = MaterialKind::Diffuse});
    uint32_t white = scene.addMaterial({.albedo = {0.85f, 0.85f, 0.85f}, .kind = MaterialKind::Diffuse});

    scene.addPlane({0.0f, 1.0f, 0.0f}, 0.0f, floor);
    scene.addSphere({0.0f, 1.0f, 0.0f}, 1.0f, mirror);
    scene.addSphere({1.8f, 0.6f, 1.3f}, 0.6f, orange);
    scene.addSphere({-1.8f, 0.6f, -1.3f}, 0.6f, teal);
    scene.addSphere({-0.9f, 0.3f, 1.9f}, 0.3f, white);
    scene.addSphere({1.2f, 0.25f, -1.9f}, 0.25f, white);
    return scene;
}

void animateDemoScene(Scene& scene, float time)
{
    float angle = 0.2f * time;
    scene.camera.position = {6.0f * std::cos(angle), 2.5f, 6.0f * std::sin(angle)};
}
