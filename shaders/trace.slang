// Placeholder "renderer": a tiny Whitted-style ray tracer (sun shadows and reflections) over the
// scene built on the host (core/scene.cpp). Writes linear HDR radiance into a storage buffer; the
// present pass tonemaps it.
import shared;

// Bindings: see core/gpu_types.hpp. The scene buffers are in the order of sceneBuffers() in core/scene.cpp.
[[vk::binding(0, 0)]] ConstantBuffer<FrameParams> params;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> radianceBuffer;
[[vk::binding(2, 0)]] StructuredBuffer<Material> materials;
[[vk::binding(3, 0)]] StructuredBuffer<Sphere> spheres;
[[vk::binding(4, 0)]] StructuredBuffer<Plane> planes;

static const float kInfinity = 1e30;
static const uint kNoHit = 0xffffffff;

struct Ray
{
    float3 origin;
    float3 dir;
};

struct Hit
{
    float t;
    float3 normal;
    uint material;
};

void intersectSphere(Ray ray, Sphere sphere, inout Hit hit)
{
    float3 oc = ray.origin - sphere.center;
    float b = dot(oc, ray.dir);
    float c = dot(oc, oc) - sphere.radius * sphere.radius;
    float h = b * b - c;
    if (h < 0.0)
        return;
    float t = -b - sqrt(h);
    if (t > 1e-3 && t < hit.t)
    {
        hit.t = t;
        hit.normal = (ray.origin + t * ray.dir - sphere.center) / sphere.radius;
        hit.material = sphere.material;
    }
}

void intersectPlane(Ray ray, Plane plane, inout Hit hit)
{
    float denom = dot(plane.normal, ray.dir);
    if (abs(denom) < 1e-6)
        return;
    float t = (plane.offset - dot(plane.normal, ray.origin)) / denom;
    if (t > 1e-3 && t < hit.t)
    {
        hit.t = t;
        hit.normal = denom < 0.0 ? plane.normal : -plane.normal;
        hit.material = plane.material;
    }
}

Hit traceScene(Ray ray)
{
    Hit hit;
    hit.t = kInfinity;
    hit.normal = float3(0.0);
    hit.material = kNoHit;

    for (uint i = 0; i < params.sphereCount; ++i)
        intersectSphere(ray, spheres[i], hit);
    for (uint i = 0; i < params.planeCount; ++i)
        intersectPlane(ray, planes[i], hit);
    return hit;
}

float3 sky(float3 dir)
{
    float3 horizon = float3(0.75, 0.85, 1.0);
    float3 zenith = float3(0.3, 0.5, 0.9);
    float3 color = lerp(horizon, zenith, sqrt(saturate(dir.y)));
    color += params.sunColor * 40.0 * pow(saturate(dot(dir, params.sunDirection)), 1500.0);
    return color;
}

float3 albedo(Material material, float3 p, float t)
{
    if (material.kind != kMaterialChecker)
        return material.albedo;
    float2 cell = floor(p.xz * material.checkerScale);
    float checker = float((int(cell.x) + int(cell.y)) & 1);
    // Fade the pattern out with distance as a poor man's anti-aliasing.
    float3 average = 0.5 * (material.albedo + material.albedo2);
    return lerp(lerp(material.albedo, material.albedo2, checker), average, saturate(t / 40.0));
}

float3 radiance(Ray ray)
{
    float3 result = float3(0.0);
    float3 throughput = float3(1.0);

    for (int bounce = 0; bounce < 4; ++bounce)
    {
        Hit hit = traceScene(ray);
        if (hit.material == kNoHit)
        {
            result += throughput * sky(ray.dir);
            break;
        }

        Material material = materials[hit.material];
        float3 p = ray.origin + hit.t * ray.dir;
        float3 n = hit.normal;
        Ray reflected = { p + 1e-3 * n, reflect(ray.dir, n) };

        if (material.kind == kMaterialMirror)
        {
            throughput *= material.albedo;
            ray = reflected;
            continue;
        }

        Ray shadowRay = { p + 1e-3 * n, params.sunDirection };
        float shadow = traceScene(shadowRay).material == kNoHit ? 1.0 : 0.0;
        float3 direct = params.sunColor * saturate(dot(n, params.sunDirection)) * shadow;
        float3 ambient = 0.5 * sky(n) * (0.5 + 0.5 * n.y);
        float3 diffuse = albedo(material, p, hit.t) * (direct + ambient);

        // Schlick Fresnel: blend between diffuse and a specular reflection.
        float fresnel = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, -ray.dir)), 5.0);
        result += throughput * (1.0 - fresnel) * diffuse;
        throughput *= fresnel;
        ray = reflected;
    }
    return result;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid: SV_DispatchThreadID)
{
    uint2 pixel = tid.xy;
    if (any(pixel >= params.resolution))
        return;

    // Pinhole camera. Pixel (0, 0) is the top-left corner.
    Camera camera = params.camera;
    float2 ndc = (float2(pixel) + 0.5 - 0.5 * float2(params.resolution)) / float(params.resolution.y);
    float3 dir = 2.0 * ndc.x * camera.right - 2.0 * ndc.y * camera.up + camera.focalLength * camera.forward;
    Ray ray = { camera.position, normalize(dir) };

    radianceBuffer[pixelIndex(pixel, params.resolution)] = float4(radiance(ray), 1.0);
}
