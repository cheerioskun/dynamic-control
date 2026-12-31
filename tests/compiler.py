#!/usr/bin/env python3
"""Exercise the out-of-tree LLVM pass plugin and C runtime at O0, O2, and LTO."""

import argparse
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "tests/fixtures"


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


def verify_macho_asm(asm_path):
    text = asm_path.read_text()
    expected_enabled = (
        "controlled",
        "notify",
        "recursive",
        "disable_self",
        "sum10",
        "floating",
        "sum_struct128",
    )
    if "__TEXT,__shunt_guard,regular,pure_instructions" not in text:
        raise AssertionError(f"Missing Mach-O cold guard section in {asm_path}")
    for name in expected_enabled:
        zerofill_dir = rf"\.zerofill __DATA,__shunt_enabled,_{name}\.enabled,1,0"
        section_dir = rf"\.section\s+__DATA,__shunt_enabled,zerofill\s+_{name}\.enabled:"
        if not (re.search(zerofill_dir, text) or re.search(section_dir, text)):
            raise AssertionError(f"Missing packed zerofill flag for {name} in {asm_path}")
    if re.search(r"__DATA,__bss,.*\.enabled\b", text):
        raise AssertionError(f"Found unpacked .enabled flag in __DATA,__bss in {asm_path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clang", type=Path, default=default_clang())
    parser.add_argument("--plugin", type=Path,
                        default=ROOT / "build/plugin/ShuntPlugin.so")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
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
    clang_c = find_tool(tools, "clang")
    if not clang_c:
        parser.error(f"clang not found alongside {args.clang} or on PATH")

    lto_flags = [f"-flto={args.lto}"] if args.lto else []
    link_flags = []
    if args.lto:
        args.cxx = args.clang
        args.cc = clang_c
        if platform.system() == "Darwin":
            link_flags = [f"-Wl,-lto_library,{tools.parent}/lib/libLTO.dylib"]
        else:
            lld = find_tool(tools, "ld.lld")
            link_flags = [f"-fuse-ld={lld}" if lld else "-fuse-ld=lld"]

    opt = find_tool(tools, "opt")
    filecheck = find_tool(tools, "FileCheck")
    if opt and filecheck:
        ir_test = ROOT / "tests/plugin.ll"
        run_pipe([opt, f"-load-pass-plugin={plugin}", "-passes=shunt-plugin",
                  "-verify-each", "-S", ir_test], [filecheck, ir_test])
        run_pipe([opt, f"-load-pass-plugin={plugin}",
                  "-passes=shunt-plugin,shunt-plugin", "-verify-each", "-S", ir_test],
                 [filecheck, ir_test])
        run_pipe([opt, f"-load-pass-plugin={plugin}", "-passes=default<O2>",
                  "-verify-each", "-S", ir_test], [filecheck, ir_test, "--check-prefix=OPT"])
        run_pipe([opt, "-passes=default<O2>", "-S", ir_test],
                 [filecheck, ir_test, "--check-prefix=OFF"])
        run_pipe([opt, f"-load-pass-plugin={plugin}",
                  "-mtriple=x86_64-unknown-linux-gnu", "-passes=shunt-plugin",
                  "-verify-each", "-S", ir_test],
                 [filecheck, ir_test, "--check-prefixes=CHECK,ELF"])
        run_pipe([opt, f"-load-pass-plugin={plugin}",
                  "-mtriple=arm64-apple-darwin", "-passes=shunt-plugin",
                  "-verify-each", "-S", ir_test],
                 [filecheck, ir_test, "--check-prefixes=CHECK,MACHO"])

    # Compile runtime/shunt.c once as C11 (with -fexceptions for C++ unwinding
    # through __shunt_fn_enter) and link the object into every test executable.
    shunt_obj = output / "shunt.o"
    run([clang_c, *target_flags, *lto_flags, "-std=c11", "-O2", "-fexceptions",
         "-Iruntime", "-c", ROOT / "runtime/shunt.c", "-o", shunt_obj])

    enable_all_flags = [f"-fpass-plugin={plugin}"]
    min_insts_env = {**os.environ, "SHUNT_MIN_INSTS": "1"}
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
                 shunt_obj, ROOT / "tests/smoke.cc",
                 *objects, "-o", exe])
            run([exe] + ([] if enabled else ["--expect-unprepared"]))

    # Verify default threshold (10) at O2 without overriding SHUNT_MIN_INSTS.
    default_env = {k: v for k, v in os.environ.items() if k != "SHUNT_MIN_INSTS"}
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
         shunt_obj, ROOT / "tests/smoke.cc",
         *default_objects, "-o", default_exe])
    run([default_exe, "--expect-default-threshold"])

    for suffix, flags in (("ll", ["-S", "-emit-llvm"]), ("s", ["-S"])):
        run([args.clang, *target_flags, "-std=c++17", "-O2", "-fno-exceptions", *enable_all_flags,
             *flags, ROOT / "tests/targets.cc", "-o",
             output / f"targets-O2-on.{suffix}"], env=min_insts_env)
    if platform.system() == "Darwin":
        verify_macho_asm(output / "targets-O2-on.s")

    # Verify multi-TU linkonce_odr / COMDAT deduplication across both link orders.
    obj_a = output / "comdat_a.o"
    obj_b = output / "comdat_b.o"
    for src, obj in ((FIXTURES / "comdat_a.cc", obj_a), (FIXTURES / "comdat_b.cc", obj_b)):
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2", "-fno-exceptions",
             *enable_all_flags, f"-I{FIXTURES}", "-c", src, "-o", obj], env=min_insts_env)
    for label, pair in (("ab", (obj_a, obj_b)), ("ba", (obj_b, obj_a))):
        cexe = output / f"comdat-{label}"
        run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17", "-O2", "-pthread",
             "-Iruntime", f"-I{FIXTURES}", shunt_obj, FIXTURES / "comdat_main.cc",
             pair[0], pair[1], "-o", cexe])
        run([cexe])

    # Verify weak definition overridden by strong definition across both link orders.
    weak_obj = output / "weak_override_weak.o"
    strong_obj = output / "weak_override_strong.o"
    for src, obj in ((FIXTURES / "weak_override_weak.cc", weak_obj),
                     (FIXTURES / "weak_override_strong.cc", strong_obj)):
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2", "-fno-exceptions",
             *enable_all_flags, "-c", src, "-o", obj], env=min_insts_env)
    for label, pair in (("ws", (weak_obj, strong_obj)), ("sw", (strong_obj, weak_obj))):
        wexe = output / f"weak-override-{label}"
        run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17", "-O2", "-pthread",
             "-Iruntime", shunt_obj, FIXTURES / "weak_override_main.cc",
             pair[0], pair[1], "-o", wexe])
        run([wexe])

    # Verify pure-C compile and link (no C++ driver, no libstdc++/libc++).
    c_target_obj = output / "c_only_target.o"
    c_exe = output / "c_only_test"
    run([clang_c, *target_flags, *lto_flags, "-std=c11", "-O2", "-fno-exceptions",
         *enable_all_flags, "-c", FIXTURES / "c_only_target.c", "-o", c_target_obj],
        env=min_insts_env)
    run([args.cc, *target_flags, *lto_flags, *link_flags, "-std=c11", "-O2", "-pthread",
         "-Iruntime", shunt_obj, FIXTURES / "c_only_main.c", c_target_obj, "-o", c_exe])
    run([c_exe])

    # Verify computed-goto (blockaddress) functions are skipped safely and
    # -fno-omit-frame-pointer / uwtable unwinding stays intact inside hooks.
    safety_obj = output / "safety.o"
    safety_exe = output / "safety_test"
    run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
         "-fno-exceptions", "-fno-omit-frame-pointer", *enable_all_flags,
         "-Iruntime", "-c", FIXTURES / "safety.cc", "-o", safety_obj], env=min_insts_env)
    run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17", "-O2",
         "-fno-omit-frame-pointer", "-pthread", "-Iruntime",
         shunt_obj, safety_obj, "-o", safety_exe])
    run([safety_exe])

    # Verify C++ exception handling (invoke + cleanup landingpad).
    for level in (0, 2):
        eh_obj = output / f"eh_targets-O{level}.o"
        eh_exe = output / f"eh_test-O{level}"
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", f"-O{level}",
             *enable_all_flags, "-c", FIXTURES / "eh_targets.cc", "-o", eh_obj],
            env=min_insts_env)
        run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17",
             "-O2", "-pthread", "-Iruntime", shunt_obj,
             FIXTURES / "eh_main.cc", eh_obj, "-o", eh_exe])
        run([eh_exe])

    # On Linux LTO with lld, verify PostLink plugin loading (-Wl,--load-pass-plugin).
    if args.lto and platform.system() == "Linux":
        rt_obj = output / "shunt-nolto.o"
        run([clang_c, *target_flags, "-std=c11", "-O2", "-fexceptions", "-Iruntime",
             "-c", ROOT / "runtime/shunt.c", "-o", rt_obj])
        pl_h_obj = output / f"postlink_helper-{args.lto}.o"
        pl_m_obj = output / f"postlink_main-{args.lto}.o"
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
             "-fno-exceptions", "-c", FIXTURES / "postlink_helper.cc", "-o", pl_h_obj])
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
             "-fno-exceptions", "-Iruntime", "-c", FIXTURES / "postlink_main.cc", "-o", pl_m_obj])
        post_exe = output / f"postlink-{args.lto}"
        run([args.cxx, *target_flags, *lto_flags, *link_flags,
             f"-Wl,--load-pass-plugin={plugin}",
             "-pthread", rt_obj, pl_m_obj, pl_h_obj, "-o", post_exe],
            env=min_insts_env)
        run([post_exe])

    # Verify zero-TLS multi-function latency profiler using per-invocation tokens.
    lat_obj = output / "latency_targets.o"
    lat_exe = output / "latency_test"
    run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
         *enable_all_flags, "-c", FIXTURES / "latency_targets.cc", "-o", lat_obj],
        env=min_insts_env)
    run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17", "-O2",
         "-pthread", "-Iruntime", shunt_obj,
         FIXTURES / "latency_main.cc", lat_obj, "-o", lat_exe])
    run([lat_exe])

    print("plugin: generalized checks passed")


if __name__ == "__main__":
    main()
