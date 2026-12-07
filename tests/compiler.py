#!/usr/bin/env python3
"""Exercise the out-of-tree LLVM pass plugin and runtime at O0, O2, and LTO."""

import argparse
import os
from pathlib import Path
import platform
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def run(args, env=None):
    subprocess.run([str(arg) for arg in args], check=True, cwd=ROOT, env=env)


def run_pipe(producer, consumer):
    p1 = subprocess.Popen([str(arg) for arg in producer], stdout=subprocess.PIPE, cwd=ROOT)
    try:
        p2 = subprocess.run([str(arg) for arg in consumer], stdin=p1.stdout, check=True, cwd=ROOT)
    finally:
        p1.stdout.close()
        rc = p1.wait()
    if rc != 0:
        raise subprocess.CalledProcessError(rc, producer)
    return p2


def default_clang():
    local = ROOT / "build/llvm/bin/clang++"
    if local.is_file():
        return local
    found = shutil.which("clang++")
    return Path(found) if found else local


def find_tool(tools_dir, name):
    candidate = tools_dir / name
    if candidate.is_file():
        return candidate
    found = shutil.which(name)
    return Path(found) if found else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clang", type=Path, default=default_clang())
    parser.add_argument("--plugin", type=Path,
                        default=ROOT / "build/plugin/DynamicControlPlugin.so")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--lto", choices=("full", "thin"))
    args = parser.parse_args()
    if not args.clang.is_file():
        parser.error(f"clang++ not found at {args.clang}; install clang or pass --clang")
    if not args.plugin.is_file():
        parser.error(f"pass plugin not found at {args.plugin}; run make plugin first")

    plugin = args.plugin.resolve()
    output = ROOT / "build/tests"
    output.mkdir(parents=True, exist_ok=True)
    target_flags = []
    if platform.system() == "Darwin":
        sdk = subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
        target_flags = ["-isysroot", sdk]

    tools = args.clang.resolve().parent
    lto_flags = [f"-flto={args.lto}"] if args.lto else []
    link_flags = []
    if args.lto:
        args.cxx = args.clang
        if platform.system() == "Darwin":
            link_flags = [f"-Wl,-lto_library,{tools.parent}/lib/libLTO.dylib"]
        else:
            lld = find_tool(tools, "ld.lld")
            link_flags = [f"-fuse-ld={lld}" if lld else "-fuse-ld=lld"]

    opt = find_tool(tools, "opt")
    filecheck = find_tool(tools, "FileCheck")
    if opt and filecheck:
        ir_test = ROOT / "tests/plugin.ll"
        run_pipe([opt, f"-load-pass-plugin={plugin}", "-passes=dynamic-control-plugin",
                  "-verify-each", "-S", ir_test], [filecheck, ir_test])
        run_pipe([opt, f"-load-pass-plugin={plugin}",
                  "-passes=dynamic-control-plugin,dynamic-control-plugin", "-verify-each", "-S", ir_test],
                 [filecheck, ir_test])
        run_pipe([opt, f"-load-pass-plugin={plugin}", "-passes=default<O2>",
                  "-verify-each", "-S", ir_test], [filecheck, ir_test, "--check-prefix=OPT"])
        run_pipe([opt, "-passes=default<O2>", "-S", ir_test],
                 [filecheck, ir_test, "--check-prefix=OFF"])

    enable_all_flags = [f"-fpass-plugin={plugin}"]
    min_insts_env = {**os.environ, "DC_MIN_INSTS": "1"}
    for level in (0, 2):
        for enabled in (False, True):
            label = f"O{level}-{'on' if enabled else 'off'}"
            if args.lto:
                label += f"-{args.lto}"
            objects = []
            for source in ("targets", "targets_extra"):
                obj = output / f"{source}-{label}.o"
                flags = enable_all_flags if enabled else []
                run([args.clang, *target_flags, *lto_flags, "-std=c++17", f"-O{level}",
                     "-fno-exceptions", *flags, "-c", ROOT / f"tests/{source}.cc", "-o", obj],
                    env=min_insts_env if enabled else None)
                objects.append(obj)
            exe = output / f"smoke-{label}"
            run([args.cxx, *target_flags, *lto_flags, *link_flags,
                 "-std=c++17", "-O2", "-pthread", "-Iruntime",
                 ROOT / "runtime/dynamic_control.cc", ROOT / "tests/smoke.cc",
                 *objects, "-o", exe])
            run([exe] + ([] if enabled else ["--expect-unprepared"]))

    # Verify default threshold (10) at O2 without overriding DC_MIN_INSTS.
    default_env = {k: v for k, v in os.environ.items() if k != "DC_MIN_INSTS"}
    default_objects = []
    for source in ("targets", "targets_extra"):
        obj = output / f"{source}-O2-default.o"
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2", "-fno-exceptions",
             f"-fpass-plugin={plugin}", "-c", ROOT / f"tests/{source}.cc", "-o", obj],
            env=default_env)
        default_objects.append(obj)
    default_exe = output / "smoke-O2-default"
    run([args.cxx, *target_flags, *lto_flags, *link_flags,
         "-std=c++17", "-O2", "-pthread", "-Iruntime",
         ROOT / "runtime/dynamic_control.cc", ROOT / "tests/smoke.cc",
         *default_objects, "-o", default_exe])
    run([default_exe, "--expect-default-threshold"])

    for suffix, flags in (("ll", ["-S", "-emit-llvm"]), ("s", ["-S"])):
        run([args.clang, *target_flags, "-std=c++17", "-O2", "-fno-exceptions", *enable_all_flags,
             *flags, ROOT / "tests/targets.cc", "-o",
             output / f"targets-O2-on.{suffix}"], env=min_insts_env)

    # Verify multi-TU linkonce_odr / COMDAT deduplication across both link orders.
    comdat_h = output / "comdat_test.h"
    comdat_h.write_text(
        "#pragma once\n"
        "#include <cstdint>\n"
        "template <typename T> __attribute__((noinline)) T comdat_fn(T x) noexcept {\n"
        "  volatile T v = x; v = v * 3 + 7; v = v ^ (v >> 2); v = v * 5 + 11; return v;\n"
        "}\n"
        "uint64_t call_comdat_a(uint64_t x) noexcept;\n"
        "uint64_t call_comdat_b(uint64_t x) noexcept;\n"
    )
    comdat_a = output / "comdat_a.cc"
    comdat_a.write_text('#include "comdat_test.h"\nuint64_t call_comdat_a(uint64_t x) noexcept { return comdat_fn<uint64_t>(x + 1); }\n')
    comdat_b = output / "comdat_b.cc"
    comdat_b.write_text('#include "comdat_test.h"\nuint64_t call_comdat_b(uint64_t x) noexcept { return comdat_fn<uint64_t>(x + 2); }\n')
    comdat_main = output / "comdat_main.cc"
    comdat_main.write_text(
        '#include "comdat_test.h"\n'
        '#include "dynamic_control.h"\n'
        '#include <cstdlib>\n'
        '#include <cstring>\n'
        'static int g_acq = 0, g_rel = 0;\n'
        'static void acq(void *) noexcept { ++g_acq; }\n'
        'static void rel(void *) noexcept { ++g_rel; }\n'
        'int main() {\n'
        '  struct State { int count = 0; const char *name = nullptr; } st;\n'
        '  dc_for_each([](const DcFunction *f, void *ctx) noexcept {\n'
        '    auto *s = static_cast<State *>(ctx);\n'
        '    if (std::strstr(f->name, "comdat_fn")) { s->count++; s->name = f->name; }\n'
        '    return true;\n'
        '  }, &st);\n'
        '  if (st.count != 1 || !st.name) std::abort();\n'
        '  const DcFunction *fn = dc_find(st.name);\n'
        '  if (!fn) std::abort();\n'
        '  dc_enable(fn, DcHooks{acq, rel, nullptr});\n'
        '  volatile uint64_t r1 = call_comdat_a(10);\n'
        '  volatile uint64_t r2 = call_comdat_b(20);\n'
        '  (void)r1; (void)r2;\n'
        '  if (g_acq != 2 || g_rel != 2) std::abort();\n'
        '  return 0;\n'
        '}\n'
    )
    obj_a = output / "comdat_a.o"
    obj_b = output / "comdat_b.o"
    for src, obj in ((comdat_a, obj_a), (comdat_b, obj_b)):
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2", "-fno-exceptions",
             *enable_all_flags, f"-I{output}", "-c", src, "-o", obj], env=min_insts_env)
    for label, pair in (("ab", (obj_a, obj_b)), ("ba", (obj_b, obj_a))):
        cexe = output / f"comdat-{label}"
        run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17", "-O2", "-pthread",
             "-Iruntime", f"-I{output}", ROOT / "runtime/dynamic_control.cc", comdat_main,
             pair[0], pair[1], "-o", cexe])
        run([cexe])

    print("plugin: generalized checks passed")


if __name__ == "__main__":
    main()
