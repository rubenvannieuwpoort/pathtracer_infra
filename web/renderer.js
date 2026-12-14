// Runs the trace compute shader over the scene into an HDR radiance buffer, then draws it to the
// canvas (tonemapped). Mirrors native/src/renderer.cpp. The scene and the per-frame shader parameters
// come from the shared C++ core (core/), compiled to WebAssembly; see web/wasm/bindings.cpp.

import createCore from './core.js';

const TRACE_WORKGROUP_SIZE = 8; // Matches [numthreads(8, 8, 1)] in shaders/trace.slang.
const BYTES_PER_PIXEL = 16;     // One vec4 of radiance per pixel.
// Bindings, see core/gpu_types.hpp. The scene buffers follow at core._scene_buffer_first_binding().
const FRAME_PARAMS_BINDING = 0;
const RADIANCE_BINDING = 1;
// Storage buffers can't be empty, so an empty scene buffer (e.g. no planes) still gets this much.
const MIN_SCENE_BUFFER_SIZE = 256;

// A view of `size` bytes of WebAssembly memory at `pointer`. Only valid until wasm memory grows.
function wasmBytes(core, pointer, size) {
    return core.HEAPU8.subarray(pointer, pointer + size);
}

async function loadShader(device, url) {
    const response = await fetch(url);
    if (!response.ok) {
        throw new Error(`Failed to load ${url}: ${response.status}`);
    }
    const module = device.createShaderModule({ label: url, code: await response.text() });
    const info = await module.getCompilationInfo();
    for (const message of info.messages) {
        console[message.type === 'error' ? 'error' : 'warn'](`${url}:${message.lineNum}:${message.linePos} ${message.message}`);
    }
    if (info.messages.some((m) => m.type === 'error')) {
        throw new Error(`Failed to compile ${url}; see the console`);
    }
    return module;
}

export class Renderer {
    static async create(canvas) {
        if (!navigator.gpu) {
            throw new Error('WebGPU is not supported by this browser.');
        }
        const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
        if (!adapter) {
            throw new Error('No WebGPU adapter available.');
        }
        // The radiance buffer is width * height * 16 bytes, so ask for as much as the adapter allows.
        const device = await adapter.requestDevice({
            requiredLimits: {
                maxStorageBufferBindingSize: adapter.limits.maxStorageBufferBindingSize,
                maxBufferSize: adapter.limits.maxBufferSize,
            },
        });
        const [traceModule, presentModule, core] = await Promise.all([
            loadShader(device, 'shaders/trace.wgsl'),
            loadShader(device, 'shaders/present.wgsl'),
            createCore(),
        ]);
        return new Renderer(canvas, adapter, device, traceModule, presentModule, core);
    }

    constructor(canvas, adapter, device, traceModule, presentModule, core) {
        this.canvas = canvas;
        this.device = device;
        this.core = core;
        const info = adapter.info ?? {};
        this.adapterName = info.description || [info.vendor, info.architecture].filter(Boolean).join(' ') || 'Unknown GPU';
        this.context = canvas.getContext('webgpu');
        // Non-sRGB canvas format: present.wgsl encodes sRGB itself, like the native backend.
        this.format = navigator.gpu.getPreferredCanvasFormat();
        this.context.configure({ device, format: this.format, alphaMode: 'opaque' });

        this.maxPixels = Math.floor(device.limits.maxStorageBufferBindingSize / BYTES_PER_PIXEL);
        this.frameIndex = 0;
        this.width = 0;
        this.height = 0;

        this.paramsBuffer = device.createBuffer({
            label: 'frame params',
            size: core._frame_params_size(),
            usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
        });

        // The scene is uploaded once; only the camera (in the frame params) changes per frame.
        core._scene_init();
        const firstSceneBinding = core._scene_buffer_first_binding();
        this.sceneEntries = [];
        for (let i = 0; i < core._scene_buffer_count(); i++) {
            const size = core._scene_buffer_size(i);
            const buffer = device.createBuffer({
                label: `scene buffer ${i}`,
                size: Math.max(size, MIN_SCENE_BUFFER_SIZE),
                usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST,
            });
            if (size > 0) {
                device.queue.writeBuffer(buffer, 0, wasmBytes(core, core._scene_buffer_data(i), size));
            }
            this.sceneEntries.push({ binding: firstSceneBinding + i, resource: { buffer } });
        }

        this.tracePipeline = device.createComputePipeline({
            label: 'trace',
            layout: 'auto',
            compute: { module: traceModule, entryPoint: 'main' },
        });
        this.presentPipeline = device.createRenderPipeline({
            label: 'present',
            layout: 'auto',
            vertex: { module: presentModule, entryPoint: 'vsMain' },
            fragment: { module: presentModule, entryPoint: 'fsMain', targets: [{ format: this.format }] },
            primitive: { topology: 'triangle-list' },
        });
    }

    // Largest size <= (width, height) with the same aspect ratio whose radiance buffer fits the device limits.
    clampSize(width, height) {
        const scale = Math.min(1, Math.sqrt(this.maxPixels / Math.max(1, width * height)));
        const maxDim = this.device.limits.maxTextureDimension2D;
        return [
            Math.max(1, Math.min(maxDim, Math.floor(width * scale))),
            Math.max(1, Math.min(maxDim, Math.floor(height * scale))),
        ];
    }

    resize(width, height) {
        if (width === this.width && height === this.height) {
            return;
        }
        this.width = width;
        this.height = height;

        this.radianceBuffer?.destroy();
        this.radianceBuffer = this.device.createBuffer({
            label: 'radiance',
            size: width * height * BYTES_PER_PIXEL,
            usage: GPUBufferUsage.STORAGE,
        });
        const frameEntries = [
            { binding: FRAME_PARAMS_BINDING, resource: { buffer: this.paramsBuffer } },
            { binding: RADIANCE_BINDING, resource: { buffer: this.radianceBuffer } },
        ];
        // 'auto' layouts only contain the bindings a shader uses; present doesn't touch the scene.
        this.traceBindGroup = this.device.createBindGroup({
            layout: this.tracePipeline.getBindGroupLayout(0),
            entries: [...frameEntries, ...this.sceneEntries],
        });
        this.presentBindGroup = this.device.createBindGroup({
            layout: this.presentPipeline.getBindGroupLayout(0),
            entries: frameEntries,
        });
    }

    render(time) {
        // The canvas size is set by the ResizeObserver in main.js.
        this.resize(this.canvas.width, this.canvas.height);

        const core = this.core;
        const params = core._frame_params(this.width, this.height, time, this.frameIndex++);
        this.device.queue.writeBuffer(this.paramsBuffer, 0, wasmBytes(core, params, core._frame_params_size()));

        const encoder = this.device.createCommandEncoder();

        const compute = encoder.beginComputePass({ label: 'trace' });
        compute.setPipeline(this.tracePipeline);
        compute.setBindGroup(0, this.traceBindGroup);
        compute.dispatchWorkgroups(
            Math.ceil(this.width / TRACE_WORKGROUP_SIZE),
            Math.ceil(this.height / TRACE_WORKGROUP_SIZE),
        );
        compute.end();

        const pass = encoder.beginRenderPass({
            label: 'present',
            colorAttachments: [{
                view: this.context.getCurrentTexture().createView(),
                loadOp: 'clear',
                storeOp: 'store',
                clearValue: [0, 0, 0, 1],
            }],
        });
        pass.setPipeline(this.presentPipeline);
        pass.setBindGroup(0, this.presentBindGroup);
        pass.draw(3);
        pass.end();

        this.device.queue.submit([encoder.finish()]);
    }
}
