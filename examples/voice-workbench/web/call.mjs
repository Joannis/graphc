export function graph(args) {
    return new Promise((resolve, reject) => {
        const worker = new Worker(new URL("./worker.mjs", import.meta.url), {type: "module"});
        const deadline = setTimeout(() => finish("GraphC execution timed out."), 5000);
        function finish(error, result) {
            clearTimeout(deadline);
            worker.terminate();
            if (error) reject(new Error(error));
            else resolve(result);
        }
        worker.onmessage = ({data}) => finish(data.error, data.result);
        worker.onerror = event => finish(event.message || "GraphC worker failed.");
        try { worker.postMessage({args, input: ""}); }
        catch (error) { finish(error.message); }
    });
}
