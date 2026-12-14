// Data shared between the shaders and the host. Must match core/gpu_types.hpp byte for byte.
module shared;

public static const uint kMaterialDiffuse = 0;
public static const uint kMaterialMirror = 1;
public static const uint kMaterialChecker = 2; // albedo/albedo2 on a grid in the world XZ plane.

public struct Material
{
    public float3 albedo;
    public uint kind;
    public float3 albedo2;
    public float checkerScale;
};

public struct Sphere
{
    public float3 center;
    public float radius;
    public uint material;
    uint pad0;
    uint pad1;
    uint pad2;
};

// The points p with dot(normal, p) == offset.
public struct Plane
{
    public float3 normal;
    public float offset;
    public uint material;
    uint pad0;
    uint pad1;
    uint pad2;
};

public struct Camera
{
    public float3 position;
    public float focalLength; // 1 / tan(verticalFov / 2)
    public float3 right;
    float pad0;
    public float3 up;
    float pad1;
    public float3 forward;
    float pad2;
};

public struct FrameParams
{
    public uint2 resolution;
    public float time;
    public uint frameIndex;
    public Camera camera;
    public float3 sunDirection;
    public uint sphereCount;
    public float3 sunColor;
    public uint planeCount;
};

public uint pixelIndex(uint2 pixel, uint2 resolution)
{
    return pixel.y * resolution.x + pixel.x;
}
