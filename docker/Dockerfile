# PS5MKWii build environment. Built from public packages only; the PS5 SDK itself is fetched (and SHA-256
# checked) by the pinned boilerplate at build time, into the cache volume.
# Runs natively on arm64 and x86_64 hosts: clang cross-compiles to the PS5 (x86_64-sie-ps5) from either.
FROM ubuntu@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl wget git make ninja-build ccache pkg-config file rsync \
        python3 python3-pip python3-venv tar unzip xz-utils zstd \
        clang-18 lld-18 llvm-18 clang-format-18 clang-tidy-18 \
        cmake \
        dotnet-sdk-8.0 \
    && rm -rf /var/lib/apt/lists/*

# RADV (mihawk-99's PS5 Mesa): meson cross build, plus Mesa's host-side OpenCL C tools (mesa_clc, vtn_bindgen2),
# which need LLVM/Clang 18, libclc and the SPIR-V translator. Meson comes from pip: Mesa 26 needs a newer one than
# Ubuntu 24.04 ships.
RUN apt-get update && apt-get install -y --no-install-recommends \
        llvm-18-dev libclang-18-dev libclang-cpp18-dev libclc-18-dev libllvmspirvlib-18-dev llvm-spirv-18 \
        libpolly-18-dev spirv-tools glslang-tools bison flex python3-mako python3-yaml python3-ply python3-packaging \
        libzstd-dev zlib1g-dev libexpat1-dev libelf-dev \
    && rm -rf /var/lib/apt/lists/* \
    && pip3 install --break-system-packages --no-cache-dir meson==1.7.2 \
    && for t in clang clang++ ld.lld llvm-ar llvm-ranlib llvm-strip llvm-nm llvm-objcopy llvm-config clang-format clang-tidy; do \
           ln -sf /usr/bin/$t-18 /usr/local/bin/$t; done \
    && ln -sf /usr/bin/clang-18 /usr/local/bin/cc && ln -sf /usr/bin/clang++-18 /usr/local/bin/c++

# Host Vulkan for checking pipelines before the console: Mesa's software driver (lavapipe), the loader and Khronos
# validation layers.
RUN apt-get update && apt-get install -y --no-install-recommends \
        mesa-vulkan-drivers libvulkan-dev vulkan-validationlayers vulkan-tools \
    && rm -rf /var/lib/apt/lists/*

# ccache and the boilerplate's dependency cache live in the named volume mounted at /cache.
ENV CCACHE_DIR=/cache/ccache \
    DOTNET_CLI_TELEMETRY_OPTOUT=1 \
    DOTNET_NOLOGO=1

WORKDIR /src
