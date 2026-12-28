import {loadGraphC} from "./graphc.mjs";

const TILE = 32;
const kernel = loadGraphC();

self.onmessage = async ({data}) => {
    const {id, mode, width, height, zoom} = data;
    try {
        const execute = await kernel;
        const field = new Uint8Array(width * height);
        const julia = mode === "julia";
        const scale = (julia ? 3.15 : 3.35) / (width * zoom);
        const centerX = julia ? 0 : -.62;
        for (let row = 0; row < height; row++) {
            const y = (row - (height - 1) / 2) * scale;
            for (let col = 0; col < width; col += TILE) {
                const x = centerX + (col - (width - 1) / 2) * scale;
                const {result} = execute([julia, x, y, scale, -.8, .156]);
                field.set(result.slice(0, width - col), row * width + col);
            }
        }
        self.postMessage({id, field}, [field.buffer]);
    } catch (error) {
        self.postMessage({id, error: error.message});
    }
};
