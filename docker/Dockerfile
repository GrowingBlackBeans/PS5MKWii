# PS5MKWii build environment. Built from public packages only; the PS5 SDK itself is fetched (and SHA-256
# checked) by the pinned boilerplate at build time, into the cache volume.
# Runs natively on arm64 and x86_64 hosts: clang cross-compiles to the PS5 (x86_64-sie-ps5) from either.
FROM ubuntu@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl wget git make ninja-build ccache pkg-config file rsync \
        python3 python3-pip python3-venv tar unzip xz-utils zstd \
        clang-18 lld-18 llvm-18 clang-format-18 clang-tidy-18 \
        cmake libicu74 libssl3 \
    && rm -rf /var/lib/apt/lists/*

# .NET 8 SDK for WiiCompiled's translator: Microsoft's official archive, pinned by version and its published
# SHA-512 (release-metadata/8.0/releases.json). Ubuntu's dotnet-sdk-8.0 (8.0.1xx) has too old a C# compiler for
# the translator's Tomlyn source generator; upstream's CI takes the newest 8.0 SDK.
ARG TARGETARCH
RUN set -e; v=8.0.428; \
    case "${TARGETARCH:-$(dpkg --print-architecture)}" in \
        arm64) rid=linux-arm64; sum=bcc10091e404baaec01d538be8bd7125a33a8338594a6a795b1036128ace747a450d3f1482f16210b6a7ee937b911488676109156ec2c905ce31030badb1b0f2 ;; \
        amd64) rid=linux-x64; sum=33212bb99a2bf003973d41106c7e8fe94208a12958ff601d4a476be379403c85a7dc9183a6ec64dfb44ded7102965be09f35add1758e68e9251bae7891d7b7bf ;; \
        *) echo "unsupported architecture" >&2; exit 1 ;; \
    esac; \
    curl -fsSL "https://builds.dotnet.microsoft.com/dotnet/Sdk/$v/dotnet-sdk-$v-$rid.tar.gz" -o /tmp/dotnet.tar.gz; \
    echo "$sum  /tmp/dotnet.tar.gz" | sha512sum --check --quiet; \
    mkdir -p /usr/share/dotnet; tar -xzf /tmp/dotnet.tar.gz -C /usr/share/dotnet; rm /tmp/dotnet.tar.gz; \
    ln -sf /usr/share/dotnet/dotnet /usr/local/bin/dotnet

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

# clang's profiling runtime, for scripts/game_profile.sh.
RUN apt-get update && apt-get install -y --no-install-recommends libclang-rt-18-dev && rm -rf /var/lib/apt/lists/*
