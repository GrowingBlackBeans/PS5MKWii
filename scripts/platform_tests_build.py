"""Compile WiiCompiled's platform tests for the PS5 and isolate each one, for one app (spikes/platform-tests).

    python3 -I scripts/platform_tests_build.py <plan.json> <work dir> <PS5_Vulkan checkout> <payload sdk root>
    python3 -I scripts/platform_tests_build.py <plan.json> <work dir> host -     (build machine, to check the harness)

Called by spikes/platform-tests/prebuild.sh inside scripts/build_full.sh. For each test program in the plan
(scripts/platform_tests_plan.py):
  1 compiles its sources, unmodified, with the PS5 compiler and upstream's own per-source flags, defines and
    include folders;
  2 links them into one relocatable object (lld -r) and gives every symbol it defines, main() included,
    a per-test suffix (main.ptest<n>). Each
    test then keeps its own copy of everything, inline functions included: two tests build the same header-only code with
    different CPU settings (x86-64-v2 and v3), and merging the copies would make one test check the other's code.
A source that does not compile marks its test COMPILE FAIL, with the first error, and the rest go on: what fails
to compile is the list of porting gaps. Writes <work>/gen/platform_tests.h (the runner's table) and prints the
object files to link, one per line.
"""
import json
import os
import re
import subprocess
import sys


def first_error(text):
    for line in text.splitlines():
        if "error:" in line:
            return line.split("error:", 1)[1].strip()[:200]
    return (text.strip().splitlines() or ["unknown error"])[-1][:200]


def c_string(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main(plan_path, work, pv, sdk_root):
    with open(plan_path, encoding="utf-8") as f:
        plan = json.load(f)
    obj_dir = os.path.join(work, "ptests")
    os.makedirs(obj_dir, exist_ok=True)
    env = dict(os.environ, PS5_PAYLOAD_SDK=sdk_root, USE_CCACHE="1")
    clang = ["sh", os.path.join(pv, "tooling", "prospero-clang18")]
    if pv == "host":  # the same harness built for the build machine, to check it there first
        clang = ["clang"]
    # Plain lld for the partial link: the SDK's prospero-lld wrapper adds the PS5 linker script even with -r, and
    # that script merges every code section (duplicate-code groups too) into one .text.
    lld = "ld.lld-18"

    entries, decls, link = [], [], []
    for n, test in enumerate(plan):
        objects, error = [], None
        for i, src in enumerate(test["sources"]):
            obj = os.path.join(obj_dir, f"{n}_{i}_{os.path.basename(src['path'])}.o")
            base = ["-ffunction-sections", "-fdata-sections", "-w"]
            if src["language"] == "CXX":
                base += ["-fexceptions", "-frtti"]
            cmd = clang + base + src["flags"] + [f"-D{d}" for d in src["defines"]] + \
                [f"-I{p}" for p in src["includes"]] + ["-c", src["path"], "-o", obj]
            result = subprocess.run(cmd, env=env, capture_output=True, text=True)
            if result.returncode != 0:
                error = f"{os.path.basename(src['path'])}: {first_error(result.stderr)}"
                break
            objects.append(obj)

        symbol = None
        if error is None:
            joined = os.path.join(obj_dir, f"test_{n}.o")
            result = subprocess.run([lld, "-r", "-o", joined] + objects, capture_output=True, text=True)
            if result.returncode != 0:
                error = f"partial link: {first_error(result.stderr)}"
            else:
                nm = subprocess.run(["llvm-nm-18", "--defined-only", "--extern-only", "--just-symbol-name", joined],
                                    capture_output=True, text=True, check=True).stdout.split()
                # main() itself is compiled unchanged: renaming it in the source (-Dmain=...) would lose C++'s
                # implicit `return 0` at its end, which upstream's tests rely on, and at -O3 a function that
                # falls off its end can hang. The symbol is renamed in the object instead, below.
                found = [s for s in nm if s == "main"]
                if len(found) != 1:
                    error = f"main() not found ({len(found)} candidates)"
                else:
                    # Every symbol the test defines gets a per-test suffix, references to it inside the test
                    # follow, and so do the duplicate-code groups keyed on those names. Nothing can then
                    # merge with another test's copy, and what the test needs from libc and libc++ stays
                    # undefined, for the final link to resolve.
                    suffix = f".ptest{n}"
                    names = os.path.join(obj_dir, f"test_{n}.names")
                    with open(names, "w", encoding="utf-8") as f:
                        f.writelines(f"{s} {s}{suffix}\n" for s in sorted(set(nm)))
                    isolated = os.path.join(obj_dir, f"test_{n}_isolated.o")
                    subprocess.run(["llvm-objcopy-18", f"--redefine-syms={names}", joined, isolated], check=True)
                    symbol = "main" + suffix
                    link.append(isolated)

        for run in test["runs"]:
            args = ", ".join(c_string(a) for a in run["args"][:3])
            fn = f"mkw_ptest_fn_{n}" if symbol else "nullptr"
            entries.append(f'    {{{c_string(run["name"])}, {fn}, {{{args}}}, {len(run["args"][:3])}, '
                           f'{c_string(error) if error else "nullptr"}, {n}}},')
        if symbol:
            decls.append(f'int mkw_ptest_fn_{n}(int, char **) __asm__({c_string(symbol)});')
        status = "ok" if symbol else f"COMPILE FAIL {error}"
        print(f"{test['name']}: {status}", file=sys.stderr)

    header = os.path.join(work, "gen", "platform_tests.h")
    os.makedirs(os.path.dirname(header), exist_ok=True)
    with open(header, "w", encoding="utf-8") as f:
        f.write("// Generated by scripts/platform_tests_build.py from WiiCompiled's platform-test plan.\n#pragma once\n")
        f.write("\n".join(decls) + "\n")
        f.write("struct PlatformTest\n{\n    const char *name;\n    int (*fn)(int, char **);\n"
                "    const char *args[3];\n    int arg_count;\n    const char *compile_error;\n"
                "    // Runs of one program share its global state, and some state is once per process (WiiCompiled maps\n"
                "    // guest memory once): a program runs at most once per process.\n"
                "    unsigned program;\n};\n")
        f.write("inline constexpr PlatformTest platform_tests[] = {\n" + "\n".join(entries) + "\n};\n")
    print(f"platform tests: {len(link)} of {len(plan)} programs built for the PS5, {len(entries)} runs", file=sys.stderr)
    print("\n".join(link))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 5:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    sys.exit(main(*sys.argv[1:]))
