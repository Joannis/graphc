// GraphC WebAssembly frame ABI v1. The application supplies the manifest
// beside its module. Each invocation gets fresh memory, including after a trap.
const fail = (message) => { throw new TypeError(message) }
const keys = value => {
  if (!value || typeof value !== "object" || Array.isArray(value)) fail("expected an object")
  return Object.keys(value).sort()
}
function sameFields(value, fields) {
  const names = keys(value)
  return fields.length === names.length && fields.every((name, i) => name === names[i])
}
const u64 = n => BigInt.asUintN(64, n)
const zeros = n => Array(n).fill(0n)
const precise = n => Number.isSafeInteger(Number(n)) ? Number(n) : n
const ieee = new DataView(new ArrayBuffer(8))
const limit = 16 * 1024 * 1024

function scalar(type, value) {
  if (type === "bool") {
    if (typeof value !== "boolean") fail("expected a Boolean")
    return value ? 1n : 0n
  }
  if (type === "f32" || type === "f64") {
    if (!Number.isFinite(value)) fail("expected a finite number")
    if (type === "f32") {
      const n = Math.fround(value)
      if (!Number.isFinite(n)) fail("f32 overflow")
      ieee.setFloat32(0, n || 0)
      return BigInt(ieee.getUint32(0))
    }
    ieee.setFloat64(0, value || 0)
    return ieee.getBigUint64(0)
  }
  if (!/^[iu](8|16|32|64)$/.test(type)) fail("unsupported scalar")
  if (typeof value === "string" && /^-?(0|[1-9][0-9]{0,19})$/.test(value)) value = BigInt(value)
  if (typeof value !== "bigint" && !Number.isSafeInteger(value)) fail("expected an exact integer")
  const n = BigInt(value)
  const bits = Number(type.slice(1))
  const narrow = type[0] === "i" ? BigInt.asIntN : BigInt.asUintN
  if (narrow(bits, n) !== n) fail("integer outside " + type + " range")
  return u64(n)
}

function layout(type) {
  if (typeof type === "string" || type.enum) return 1
  if (type.array) return type.length * layout(type.array)
  if (type.vector) return 1 + type.capacity * layout(type.vector)
  if (type.string) return 1 + type.string
  if (type.variant) return variant(type).size
  if (type.record) return keys(type.record).reduce((n, k) => n + layout(type.record[k]), 0)
  return 1 + layout(type.ok) + layout(type.error)
}

function variant(type) {
  let stride = type.capacity ? 2 : 1
  const cases = keys(type.variant).map(name => {
    const fields = type.variant[name]
    return {name, fields: keys(fields).map(key => {
      const offset = stride, type = fields[key]
      if (type !== "self") stride += layout(type)
      return {offset, type, key}
    })}
  })
  return {cases, stride, size: stride * (type.capacity || 1)}
}

function pack(type, value) {
  if (typeof type === "string") return [scalar(type, value)]
  if (type.enum) {
    const index = type.enum.indexOf(value)
    if (index < 0) fail("unknown enum case")
    return [BigInt(index)]
  }
  if (type.array || type.vector || type.string) {
    if (type.string) {
      if (typeof value !== "string" || value.length > 2 * type.string) fail("expected a bounded string")
      value = Array.from(value, c => {
        const n = c.codePointAt(0)
        if (n >= 0xd800 && n <= 0xdfff) fail("unpaired surrogate")
        return n
      })
    }
    const n = type.length || type.capacity || type.string
    if (!Array.isArray(value) || value.length > n || (type.array && value.length !== n))
      fail("unexpected sequence length")
    const element = type.array || type.vector || "i64"
    const result = type.array ? [] : [BigInt(value.length)]
    for (const item of value) result.push(...pack(element, item))
    return result.concat(zeros((n-value.length)*layout(element)))
  }
  if (type.record) {
    const fields = keys(type.record)
    if (!sameFields(value, fields)) fail("unexpected record fields")
    return fields.flatMap(key => pack(type.record[key], value[key]))
  }
  if (type.variant) {
    const {size, stride, cases} = variant(type)
    const result = zeros(size)
    let cursor = 0
    function write(node) {
      const base = cursor
      cursor += stride
      const labels = keys(node)
      const tag = cases.findIndex(c => c.name === labels[0])
      if (cursor > size || labels.length !== 1 || tag < 0) fail("invalid variant")
      const data = node[labels[0]], fields = cases[tag].fields
      if (!sameFields(data, fields.map(f => f.key))) fail("unexpected variant fields")
      result[base] = BigInt(tag)
      for (const field of fields) {
        const item = data[field.key]
        if (field.type === "self") write(item)
        else pack(field.type, item).forEach((word, i) => {result[base+field.offset+i] = word})
      }
      if (type.capacity) result[base+1] = BigInt((cursor-base)/stride)
    }
    write(value)
    return result
  }
  const fields = keys(value)
  if (fields.length !== 1 || !["ok","error"].includes(fields[0])) fail("invalid Result")
  return fields[0] === "ok"
    ? [1n, ...pack(type.ok, value.ok), ...zeros(layout(type.error))]
    : [0n, ...zeros(layout(type.ok)), ...pack(type.error, value.error)]
}

function unpack(type, words, base) {
  const x = words[base]
  if (type === "bool") return x === 1n
  if (type === "f32") {
    ieee.setUint32(0, Number(x))
    return ieee.getFloat32(0)
  }
  if (type === "f64") {
    ieee.setBigUint64(0, x)
    return ieee.getFloat64(0)
  }
  if (typeof type === "string") return precise(type[0] === "i" ? BigInt.asIntN(64, x) : x)
  if (type.enum) return type.enum[Number(x)]
  if (type.array || type.vector || type.string) {
    const n = type.array ? type.length : Number(x)
    if (n > (type.length || type.capacity || type.string)) fail("bad result length")
    const element = type.array || type.vector || "i64"
    const first = base + (type.array ? 0 : 1)
    const result = Array.from({length:n}, (_, i) => unpack(element, words, first+i*layout(element)))
    return type.string ? String.fromCodePoint(...result) : result
  }
  if (type.record) {
    let cursor = base
    return Object.fromEntries(keys(type.record).map(k => {
      const item = unpack(type.record[k], words, cursor)
      cursor += layout(type.record[k])
      return [k, item]
    }))
  }
  if (type.variant) {
    const {stride, size, cases} = variant(type)
    let cursor = base
    function read() {
      const start = cursor, tag = cases[Number(words[start])]
      cursor += stride
      if (!tag || cursor > base + size) fail("invalid returned variant")
      return {[tag.name]:Object.fromEntries(tag.fields.map(f =>
        [f.key, f.type === "self" ? read() : unpack(f.type, words, start+f.offset)]))}
    }
    return read()
  }
  return x === 1n ? {ok:unpack(type.ok, words, base+1)}
                  : {error:unpack(type.error, words, base+1+layout(type.ok))}
}

async function checksum(bytes) {
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes))
  return Array.from(digest, b => b.toString(16).padStart(2,"0")).join("")
}

export async function createGraphC(bytes, description) {
  const manifest = structuredClone(description)
  if (manifest.format !== "graphc.wasm/1" || bytes.byteLength !== manifest.bytes)
    fail("incompatible browser module")
  const owned = new Uint8Array(bytes).slice()
  if (await checksum(owned) !== manifest.sha256)
    fail("module digest mismatch")
  const module = await WebAssembly.compile(owned)
  if (WebAssembly.Module.imports(module).length) fail("unexpected host imports")
  const {params, result} = manifest.signature.interface
  const {effects} = manifest.signature
  if (layout(result) !== manifest.result_words ||
      params.reduce((n,t) => n + layout(t), 0) !== manifest.input_words)
    fail("frame layout mismatch")
  return function execute(args, input = new Uint8Array(), capacity = limit) {
    if (!Array.isArray(args) || args.length !== params.length) fail("wrong argument count")
    if (!(input instanceof Uint8Array) || input.length > limit ||
        (!effects.includes("input") && input.length)) fail("unexpected input")
    if (!Number.isInteger(capacity) || capacity < 0 || capacity > limit) fail("invalid output capacity")
    if (!effects.includes("output")) capacity = 0
    const values = params.flatMap((type,i) => pack(type,args[i]))
    const api = new WebAssembly.Instance(module, {}).exports
    const first = api.__heap_base.value
    const dst = first + 8*values.length, written = dst + 8*manifest.result_words
    const src = written + 8, out = src + input.length
    const extra = out + capacity - api.memory.buffer.byteLength
    if (extra > 0) api.memory.grow(Math.ceil(extra / 65536))
    const view = new DataView(api.memory.buffer)
    const word = pos => view.getBigUint64(pos,true)
    values.forEach((v,i) => view.setBigUint64(first+8*i,v,true))
    new Uint8Array(api.memory.buffer,src,input.length).set(input)
    try {
      api.graphc_run(first,dst,src,BigInt(input.length),out,BigInt(capacity),written)
    } catch (trap) {
      const offset = api.graphc_status.value, reason = manifest.guards[Number(word(offset))]
      if (!reason) throw trap
      const hex = [8,16].map(i => word(offset+i).toString(16).padStart(16,"0")).join("")
      const node = [hex.slice(0,8),hex.slice(8,12),hex.slice(12,16),hex.slice(16,20),hex.slice(20)].join("-")
      throw Object.assign(new Error(reason), {code:reason, node, site:Number(word(offset+24))})
    }
    const count = Number(word(written))
    if (count > capacity) fail("invalid output length")
    const words = Array.from({length:manifest.result_words}, (_,i) => word(dst+8*i))
    const answer = unpack(result, words, 0)
    if (pack(result, answer).some((v,i) => v !== words[i])) fail("noncanonical return frame")
    return {result:answer, output:new Uint8Array(api.memory.buffer, out, count).slice()}
  }
}

async function loadFiles(base, create, file = "app.wasm") {
  const [wasm, descriptor] = await Promise.all([file, "manifest.json"].map(path => fetch(new URL(path,base))))
  if (!wasm.ok || !descriptor.ok) throw new Error("could not load GraphC application")
  return create(await wasm.arrayBuffer(), await descriptor.json())
}

export async function loadGraphC(base = new URL(".", import.meta.url)) {
  return loadFiles(base, createGraphC)
}
