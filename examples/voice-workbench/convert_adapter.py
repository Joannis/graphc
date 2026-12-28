"""Map the pinned GraphC LoRA's physical Dory layer tensors to llama.cpp names."""

import hashlib
import json
from pathlib import Path
import struct
import sys

import gguf
import numpy as np

ADAPTER_SHA = "bf3b37035c6e7ac52ecd54c3f836bc6b4ebb64396a3f74fb7a396a1e7e600358"
LAYERS = (5, 12, 19, 26, 33, 42)
RANK = 8
INPUT = 3072
OUTPUTS = {"q": 3072, "v": 1024}


def convert(base, src, dest):
    raw = Path(src).read_bytes()
    if hashlib.sha256(raw).hexdigest() != ADAPTER_SHA:
        raise ValueError("GraphC adapter does not match the pinned Hugging Face revision.")
    (size,) = struct.unpack_from("<Q", raw)
    header = json.loads(raw[8:8 + size])
    payload = memoryview(raw)[8 + size:]
    reader = gguf.GGUFReader(base)
    if reader.fields["general.architecture"].contents() != "dory2":
        raise ValueError("The base GGUF must identify itself as dory2.")
    base_shapes = {tensor.name: tuple(tensor.shape) for tensor in reader.tensors}
    writer = gguf.GGUFWriter(dest, "dory2")
    writer.add_type(gguf.GGUFType.ADAPTER)
    writer.add_name("GraphC Dory2 4B LoRA")
    writer.add_string(gguf.Keys.Adapter.TYPE, "lora")
    writer.add_float32(gguf.Keys.Adapter.LORA_ALPHA, 16.0)

    for layer in LAYERS:
        for projection, output in OUTPUTS.items():
            target = f"blk.{layer}.attn_{projection}.weight"
            if base_shapes.get(target) != (INPUT, output):
                raise ValueError(f"Base target {target} is missing or has an unexpected shape.")
            for suffix, shape in (("A", (RANK, INPUT)), ("B", (output, RANK))):
                source = f"model.layers.{layer}.mixer.{projection}_proj.lora_{suffix}.weight"
                tensor = header.pop(source)
                start, stop = tensor["data_offsets"]
                if (tensor["dtype"] != "F32" or tuple(tensor["shape"]) != shape
                        or not 0 <= start < stop <= len(payload) or stop - start != 4 * np.prod(shape)):
                    raise ValueError(f"Adapter matrix {source} has an unexpected format.")
                values = np.frombuffer(payload[start:stop], dtype="<f4").reshape(shape)
                if not np.isfinite(values).all():
                    raise ValueError(f"Adapter matrix {source} contains nonfinite weights.")
                writer.add_tensor(f"{target}.lora_{suffix.lower()}", values)
    if set(header) - {"__metadata__"}:
        raise ValueError("The adapter contains extra matrices.")
    writer.write_header_to_file()
    writer.write_kv_data_to_file()
    writer.write_tensors_to_file()
    writer.close()


if __name__ == "__main__":
    convert(*map(Path, sys.argv[1:]))
