"""Compile WiiCompiled's product for the PS5 from its CMake description, and report what does not compile.

    python3 -I scripts/ps5_product_build.py <cmake build dir> <work dir> <PS5_Vulkan checkout> <payload sdk root> [target]

The build dir is WiiCompiled's runtime configured for the product with ps5/cmake/ps5-as-linux.cmake and a file-API
codemodel query (scripts/synthetic_recompile.sh). Every source of the WiiCompiled executable and of every library
it links is compiled, unmodified, with the PS5 compiler and that source's own flags, defines and include folders,
except the parts the PS5 port replaces (REPLACED below). Writes <work>/product-report.json (per target: sources,
compiled, first errors) and prints the link inputs, one per line: objects, then the static libraries as archives in one group.
"""
import concurrent.futures
import json
import os
import subprocess
import sys

# Replaced on the PS5, so not compiled: their symbols become the list the replacements must provide.
REPLACED = {
    "SDL3-static": "SDL3 has no PS5 port; a PS5 shim of the SDL calls WiiCompiled and aurora make replaces it",
}


def load(reply, name):
    with open(os.path.join(reply, name), encoding="utf-8") as f:
        return json.load(f)


def first_error(text):
    for line in text.splitlines():
        if "error:" in line:
            return line.split("error:", 1)[1].strip()[:240]
    return (text.strip().splitlines() or ["unknown error"])[-1][:240]


def main(build, work, pv, sdk_root, target="WiiCompiled"):
    reply = os.path.join(build, ".cmake", "api", "v1", "reply")
    index = load(reply, sorted(n for n in os.listdir(reply) if n.startswith("index-"))[-1])
    codemodel = load(reply, index["reply"]["codemodel-v2"]["jsonFile"])
    targets = {t["id"]: load(reply, t["jsonFile"]) for t in codemodel["configurations"][0]["targets"]}
    by_name = {t["name"]: t for t in targets.values()}
    source_root, build_root = codemodel["paths"]["source"], codemodel["paths"]["build"]

    order, stack = [], [by_name[target]["id"]]
    while stack:
        t = targets.get(stack.pop())
        if t is None or t["name"] in order:
            continue
        order.append(t["name"])
        stack += [d["id"] for d in t.get("dependencies", [])]

    # A dependency is not always part of the program: Retro Rewind waits for WiiCompiled's precompiled header, which would bring the
    # base game's own versions of 1,600 functions. An object library belongs when its objects are among the target's sources.
    inside = {part[:-4] for s in by_name[target]["sources"] for part in s["path"].split("/") if part.endswith(".dir")}
    order = [n for n in order if n == target or by_name[n]["type"] not in ("OBJECT_LIBRARY", "EXECUTABLE")
             or (by_name[n]["type"] == "OBJECT_LIBRARY" and n in inside)]

    # Generator steps the product needs (libpng's pnglibconf.h, ...): CMake's own UTILITY targets, run by its ninja.
    utilities = [n for n in order if by_name[n]["type"] == "UTILITY"]
    if utilities:
        subprocess.run(["ninja", "-C", build] + utilities, check=True, capture_output=True)

    jobs = []
    for name in order:
        if name in REPLACED:
            continue
        t = by_name[name]
        for i, src in enumerate(t.get("sources", [])):
            if "compileGroupIndex" not in src:
                continue
            group = t["compileGroups"][src["compileGroupIndex"]]
            path = src["path"]
            if not os.path.isabs(path):
                base = build_root if src.get("isGenerated") else source_root
                path = os.path.join(base, path)
            flags = []
            for frag in group.get("compileCommandFragments", []):
                words = frag["fragment"].split()
                if "-emit-pch" in words:
                    # CMake's precompiled header. We compile without building it first, so the header it wraps
                    # is included as a plain header instead: the same code, only slower to compile.
                    if "-include" in words:
                        flags += ["-include", words[words.index("-include") + 2]]
                    continue
                skip = 0
                for k, w in enumerate(words):
                    if skip:
                        skip -= 1
                        continue
                    if w == "-Xclang" and k + 1 < len(words) and words[k + 1] == "-include-pch":
                        skip = 3  # -Xclang -include-pch -Xclang <file>.pch
                        continue
                    if w.startswith("--target=") or w.startswith("--sysroot") or w == "-Winvalid-pch":
                        continue
                    flags.append(w)
            jobs.append((name, i, group["language"], path, flags,
                         [d["define"] for d in group.get("defines", [])],
                         [inc["path"] for inc in group.get("includes", [])]))

    obj_dir = os.path.join(work, "product")
    os.makedirs(obj_dir, exist_ok=True)
    env = dict(os.environ, PS5_PAYLOAD_SDK=sdk_root, USE_CCACHE="1")
    clang = ["sh", os.path.join(pv, "tooling", "prospero-clang18")]

    def compile_one(job):
        name, i, lang, path, flags, defines, includes = job
        obj = os.path.join(obj_dir, f"{name}.{i}.{os.path.basename(path)}.o")
        base = ["-ffunction-sections", "-fdata-sections", "-w"]
        if lang == "CXX":
            # -fexperimental-library: aurora uses std::jthread and std::stop_token, which LLVM 18's libc++ (the
            # PS5 SDK's) still keeps behind its experimental switch; both are header-only there.
            base += ["-fexceptions", "-frtti", "-fexperimental-library"]
        if lang == "ASM":
            base = []
        cmd = clang + base + flags + [f"-D{d}" for d in defines] + [f"-I{p}" for p in includes] + ["-c", path, "-o", obj]
        r = subprocess.run(cmd, env=env, capture_output=True, text=True)
        return job, obj, (None if r.returncode == 0 else first_error(r.stderr))

    report = {n: {"sources": 0, "compiled": 0, "errors": []} for n in order
              if n not in REPLACED and by_name[n]["type"] != "UTILITY"}
    per_target = {n: [] for n in report}
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        for job, obj, error in pool.map(compile_one, jobs):
            entry = report[job[0]]
            entry["sources"] += 1
            if error is None:
                entry["compiled"] += 1
                per_target[job[0]].append(obj)
            elif len(entry["errors"]) < 5:
                entry["errors"].append(f"{os.path.basename(job[3])}: {error}")

    # Link inputs as CMake links them: the executable's and object libraries' objects directly, each static library
    # as an archive (so only what is used is pulled in), the archives in one group.
    objects, archives = [], []
    for name in order:
        if name not in per_target or not per_target[name]:
            continue
        if by_name[name]["type"] == "STATIC_LIBRARY":
            archive = os.path.join(obj_dir, f"lib{name}.a")
            if os.path.exists(archive):
                os.remove(archive)
            subprocess.run(["llvm-ar-18", "rcs", archive] + sorted(per_target[name]), check=True)
            archives.append(archive)
        else:
            objects += sorted(per_target[name])
    link_inputs = objects + (["--start-group"] + archives + ["--end-group"] if archives else [])
    report_out = {"replaced": REPLACED, "targets": report}
    with open(os.path.join(work, "product-report.json"), "w", encoding="utf-8") as f:
        json.dump(report_out, f, indent=1)

    total = sum(e["sources"] for e in report.values())
    done = sum(e["compiled"] for e in report.values())
    print(f"product for the PS5: {done} of {total} sources compiled in {len(report)} targets "
          f"({len(REPLACED)} replaced, not compiled)", file=sys.stderr)
    for name, e in sorted(report.items()):
        if e["compiled"] != e["sources"]:
            print(f"  {name}: {e['compiled']} of {e['sources']}; {e['errors'][0]}", file=sys.stderr)
    print("\n".join(link_inputs))
    return 0


if __name__ == "__main__":
    if len(sys.argv) not in (5, 6):
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    sys.exit(main(*sys.argv[1:]))
