# Sourced by the aurora scripts (inside the container). Fetches aurora's third-party sources at the versions and
# SHA-256 hashes WiiCompiled 0.9.14 (d65246d) pins in Launcher/Prepare-Dependencies.ps1, into $deps/<name>/.
deps=/cache/deps/aurora-host
mkdir -p "$deps"

fetch() { # name url sha256 -> $deps/<name>/ (extracted, top folder stripped)
    local name=$1 url=$2 sum=$3 archive=$deps/$1.archive
    [[ -f $deps/$name/.ok ]] && return 0
    curl -fsSL "$url" -o "$archive"
    echo "$sum  $archive" | sha256sum --check --quiet
    rm -rf "${deps:?}/$name"; mkdir -p "$deps/$name"
    case $url in
        *.zip) local t; t=$(mktemp -d); unzip -q "$archive" -d "$t"; mv "$t"/*/* "$deps/$name/"; rm -rf "$t" ;;
        *) tar -xzf "$archive" -C "$deps/$name" --strip-components=1 ;;
    esac
    touch "$deps/$name/.ok"
}

fetch_shader_deps() { # what aurora's shader generator needs
    fetch abseil https://github.com/abseil/abseil-cpp/archive/refs/tags/20240722.0.tar.gz f50e5ac311a81382da7fa75b97310e4b9006474f9560ac46f54a9967f07d4ae3
    fetch fmt https://github.com/fmtlib/fmt/archive/refs/tags/12.1.0.tar.gz ea7de4299689e12b6dddd392f9896f08fb0777ac7168897a244a6d6085043fea
    fetch xxhash https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.4.tar.gz 5738270935e7c3d38a79b3adf7c9692566ce7895a25f67de43ad52ab504acd32
    fetch tracy https://github.com/wolfpld/tracy/archive/refs/tags/v0.14.1.zip 908f3a2917fa86a247abfcf85dcf04bad1db6986a4d40f94b70512f3e9e98d5b
}

fetch_renderer_deps() { # the rest of what aurora's renderer sources include (headers only are used)
    fetch_shader_deps
    fetch sdl3 https://github.com/libsdl-org/SDL/releases/download/release-3.4.10/SDL3-3.4.10.tar.gz 12b34280415ec8418c864408b93d008a20a6530687ee613d60bfbd20411f2785
    fetch imgui https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b-docking.tar.gz 466fdef9b18de15f0bb6e288e3d00ffa3d82200ec458ce5e4f724a161d9528a5
    fetch libpng https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.58.tar.gz a9d4df463d36a6e5f9c29bd6f4967312d17e996c1854f3511f833924eb1993cf
    fetch sqlite https://sqlite.org/2026/sqlite-amalgamation-3510300.zip acb1e6f5d832484bf6d32b681e858c38add8b2acdfd42ac5df24b8afb46552b4
    fetch zstd https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
    # libpng ships its configuration header as a template
    [[ -f $deps/libpng/pnglibconf.h ]] || cp "$deps/libpng/scripts/pnglibconf.h.prebuilt" "$deps/libpng/pnglibconf.h"
}

dawn_headers() { # Dawn's generated C++ WebGPU header, from the same Dawn commit as Tint -> sets webgpu_flags
    # Dawn only adds its header generator when a backend is enabled, so this tree enables the do-nothing "null"
    # backend and builds just the headers.
    local headers_build=/cache/build/dawn-headers
    if [[ ! -f $headers_build/build.ninja ]]; then
        cmake -S /cache/deps/dawn -B "$headers_build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DDAWN_FETCH_DEPENDENCIES=OFF \
            -DDAWN_ENABLE_NULL=ON -DDAWN_ENABLE_VULKAN=OFF -DDAWN_ENABLE_DESKTOP_GL=OFF -DDAWN_ENABLE_OPENGLES=OFF \
            -DDAWN_USE_GLFW=OFF -DDAWN_USE_X11=OFF -DDAWN_USE_WAYLAND=OFF -DDAWN_BUILD_SAMPLES=OFF -DDAWN_BUILD_TESTS=OFF \
            -DTINT_BUILD_TESTS=OFF -DTINT_BUILD_CMD_TOOLS=OFF > "$headers_build.configure.log" 2>&1 ||
            { tail -30 "$headers_build.configure.log" >&2; return 1; }
    fi
    ninja -C "$headers_build" gen/include/dawn/webgpu.h dawncpp_headers webgpu_headers_gen > /dev/null
    # include/webgpu/webgpu_cpp.h (source) includes the generated gen/include/dawn/webgpu_cpp.h
    [[ -f $headers_build/gen/include/dawn/webgpu_cpp.h ]] || { echo "webgpu_cpp.h was not generated" >&2; return 1; }
    webgpu_flags=(-I /cache/deps/dawn/include -I "$headers_build/gen/include")
}
