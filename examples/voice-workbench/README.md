# GraphC Voice Workbench on WendyOS

Talk through an app idea with a local assistant. Edit the resulting spec, then
select **Approve & build**. GraphC Dory 2.0 generates the browser UI, the GraphC
function that implements its main rule, and example cases. The workbench runs
the cases in the GraphC native worker and again in the browser's WebAssembly
format before updating the localhost preview.

The workbench currently builds interactive browser apps with local UI state and
a pure GraphC function over integers, booleans and floating-point values. The
WendyOS app requests admin, build, GPU, audio and display entitlements. Generated
apps run as web pages. The manifest orders audio and display before build so
WendyOS can reuse their existing cgroup namespace. See the [execution and trust boundaries](../../docs/rfcs/0168-offline-voice-workbench.md).

## Prepare and install

Run these commands from the GraphC repository. The one-time preparation and
image build download the toolchains, dependencies and models. The build context
is generated under `build/voice-workbench/context`. Runtime uses the assets in
the resulting image and needs no internet or API keys.

```sh
python3 examples/voice-workbench/prepare.py
wendy project validate --file build/voice-workbench/context/wendy.json
wendy run --prefix build/voice-workbench/context --builder docker \
  --skip-cloud-registration --device JETSON_HOST --detach
```

The image targets NVIDIA Jetson Orin and Thor on 64-bit WendyOS with a driver
that supports the bundled CUDA 13.2 runtime. Use
`--build-arg CUDA_ARCHITECTURES=87-real` for Orin-only builds or
`--build-arg CUDA_ARCHITECTURES=110-real` for Thor-only builds. Build on a machine
with a Linux ARM64 Docker builder and free space for the CUDA build image and
approximately 3 GB of models. The workbench binds to the Jetson's loopback
interface through host networking.

On the Jetson, open **http://127.0.0.1:8787** in a browser with microphone access.
Choose **Talk**, then **Finish** to send a turn. You can also type. Play spoken
replies through the browser's configured output device. The published preview
is on **http://127.0.0.1:8788** and is embedded in the workbench. **Open app**
opens it in its own tab. To use the workbench from your workstation, open an
authenticated LAN connection through the Wendy CLI, then visit the same
localhost address on your workstation.

```sh
python3 examples/voice-workbench/forward.py --device JETSON_HOST
```

The relay forwards only the console and preview through the running workbench
container. It requires the device operator's existing WendyOS permissions.
Keep both local ports free before starting it.

Conversation history and the current spec are stored in the browser. Deployed
builds and their source live in the app's persistent `/state` volume. A failed
build leaves the last successful preview available.

## Model bundle

- **GraphC Dory 2.0** uses CUDA inference and the pinned [GraphC-Dory2-4B LoRA][adapter] with a
  [Q4_K_M Dory 2.0 4B base][base]. The image build verifies and converts the
  24 custom FP32 matrices to GGUF with their original rank and scale. llama.cpp
  must report the adapter active before the workbench accepts a request. Both
  conversational and build turns use this local model with separate prompts.
- **Speech recognition** uses [Whisper Small Q5_1][whisper] and whisper.cpp on the Jetson CPU.
  **Spoken replies** use [Piper Lessac High][piper], an English voice. The
  conversation is turn-based. The console keeps text visible for review.
- **GraphC** builds against LLVM and MLIR 22.1.8 using their CMake packages.
  The image includes GraphC, its isolated runner and `wasm-ld` so application
  builds continue offline.

Start a rebuild from the verified model cache with
`python3 examples/voice-workbench/prepare.py --offline`. The current adapter
and its matrix layout are pinned together in `prepare.py` and
`convert_adapter.py`. A checkpoint with a different layout needs a
corresponding conversion and validation before it can replace this adapter.

## Local checks

With the GraphC development build and Node.js available, run the focused
workbench checks from the GraphC repository.

```sh
GRAPHC_BIN="$PWD/build/dev/graphc" python3 -B examples/voice-workbench/test_workbench.py
```

Those checks cover verified publishing, preservation after a rejected rebuild,
and equal policy results from warm and fresh runs. The adapter's published
evaluation showed no measured gain on its expression-rewrite cases. A
workbench build checks its included cases, which cannot establish complete
spec conformance or prove that the fine-tune gives better results.

[adapter]: https://huggingface.co/JoannisO/GraphC-Dory2-4B-LoRA/tree/33d1b0634a3ba0a0d2d42df8cb08739ff2e08462
[base]: https://huggingface.co/niruai/NVIDIA-Nemotron-Labs-Dory2.0-4B-GGUF/tree/6f16393cbbf5ad26a29b52dbc61e57852aaeac87
[whisper]: https://huggingface.co/ggerganov/whisper.cpp/tree/5359861c739e955e79d9a303bcbc70fb988958b1
[piper]: https://huggingface.co/rhasspy/piper-voices/tree/21413ff6fd1e18dd66ab111ba5f0b111d8a7f55c/en/en_US/lessac/high

## TV preview and Pi goals

A request for a fractal animation selects a checked Mandelbrot and Julia canvas
template. GraphC computes 32 neighboring pixels per call in the browser's
WebAssembly worker. The canvas animates the palette locally. Left and Right
select a fractal, Up and Down change zoom, and Space or Enter toggles playback.
The workbench preview opens full-size in a browser on the TV's HDMI source.

On a workstation with Pi 1.6 and Chrome or Chromium, open a restricted Pi session
from the repository root with the Jetson's two localhost ports forwarded.

```sh
pi --offline --no-extensions --no-tools --no-mcp --no-skills \
  --no-context-files --no-prompt-templates --no-session \
  -e "$PWD/examples/voice-workbench/pi/extension.ts"
```

Submit an approved request in Pi.

```text
/goal Make me a TV UI showing a fractal animation
```

Pi sends the spec to the Jetson, follows its native and WebAssembly checks,
and then verifies the rendered animation and keyboard controls in an isolated
Chromium profile. A failed acceptance check feeds its diagnostic into the
next build attempt. The goal records the artifact and check result in
`build/voice-workbench/pi-goal.json`. `/goal status`, `/goal pause` and
`/goal resume` manage the run. Pausing the local monitor allows a submitted
Jetson build to finish. A goal with three unsuccessful submissions reports a
blocker. The saved goal can resume after the blocker is addressed.

For another app, use `/goal --check PATH <approved spec>` with a trusted local
JavaScript module that exports an async checker. Its arguments are the exact
localhost preview URL and an AbortSignal. It must throw if acceptance fails
and return a concrete observation on success. Model inference stays in the
workbench and uses the bundled Dory checkpoint.
