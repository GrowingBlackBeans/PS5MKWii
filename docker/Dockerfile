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

# ccache and the boilerplate's dependency cache live in the named volume mounted at /cache.
ENV CCACHE_DIR=/cache/ccache \
    DOTNET_CLI_TELEMETRY_OPTOUT=1 \
    DOTNET_NOLOGO=1

WORKDIR /src
