# syntax=docker/dockerfile:1.7
FROM docker.io/nvidia/cuda:13.2.0-devel-ubuntu24.04@sha256:a5b6256e470196fc1d5f8f62139d57d3662867746dfe1cb352d7652024047020 AS inference-source
ARG JOBS=6
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates cmake ninja-build g++ git libssl-dev python3 python3-numpy \
    && rm -rf /var/lib/apt/lists/*
ADD --checksum=sha256:29e2cb8129150a2fe2f25b2ca88434694994e7cf36000632b4cb757af8abbf87 https://codeload.github.com/shan18/llama.cpp/tar.gz/c7a2009584dce855eb7dece379010e89f1ceb521 /tmp/llama.tgz
ADD --checksum=sha256:7ab15dc88022d2425ad94dcffd8abbf1b6d7018089b4e48d6b40780738e0b445 https://codeload.github.com/ggml-org/whisper.cpp/tar.gz/refs/tags/v1.9.6 /tmp/whisper.tgz
RUN mkdir -p /src/llama /src/whisper /tmp/cuda-driver-stubs /out/dory /out/whisper \
    && tar -xzf /tmp/llama.tgz --strip-components=1 -C /src/llama \
    && tar -xzf /tmp/whisper.tgz --strip-components=1 -C /src/whisper \
    && cuda_stub="$(find -L /usr/local/cuda -path '*/stubs/libcuda.so' -print -quit)" \
    && test -f "$cuda_stub" && ln -s "$cuda_stub" /tmp/cuda-driver-stubs/libcuda.so.1
FROM inference-source AS dory-build
ARG CUDA_ARCHITECTURES="87-real;110-real"
ARG CUDA_FAST_COMPILE=min
RUN cmake -S /src/llama -B /src/llama/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DGGML_CUDA=ON -DGGML_CUDA_NCCL=OFF -DGGML_NATIVE=OFF \
    -DGGML_CUDA_FA_QUANTS=f16-f16 -DCMAKE_CUDA_FLAGS="--Ofast-compile=${CUDA_FAST_COMPILE}" \
    -DCMAKE_CUDA_ARCHITECTURES="${CUDA_ARCHITECTURES}" \
    -DCMAKE_EXE_LINKER_FLAGS=-Wl,-rpath-link,/tmp/cuda-driver-stubs \
    -DLLAMA_BUILD_UI=OFF -DLLAMA_BUILD_TESTS=OFF -DLLAMA_CURL=OFF \
    && cmake --build /src/llama/build --target llama-server --parallel "$JOBS" \
    && cp -a /src/llama/build/bin/llama-server /src/llama/build/bin/*.so* /out/dory/ \
    && cp /src/llama/LICENSE /out/dory/LICENSE
FROM inference-source AS whisper-build
RUN cmake -S /src/whisper -B /src/whisper/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DGGML_CUDA=OFF -DGGML_NATIVE=OFF \
    -DWHISPER_BUILD_TESTS=OFF \
    && cmake --build /src/whisper/build --target whisper-cli --parallel "$JOBS" \
    && find /src/whisper/build -name '*.so*' -exec cp -a {} /out/whisper/ \; \
    && cp /src/whisper/build/bin/whisper-cli /out/whisper/ \
    && cp /src/whisper/LICENSE /out/whisper/LICENSE

FROM ubuntu:24.04 AS graphc-build
ARG JOBS=6
ARG LLVM_VERSION="1:22.1.8~++20260714014902+ca7933e47d3a-1~exp1~20260714135019.80"
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates curl gnupg cmake ninja-build g++ python3 libz3-dev libsodium-dev libsqlite3-dev \
    && curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key -o /tmp/llvm.asc \
    && gpg --batch --show-keys --with-colons /tmp/llvm.asc | grep -q '6084F3CF814B57C1CF12EFD515CF4D18AF4F7421' \
    && gpg --batch --dearmor -o /usr/share/keyrings/llvm.gpg /tmp/llvm.asc \
    && echo 'deb [signed-by=/usr/share/keyrings/llvm.gpg] https://apt.llvm.org/noble/ llvm-toolchain-noble-22 main' > /etc/apt/sources.list.d/llvm.list \
    && apt-get update && apt-get install -y --no-install-recommends \
    "llvm-22-dev=$LLVM_VERSION" "libmlir-22-dev=$LLVM_VERSION" \
    "mlir-22-tools=$LLVM_VERSION" "lld-22=$LLVM_VERSION" "clang-22=$LLVM_VERSION" \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY graphc/ .
RUN cmake --preset dev -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang-22 -DCMAKE_CXX_COMPILER=clang++-22 \
    -DGRAPHC_WASM_LD=/usr/lib/llvm-22/bin/wasm-ld \
    -DCMAKE_CXX_FLAGS_RELEASE="-O1 -DNDEBUG" \
    && cmake --build --preset dev --target graphc graph-runner graph-mcp --parallel "$JOBS" \
    && mkdir -p /out/bin /out/lib /out/llvm/bin \
    && cp build/dev/graphc build/dev/graph-runner build/dev/graph-mcp /out/bin/ \
    && cp -a /usr/lib/llvm-22/lib/libLLVM.so* /usr/lib/llvm-22/lib/libMLIR.so* /out/lib/ \
    && cp -L /usr/lib/llvm-22/bin/wasm-ld /out/llvm/bin/ \
    && cp LICENSE /out/LICENSE

FROM ubuntu:24.04 AS model-assets
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates python3-venv \
    && python3 -m venv /converter \
    && /converter/bin/pip --disable-pip-version-check install --no-cache-dir \
    'numpy==2.2.6' 'pyyaml==6.0.3' 'tqdm==4.67.1' 'requests==2.32.5' \
    && rm -rf /var/lib/apt/lists/*
COPY --from=inference-source /src/llama/gguf-py/ /converter/gguf-py/
COPY workbench/convert_adapter.py /convert_adapter.py
RUN --mount=type=bind,source=models,target=/models \
    mkdir /converted && PYTHONPATH=/converter/gguf-py /converter/bin/python /convert_adapter.py \
    /models/base.gguf /models/adapter.safetensors /converted/graphc-dory.gguf

FROM docker.io/nvidia/cuda:13.2.0-runtime-ubuntu24.04@sha256:5f070a8f89e13ce9247188d7ed71a77119ed44e8be360e53c9ae1719e3089ea0
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates ffmpeg gcc libc6-dev libffi8 libgomp1 libsqlite3-0 libsodium23 \
    libz3-4 libxml2 libzstd1 libssl3t64 libedit2 libncurses6 nodejs python3-venv util-linux \
    && python3 -m venv /opt/voice \
    && /opt/voice/bin/pip --disable-pip-version-check install --no-cache-dir 'piper-tts==1.9.2' \
    && rm -rf /var/lib/apt/lists/*
COPY --from=graphc-build /out/bin/ /opt/graphc/bin/
COPY --from=graphc-build /out/LICENSE /opt/graphc/LICENSE
COPY --from=graphc-build /usr/lib/aarch64-linux-gnu/libLLVM.so.22.1 /opt/graphc/lib/
COPY --from=graphc-build /usr/lib/llvm-22/lib/libMLIR.so.22.1 /opt/graphc/lib/
COPY --from=graphc-build /out/llvm/bin/wasm-ld /usr/lib/llvm-22/bin/wasm-ld
COPY --from=dory-build /out/dory/ /opt/dory/
COPY --from=whisper-build /out/whisper/ /opt/whisper/
COPY models/ /opt/models/
COPY --from=model-assets /converted/ /opt/models/
COPY workbench/ /opt/workbench/
ENV PATH="/opt/graphc/bin:/opt/voice/bin:$PATH" \
    LD_LIBRARY_PATH="/opt/graphc/lib:/usr/local/nvidia/lib:/usr/local/nvidia/lib64:/usr/local/cuda/lib64" \
    PYTHONUNBUFFERED=1 PYTHONDONTWRITEBYTECODE=1
# GraphC starts the native worker with an empty environment. Its LLVM dependency
# must resolve through the standard loader path without LD_LIBRARY_PATH.
RUN ln -s /opt/graphc/lib/libLLVM.so.22.1 /usr/lib/aarch64-linux-gnu/libLLVM.so.22.1 \
    && env -i /usr/bin/ldd /opt/graphc/bin/graph-runner > /tmp/graphc-ldd \
    && ! grep -q 'not found' /tmp/graphc-ldd && rm /tmp/graphc-ldd \
    && graphc version && /usr/lib/llvm-22/bin/wasm-ld --version \
    && python -c 'from piper_tts import PiperVoice'
WORKDIR /opt/workbench
ENTRYPOINT ["/opt/voice/bin/python", "/opt/workbench/server.py"]
