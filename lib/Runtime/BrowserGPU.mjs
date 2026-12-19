// Appended to the frame adapter at configure time. Dispatch only a kernel
// paired with a GraphC reference module, then compare every output word.
function productWidth(type, other, scalar, depth = 0) {
  if (type === scalar && other === scalar) return 1
  if (depth > 64 || !type || typeof type !== "object" || !other || typeof other !== "object")
    fail("incompatible GPU type")
  if (sameFields(type, ["array", "length"]) && sameFields(other, ["array", "length"]) &&
      Number.isInteger(type.length) && type.length === other.length && type.length > 0 && type.length <= 64)
    return type.length * productWidth(type.array, other.array, scalar, depth+1)
  if (sameFields(type, ["record"]) && sameFields(other, ["record"]) &&
      sameFields(other.record, keys(type.record)))
    return keys(type.record).reduce((n,k) =>
      n + productWidth(type.record[k], other.record[k], scalar, depth+1), 0)
  fail("unsupported GPU product")
}

function gpuShape(manifest) {
  const {signature, layout:shape} = manifest
  const {params, result} = signature.interface
  if (shape.format !== "graphc.kernel/2" || !["f32","i32","u32"].includes(shape.scalar) ||
      shape.requires_cpu_check !== (shape.scalar === "f32") || signature.effects.length ||
      signature.capabilities || !Array.isArray(params) || params.length < 1 || params.length > 7 ||
      !Array.isArray(shape.input_words) || params.length !== shape.input_words.length ||
      !Array.isArray(shape.interface.params) || params.length !== shape.interface.params.length)
    fail("incompatible GPU layout")
  const widths = params.map((type,i) => productWidth(type, shape.interface.params[i], shape.scalar))
  if (widths.some((n,i) => n < 1 || n !== shape.input_words[i]) ||
      widths.reduce((a,b) => a+b, 0) > 64 || shape.output_words < 1 || shape.output_words > 64 ||
      productWidth(result,shape.interface.result,shape.scalar) !== shape.output_words)
    fail("GPU stride mismatch")
  return {params, result, widths, output:shape.output_words, scalar:shape.scalar}
}

// No retained GPU resources cross a batch boundary, even on validation,
// device loss or readback failure. The page also isolates this in a worker.
async function dispatchGPU(shader, rows, columns, bytes) {
  const adapter = await globalThis.navigator?.gpu?.requestAdapter()
  if (!adapter) throw Object.assign(new Error("WebGPU unavailable"), {code:"device_unavailable"})
  const device = await adapter.requestDevice()
  const buffers = []
  const allocate = (size,usage) => {
    const buffer = device.createBuffer({size,usage})
    buffers.push(buffer)
    return buffer
  }
  try {
    device.pushErrorScope("validation")
    device.pushErrorScope("out-of-memory")
    device.pushErrorScope("internal")
    const module = device.createShaderModule({code:shader})
    const pipeline = await device.createComputePipelineAsync({
      layout:"auto", compute:{module,entryPoint:"graphc_map"}})
    for (const column of columns) {
      const storage = allocate(column.byteLength, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST)
      device.queue.writeBuffer(storage,0,column)
    }
    const output = allocate(bytes, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC)
    const group = device.createBindGroup({layout:pipeline.getBindGroupLayout(0),
      entries:buffers.map((buffer,binding) => ({binding,resource:{buffer}}))})
    const staging = allocate(bytes, GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST)
    const commands = device.createCommandEncoder()
    const pass = commands.beginComputePass()
    pass.setPipeline(pipeline)
    pass.setBindGroup(0,group)
    pass.dispatchWorkgroups(Math.ceil(rows / 64))
    pass.end()
    commands.copyBufferToBuffer(output,0,staging,0,bytes)
    device.queue.submit([commands.finish()])
    await staging.mapAsync(GPUMapMode.READ)
    const words = new Uint32Array(staging.getMappedRange()).slice()
    staging.unmap()
    for (let i=0; i<3; ++i) {
      const problem = await device.popErrorScope()
      if (problem) throw new Error(problem.message)
    }
    return words
  } finally {
    for (const buffer of buffers) buffer.destroy()
    device.destroy()
  }
}

export async function createGraphCGPU(bytes, description) {
  return makeGPU(bytes,description,false)
}

async function makeGPU(bytes, description, grid) {
  const manifest = structuredClone(description)
  if (manifest.format !== "graphc.webgpu/1" || typeof manifest.shader !== "string" ||
      !manifest.shader.length || manifest.shader.length > 512 * 1024)
    fail("incompatible browser kernel")
  const shape = gpuShape(manifest)
  if (grid && (shape.output !== 1 || shape.widths.some(n=>n !== 1)))
    fail("expected scalar grid kernel")
  const owned = new Uint8Array(bytes).slice()
  if (await checksum(new TextEncoder().encode(manifest.shader)) !== manifest.shader_sha256)
    fail("shader digest mismatch")
  const reference = await createGraphC(owned, {...manifest,format:"graphc.wasm/1"})
  const word = n => Number(BigInt.asUintN(32,n))
  return async function execute(rows) {
    if (!Array.isArray(rows) || rows.length < 1 || rows.length > (grid ? 8192 : 256))
      fail(grid ? "expected 1..8192 GPU lanes" : "expected 1..256 GPU rows")
    const count = rows.length
    const columns = shape.widths.map(n => new Uint32Array(count*n))
    const checks = new Uint32Array(count*shape.output)
    // Read each input once and derive both executions from its canonical
    // words. The caller cannot change the comparison during an await.
    for (let i=0; i<count; ++i) {
      const row = rows[i]
      if (!Array.isArray(row) || row.length !== columns.length) fail("wrong GPU argument count")
      const args = shape.params.map((type,j) => {
        const words = pack(type,row[j])
        columns[j].set(words.map(word),i*shape.widths[j])
        return unpack(type,words,0)
      })
      checks.set(pack(shape.result,reference(args).result).map(word),i*shape.output)
    }
    const received = await dispatchGPU(manifest.shader,count,columns,checks.byteLength)
    const results = []
    for (let i=0; i<count; ++i) {
      const values = []
      for (let j=0; j<shape.output; ++j) {
        const pos = i*shape.output+j
        let actual = received[pos]
        if (shape.scalar === "f32" && actual === 0x80000000) actual = 0
        if (checks[pos] !== actual)
          throw Object.assign(new Error("WebGPU disagrees with WebAssembly at row " + i),
                              {code:"device_mismatch",row:i,word:j})
        const n = BigInt(actual)
        values.push(shape.scalar === "i32" ? u64(BigInt.asIntN(32,n)) : n)
      }
      results.push(unpack(shape.result,values,0))
    }
    return {results, accelerator:{backend:"webgpu",kernel:manifest.kernel,threads:count,
                                 reference:"wasm",compared_words:checks.length}}
  }
}

export async function loadGraphCGPU(base = new URL(".", import.meta.url)) {
  return loadFiles(base, createGraphCGPU)
}
