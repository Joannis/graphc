import {loadGraphC, loadGraphCGPU, loadGraphCTensor} from "./graphc.mjs"

self.onmessage = async ({data}) => {
  try {
    if (data.webgpu || data.tensor) {
      const run = await (data.tensor ? loadGraphCTensor() : loadGraphCGPU())
      self.postMessage(await run(data.args))
      return
    }
    const run = await loadGraphC()
    const {result, output} = run(data.args, new TextEncoder().encode(data.input))
    self.postMessage({result, output:new TextDecoder().decode(output)})
  } catch (error) {
    const site = error.node ? " at " + error.node + " #" + error.site : ""
    self.postMessage({error:String(error) + site})
  }
}
