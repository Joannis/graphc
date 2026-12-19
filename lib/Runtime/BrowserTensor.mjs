// Dense tensor bundles contain an ordered layout and independently linked
// scalar kernels. Validate the entire schedule before starting the first grid.
const tensorTile = 8192
const bounded = (n, low, high) => Number.isInteger(n) && low <= n && n <= high
const vector = (items, low, high) => Array.isArray(items) && bounded(items.length,low,high)
function volume(dims, rank, max) {
  if (!vector(dims,0,rank)) fail("bad tensor rank")
  let n = 1
  for (const size of dims) {
    if (!bounded(size,1,65536) || (n *= size) > max) fail("bad tensor size")
  }
  return n
}
const sameShape = (a,b) => Array.isArray(a) && a.length === b.length && b.every((d,i)=>a[i] === d)

function checkTensor(plan, kernels) {
  const {inputs, buffers, steps, outputs} = plan
  if (plan.format !== "graphc.tensor-layout/1" || !bounded(inputs,1,8) ||
      !vector(steps,1,32) || !vector(outputs,1,8) ||
      !vector(buffers,inputs+steps.length,inputs+steps.length)) fail("invalid tensor layout")
  const counts = buffers.map(({shape, type}) => {
    if (typeof type !== "string" || !/^(?:[iu](?:8|16|32|64)|f(?:32|64)|bool)$/.test(type))
      fail("invalid tensor element")
    return volume(shape,6,65536)
  })
  const elements = counts.reduce((x,y)=>x+y)
  if (elements !== plan.elements || elements > 262144 ||
      outputs.some(i=>!bounded(i,0,buffers.length-1)) ||
      outputs.reduce((n,i)=>n+counts[i],0) > 32768) fail("bad tensor element budget")
  const typed = (id, args, result) => {
    const sig = kernels.get(id)?.signature
    if (!sig || sig.effects.length || sig.capabilities ||
        sig.interface.result !== result || !sameShape(sig.interface.params,args))
      fail("tensor kernel signature mismatch")
  }
  let grids = 0, calls = 0
  for (let i=0; i<steps.length; ++i) {
    const {op, args, iteration, strides, lanes, order, kernel, product} = steps[i]
    const out = i + inputs, {shape,type} = buffers[out]
    const fold = op === "matmul" || op === "reduce"
    const map = op === "matmul" || op === "map"
    if (lanes !== volume(iteration,7,262144) ||
        !sameShape(fold ? iteration.slice(0,-1) : iteration, shape) ||
        !vector(args,1,8) || !vector(strides,args.length,args.length) ||
        (fold && (!iteration.length || !["tree","left"].includes(order))) ||
        (!fold && order !== undefined)) fail("bad tensor step")
    const types = args.map((source,j) => {
      const row = strides[j]
      if (!bounded(source,0,out-1) || !vector(row,iteration.length,iteration.length) ||
          row.some(x=>!bounded(x,0,65536)) ||
          row.reduce((n,x,k)=>n+x*(iteration[k]-1),0) >= counts[source])
        fail("tensor stride exceeds buffer")
      return buffers[source].type
    })
    if (map) {
      if (op === "matmul" && args.length !== 2) fail("bad matrix arity")
      typed(fold ? product : kernel,types,type)
    } else if (!["reshape","broadcast","transpose","reduce"].includes(op) ||
               args.length !== 1 || types[0] !== type) fail("bad tensor operation")
    let jobs = map ? lanes : 0, pages = Math.ceil(jobs/tensorTile)
    if (fold) {
      typed(kernel,[type,type],type)
      let width = iteration.at(-1), blocks = counts[out]
      jobs += (width-1)*blocks
      if (order === "left") pages += (width-1)*Math.ceil(blocks/tensorTile)
      else while (width > 1) {
        pages += Math.ceil(Math.floor(width/2)*blocks/tensorTile)
        width = Math.ceil(width/2)
      }
    }
    if (steps[i].grids !== pages || steps[i].calls !== jobs ||
        (grids += pages) > 256 || (calls += jobs) > 262144) fail("tensor dispatch limit")
  }
  if (calls !== plan.calls || grids !== plan.grids) fail("invalid tensor work budget")
  return counts
}

export async function createGraphCTensor(bytes, description) {
  const manifest = structuredClone(description)
  if (manifest.format !== "graphc.tensor-browser/1" ||
      !bounded(manifest.bytes,8,limit) || bytes.byteLength !== manifest.bytes)
    fail("incompatible tensor bundle")
  const data = new Uint8Array(bytes).slice()
  if (await checksum(data) !== manifest.sha256 ||
      new DataView(data.buffer).getUint32(0) !== 0x47435401) fail("tensor bundle digest or magic")
  const begin = 8 + new DataView(data.buffer).getUint32(4)
  if (begin > data.length || begin > 4*1024*1024+8) fail("invalid tensor descriptor")
  const spec = JSON.parse(new TextDecoder("utf-8",{fatal:true}).decode(data.subarray(8,begin)))
  const gpu = spec.target === "webgpu"
  if ((!gpu && spec.target !== "wasm32-unknown-unknown") ||
      spec.target !== manifest.target || spec.entry !== manifest.entry ||
      !vector(spec.kernels,0,64) || spec.kernels.length !== manifest.kernels)
    fail("invalid tensor targets")
  const kernels = new Map()
  let offset = begin
  for (const item of spec.kernels) {
    if (kernels.has(item.entry) || !bounded(item.bytes,8,data.length-offset))
      fail("invalid tensor kernel section")
    kernels.set(item.entry,item)
    offset += item.bytes
  }
  if (offset !== data.length) fail("trailing tensor bytes")
  const plan = spec.layout
  const counts = checkTensor(plan,kernels)
  const functions = new Map()
  offset = begin
  for (const item of spec.kernels) {
    const code = data.subarray(offset,offset+item.bytes)
    offset += item.bytes
    if (gpu) functions.set(item.entry,await makeGPU(code,item,true))
    else {
      const cpu = await createGraphC(code,item)
      functions.set(item.entry,rows=>({results:rows.map(row=>cpu(row).result)}))
    }
  }

  return async function execute(args) {
    if (!vector(args,plan.inputs,plan.inputs)) fail("wrong tensor argument count")
    const buffers = Array.from(args,(arg,i) => {
      const {shape,type} = plan.buffers[i]
      if (!(sameFields(arg,["shape","values"]) ||
            (sameFields(arg,["shape","type","values"]) && type === arg.type)) ||
          !sameShape(arg.shape,shape) || !vector(arg.values,counts[i],counts[i]))
        fail("bad tensor argument")
      return Array.from(arg.values,v=>unpack(type,[scalar(type,v)],0))
    })
    let grids = 0, calls = 0
    const apply = async (id,n,row) => {
      const values = []
      for (let base=0; base<n; base+=tensorTile) {
        const length = Math.min(tensorTile,n-base)
        const rows = Array.from({length},(_,i)=>row(i+base))
        const response = await functions.get(id)(rows)
        if (!vector(response.results,length,length)) fail("tensor result count")
        for (const value of response.results) values.push(value)
        ++grids
        calls += length
      }
      return values
    }
    for (const {op,args,iteration,strides,lanes,order,kernel,product} of plan.steps) {
      const read = (j,lane) => {
        let index = 0
        for (let d=iteration.length-1; d>=0; --d) {
          index += strides[j][d]*(lane%iteration[d])
          lane = Math.floor(lane/iteration[d])
        }
        return buffers[args[j]][index]
      }
      let data = op === "matmul" || op === "map" ?
        await apply(op === "matmul" ? product : kernel,lanes,lane=>args.map((_,j)=>read(j,lane))) :
        Array.from({length:lanes},(_,lane)=>read(0,lane))
      if (order) {
        const blocks = counts[buffers.length]
        let width = iteration.at(-1)
        if (order === "left") {
          let acc = Array.from({length:blocks},(_,i)=>data[i*width])
          for (let k=1; k<width; ++k)
            acc = await apply(kernel,blocks,i=>[acc[i],data[i*width+k]])
          data = acc
        } else while (width > 1) {
          const pairs = Math.floor(width/2)
          const next = await apply(kernel,blocks*pairs,i=>{
            const j = Math.floor(i/pairs)*width + 2*(i%pairs)
            return [data[j],data[j+1]]
          })
          data = width%2 ? Array.from({length:blocks*(pairs+1)},(_,i)=>{
            const block = Math.floor(i/(pairs+1)), pos = i%(pairs+1)
            return pos === pairs ? data[(block+1)*width-1] : next[block*pairs+pos]
          }) : next
          width = Math.ceil(width/2)
        }
      }
      if (data.length !== counts[buffers.length]) fail("tensor output shape mismatch")
      buffers.push(data)
    }
    if (calls !== plan.calls || grids !== plan.grids) fail("tensor execution count mismatch")
    return {results:plan.outputs.map(i=>({...structuredClone(plan.buffers[i]),values:buffers[i]})),
            executed_calls:calls,executed_grids:grids,wasm_compared:gpu ? calls : 0,
            target:spec.target}
  }
}

export async function loadGraphCTensor(base = new URL(".", import.meta.url)) {
  return loadFiles(base, createGraphCTensor, "kernels.bin")
}
