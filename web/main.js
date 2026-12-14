import { Renderer } from './renderer.js';

const canvas = document.getElementById('canvas');
const statsFps = document.getElementById('stats-fps');
const statsSize = document.getElementById('stats-size');
const statsGpu = document.getElementById('stats-gpu');
const pauseCheckbox = document.getElementById('pause');

function showError(message) {
    const error = document.getElementById('error');
    error.textContent = message;
    error.hidden = false;
}

async function main() {
    const renderer = await Renderer.create(canvas);
    renderer.device.lost.then((info) => showError(`WebGPU device lost: ${info.message}`));
    renderer.device.addEventListener('uncapturederror', (event) => console.error(event.error.message));
    statsGpu.textContent = renderer.adapterName;

    // Size the canvas in device pixels so the image is sharp on HiDPI displays.
    const observer = new ResizeObserver(([entry]) => {
        const dpr = window.devicePixelRatio;
        const width = entry.devicePixelContentBoxSize?.[0].inlineSize ?? Math.round(entry.contentBoxSize[0].inlineSize * dpr);
        const height = entry.devicePixelContentBoxSize?.[0].blockSize ?? Math.round(entry.contentBoxSize[0].blockSize * dpr);
        [canvas.width, canvas.height] = renderer.clampSize(width, height);
    });
    try {
        observer.observe(canvas, { box: 'device-pixel-content-box' });
    } catch {
        observer.observe(canvas); // Safari doesn't support device-pixel-content-box.
    }

    let sceneTime = 0;
    let lastTime = performance.now();
    let fpsFrames = 0;
    let fpsWindowStart = lastTime;

    function frame(now) {
        const dt = (now - lastTime) / 1000;
        lastTime = now;
        if (!pauseCheckbox.checked) {
            sceneTime += dt;
        }

        renderer.render(sceneTime);

        // Average over half-second windows so the number is readable.
        fpsFrames++;
        const elapsed = now - fpsWindowStart;
        if (elapsed >= 500) {
            const fps = (fpsFrames * 1000) / elapsed;
            statsFps.textContent = `${fps.toFixed(1)} FPS (${(1000 / fps).toFixed(2)} ms)`;
            statsSize.textContent = `${renderer.width} x ${renderer.height}`;
            fpsFrames = 0;
            fpsWindowStart = now;
        }
        requestAnimationFrame(frame);
    }
    requestAnimationFrame(frame);
}

main().catch((error) => {
    console.error(error);
    showError(error.message);
});
