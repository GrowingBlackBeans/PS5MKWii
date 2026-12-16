"""Turn WiiCompiled's platform-test configuration into a build plan for one PS5 app.

    python3 -I scripts/platform_tests_plan.py <cmake build dir> <plan.json>

The build dir is WiiCompiled's runtime configured as x86_64 Linux with MKW_PLATFORM_TESTS_ONLY=ON and a CMake
file-API codemodel query (scripts/platform_tests.sh does this). Nothing is compiled there; CMake only describes
each test executable: its sources, those of the static libraries it links (mkw_platform, mkw_libco), and each
source's language, defines, include folders and compile flags, exactly as upstream's cmake/PlatformTests.cmake
sets them. ctest's own list (CTestTestfile.cmake) gives the arguments for each run (one test runs twice, with and without an argument).
"""
import json
import os
import re
import sys


def load(reply, name):
    with open(os.path.join(reply, name), encoding="utf-8") as f:
        return json.load(f)


def flags_of(group):
    out = []
    for frag in group.get("compileCommandFragments", []):
        for word in frag["fragment"].split():
            if word.startswith("--target=") or word.startswith("--sysroot"):
                continue  # the PS5 compiler brings its own target and sysroot
            out.append(word)
    return out


def main(build, plan_path):
    reply = os.path.join(build, ".cmake", "api", "v1", "reply")
    index = load(reply, sorted(n for n in os.listdir(reply) if n.startswith("index-"))[-1])
    codemodel = load(reply, index["reply"]["codemodel-v2"]["jsonFile"])
    config = codemodel["configurations"][0]
    targets = {t["id"]: load(reply, t["jsonFile"]) for t in config["targets"]}
    source_root = codemodel["paths"]["source"]

    def sources_of(target):
        out = []
        for src in target.get("sources", []):
            if "compileGroupIndex" not in src:
                continue  # headers
            group = target["compileGroups"][src["compileGroupIndex"]]
            path = src["path"] if os.path.isabs(src["path"]) else os.path.join(source_root, src["path"])
            out.append({
                "path": path,
                "language": group["language"],
                "defines": [d["define"] for d in group.get("defines", [])],
                "includes": [i["path"] for i in group.get("includes", [])],
                "flags": flags_of(group),
            })
        return out

    # ctest's lines, read from CTestTestfile.cmake: `ctest --show-only` leaves out the command of a program
    # that has not been built, and here none are.
    runs = {}
    with open(os.path.join(build, "CTestTestfile.cmake"), encoding="utf-8") as f:
        lines = [line for line in f if line.startswith("add_test(")]
    for line in lines:
        name = re.match(r"add_test\(\[=\[(.*?)\]=\]", line).group(1)
        command = re.findall(r'"((?:[^"\\]|\\.)*)"', line)
        if not command:
            continue
        exe = os.path.basename(command[0])
        if exe.startswith("cmake"):
            continue  # a CMake script check of upstream's sources, not a program; it runs on the build machine
        runs.setdefault(exe, []).append({"name": name, "args": command[1:]})

    plan = []
    for target in sorted(targets.values(), key=lambda t: t["name"]):
        if target["type"] != "EXECUTABLE":
            continue
        sources = sources_of(target)
        seen = set()
        stack = [d["id"] for d in target.get("dependencies", [])]
        while stack:  # static libraries this test links, and theirs
            dep = targets.get(stack.pop())
            if dep is None or dep["name"] in seen or dep["type"] != "STATIC_LIBRARY":
                continue
            seen.add(dep["name"])
            sources += sources_of(dep)
            stack += [d["id"] for d in dep.get("dependencies", [])]
        # Cross configurations register no ctest entry for some tests (upstream guards them with
        # CMAKE_CROSSCOMPILING); those run once with no arguments, as upstream runs them natively.
        plan.append({
            "name": target["name"],
            "sources": sources,
            "libraries": sorted(seen),
            "runs": runs.get(target["name"], [{"name": target["name"], "args": []}]),
        })
    with open(plan_path, "w", encoding="utf-8") as f:
        json.dump(plan, f, indent=1)
    total_runs = sum(len(t["runs"]) for t in plan)
    print(f"plan: {len(plan)} test programs, {total_runs} runs -> {plan_path}")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))
