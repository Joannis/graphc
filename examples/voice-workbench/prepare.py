"""Prepare the Wendy build context from pinned assets and this GraphC checkout."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
DEFAULT = REPO / "build/voice-workbench"
HUB = "https://huggingface.co"
DORY = f"{HUB}/niruai/NVIDIA-Nemotron-Labs-Dory2.0-4B-GGUF/resolve/6f16393cbbf5ad26a29b52dbc61e57852aaeac87"
ADAPTER = f"{HUB}/JoannisO/GraphC-Dory2-4B-LoRA/resolve/33d1b0634a3ba0a0d2d42df8cb08739ff2e08462"
VOICE = (f"{HUB}/rhasspy/piper-voices/resolve/21413ff6fd1e18dd66ab111ba5f0b111d8a7f55c"
         "/en/en_US/lessac/high")
WHISPER = f"{HUB}/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1"
ASSETS = {
    "base.gguf": (f"{DORY}/Dory2.0-4B-Q4_K_M.gguf",
                  "33983d7eaee7fb9617af05f98b6cad81e636153d6cb4bd12c90c115f014ddd99"),
    "adapter.safetensors": (f"{ADAPTER}/adapter.safetensors",
                            "bf3b37035c6e7ac52ecd54c3f836bc6b4ebb64396a3f74fb7a396a1e7e600358"),
    "whisper.bin": (f"{WHISPER}/ggml-small-q5_1.bin",
                    "ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb"),
    "voice.onnx": (f"{VOICE}/en_US-lessac-high.onnx",
                   "4cabf7c3a638017137f34a1516522032d4fe3f38228a843cc9b764ddcbcd9e09"),
    "voice.onnx.json": (f"{VOICE}/en_US-lessac-high.onnx.json",
                        "db42b97d9859f257bc1561b8ed980e7fb2398402050a74ddd6cbec931a92412f"),
    "dory-license.txt": (f"{ADAPTER}/LICENSE", None),
    "adapter-model-card.md": (f"{ADAPTER}/README.md", None),
    "voice-model-card.txt": (f"{VOICE}/MODEL_CARD", None),
}


def valid(path, digest):
    if not path.is_file() or path.stat().st_size == 0:
        return False
    if digest is None:
        return True
    sha = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(chunk)
    return sha.hexdigest() == digest


def ensure(root, name, url, digest, offline):
    target = root / name
    if valid(target, digest):
        return
    if offline:
        raise ValueError(f"{target} is missing or does not match the pinned asset.")
    part = target.with_suffix(target.suffix + ".part")
    subprocess.run(["curl", "--fail", "--location", "--silent", "--show-error", "--retry", "4",
                    "--output", str(part), url], check=True)
    if not valid(part, digest):
        part.unlink()
        raise ValueError(f"Digest check failed for {name}.")
    part.replace(target)


def prepare(work, offline):
    models = work / "models"
    models.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=4) as pool:
        downloads = [pool.submit(ensure, models, name, *asset, offline) for name, asset in ASSETS.items()]
        for future in downloads:
            future.result()
    context = work / "context"
    context.mkdir(exist_ok=True)
    sources = context / "graphc"
    sources.mkdir(exist_ok=True)
    for name in ("CMakeLists.txt", "CMakePresets.json", "LICENSE"):
        shutil.copy2(REPO / name, sources / name)
    for name in ("cmake", "include", "lib", "stdlib", "tools"):
        shutil.copytree(REPO / name, sources / name, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("__pycache__"))
    app = context / "workbench"
    app.mkdir(exist_ok=True)
    for name in ("compiler.py", "convert_adapter.py", "forward.py", "fractal.py", "prompts.py", "server.py", "wasm_check.mjs"):
        shutil.copy2(HERE / name, app / name)
    shutil.copytree(HERE / "web", app / "web", dirs_exist_ok=True)
    for name in ("Dockerfile", "wendy.json"):
        shutil.copy2(HERE / name, context / name)
    staged_models = context / "models"
    staged_models.mkdir(exist_ok=True)
    for name in ASSETS:
        target = staged_models / name
        target.unlink(missing_ok=True)
        target.hardlink_to(models / name)
    return context


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, default=DEFAULT)
    parser.add_argument("--offline", action="store_true", help="use only the verified local model cache")
    args = parser.parse_args()
    print(prepare(args.work_dir.resolve(), args.offline))
