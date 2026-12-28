# RFC 0167 — Adreno, CUDA, ROCm and QNN execution workers

GraphC lowers the bounded pure row fragment through the existing verified
`gpu_mlir` query. The `adreno`, `cuda`, `rocm` and `qnn` queries each
produce a separately keyed artifact. Adreno emits OpenCL C. CUDA and ROCm
emit a device C++ kernel with a shared word layout. CUDA compiles it with
NVRTC and dispatches through the CUDA driver. ROCm compiles it with HIPRTC for
the selected AMD GPU and dispatches through HIP. Each GPU kernel checks the
lane index before reading its inputs. Device compilers are asked to disable
floating-point contraction.

QNN emits a versioned operator recipe for Qualcomm's Hexagon Tensor
Processor (HTP). Its initial input and output types are scalar f32.
The recipe supports f32 constants, addition, subtraction and multiplication.
The output must be an arithmetic result with a runtime input. A vector
buffer represents the batch and device operations apply elementwise. The
worker registers graph tensors, creates the operators, finalizes the graph
and calls QNN synchronously. HTP can use reduced precision internally.
A workload whose device results differ from the CPU reference fails with
the first mismatched row.

## Build and run

Enable each worker on a host with its matching development SDK. A standard
build needs only the existing GraphC dependencies. Pass any combination of
these options to `cmake --preset dev`, then use `cmake --build --preset dev`.

| Device | CMake option | Host dependencies |
| --- | --- | --- |
| `adreno` | `-DGRAPHC_ENABLE_ADRENO=ON` | OpenCL 1.2 headers, loader and an Adreno GPU driver |
| `cuda` | `-DGRAPHC_ENABLE_CUDA=ON` | NVIDIA CUDA Toolkit with NVRTC, and a compatible NVIDIA driver |
| `rocm` | `-DGRAPHC_ENABLE_ROCM=ON` | AMD ROCm with CMake HIP package, HIPRTC and an AMD GPU driver |
| `qnn` | `-DGRAPHC_ENABLE_QNN=ON` | QAIRT headers at `GRAPHC_QNN_ROOT/include/QNN` and a compatible HTP runtime |

For ROCm outside the CMake search path pass `-DCMAKE_PREFIX_PATH=/opt/rocm`
with the actual SDK prefix. For QNN, set `GRAPHC_QNN_LIBRARY_DIR` if
`libQnnHtp.so` is outside the system loader paths. Deploy the target's
matching FastRPC driver and HTP stub and skeleton libraries. Set
`GRAPHC_QNN_DSP_PATH` at configure time when the target needs an explicit
DSP library search path. QNN's device worker is built for Linux or Android.

The installed worker binaries are siblings of `graph-runner`. OpenCL
selects a Qualcomm Adreno GPU. CUDA and ROCm select device zero. QNN
requires the HTP provider. For a compatible function, use
`graphc run DB --root UUID --device cuda -- 6 7` or send
`graph.execute` with `device` and the input rows. To inspect generated
source without a driver, use `graph.compile` with `emit` set to the
backend name. Tensor plans accept the same names per computation step.
A required device that is unavailable or fails rejects the request.

Run the standalone hardware tests on the corresponding devices:

```sh
python3 tests/Integration/device_workers.py --bin build/dev --require-device adreno
python3 tests/Integration/device_workers.py --bin build/dev --require-device cuda
python3 tests/Integration/device_workers.py --bin build/dev --require-device rocm
python3 tests/Integration/device_workers.py --bin build/dev --require-device qnn
```

The ordinary `api.device_workers` test also checks the protocol and
comparison path with a synthetic test worker. Hardware runs are the evidence
for actual device execution.

## Process and compatibility boundaries

The supervisor starts one standalone worker in a separate process group with
an empty environment and a fixed executable path. The worker applies resource
limits and Linux no-new-privileges. It relies on the host's driver, device
compiler, firmware and OS for isolation and correctness. Device libraries
require driver syscalls and may reserve a large virtual address range. The
ordinary CPU worker continues to use its existing filter. The supervisor
bounds the IPC, cancels and reaps workers, and compares all returned results
with a fresh CPU worker before making a batch available. A comparison is an
observation for these inputs. Policies that require device translation proofs
reject the new targets until matching validation support is available.

The `graphc.device/1` frame binds the selected backend and implementation
stamp to the source artifact and bounded word columns. Public batches limit
rows to 256. Tensor grids permit up to 8192 scalar rows. The reply returns
exactly one output row per submitted row. SDK handles belong to one worker
invocation. Explicit cleanup precedes a successful reply, and the worker
exits on failure or cancellation. The query cache stores compilation
artifacts. Each run obtains fresh device handles and results.

Tensor plan format `graphc.tensor-plan/2` keys shader pins by both function
and backend and records the worker implementation stamp for vendor placement.
This binds an execution to the layout, selected closure, backend artifact and
launcher policy. A prior plan pin must be regenerated. Existing Metal and
browser kernel payloads keep their wire formats.
