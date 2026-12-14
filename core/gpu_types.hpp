#pragma once

// Data as the shaders see it. Every struct here must match its counterpart in shaders/shared.slang,
// byte for byte. Layouts follow std430 (storage buffers) and std140 (uniform buffers), which agree
// for these structs because every member group is explicitly padded to 16 bytes.

#include "vec3.hpp"

#include <cstdint>

namespace gpu
{

enum class MaterialKind : uint32_t
{
    Diffuse = 0,
    Mirror = 1,
    Checker = 2, // Alternates between albedo and albedo2 on a grid in the world XZ plane.
};

struct Material
{
    Vec3 albedo;
    MaterialKind kind = MaterialKind::Diffuse;
    Vec3 albedo2 = {}; // Checker only.
    float checkerScale = 1.0f; // Checker only: cells per world unit.
};

struct Sphere
{
    Vec3 center;
    float radius;
    uint32_t material;
    uint32_t pad[3];
};

// The points p with dot(normal, p) == offset.
struct Plane
{
    Vec3 normal;
    float offset;
    uint32_t material;
    uint32_t pad[3];
};

struct Camera
{
    Vec3 position;
    float focalLength; // 1 / tan(verticalFov / 2)
    Vec3 right;
    float pad0;
    Vec3 up;
    float pad1;
    Vec3 forward;
    float pad2;
};

struct FrameParams
{
    uint32_t resolution[2];
    float time;
    uint32_t frameIndex;
    Camera camera;
    Vec3 sunDirection;
    uint32_t sphereCount;
    Vec3 sunColor;
    uint32_t planeCount;
};

static_assert(sizeof(Material) == 32);
static_assert(sizeof(Sphere) == 32);
static_assert(sizeof(Plane) == 32);
static_assert(sizeof(Camera) == 64);
static_assert(sizeof(FrameParams) == 112);

// Bindings in descriptor set / bind group 0. Must match the [[vk::binding]]s in the shaders.
constexpr uint32_t kFrameParamsBinding = 0;
constexpr uint32_t kRadianceBinding = 1;
constexpr uint32_t kFirstSceneBufferBinding = 2; // Followed by one binding per scene buffer, see GpuScene.

} // namespace gpu
