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

    # Verify computed-goto (blockaddress) functions are skipped safely and
    # -fno-omit-frame-pointer / uwtable unwinding stays intact inside hooks.
    safety_cc = output / "safety_test.cc"
    safety_cc.write_text(
        '#include "dynamic_control.h"\n'
        '#include <cstdint>\n'
        '#include <cstdlib>\n'
        '#include <execinfo.h>\n'
        'static int g_bt = 0;\n'
        'static void hook_bt(void *) noexcept {\n'
        '  void *buf[16];\n'
        '  g_bt = backtrace(buf, 16);\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t cg_eval(const uint8_t *ops, int n) noexcept {\n'
        '  static const void *dispatch[] = { &&op_add, &&op_mul, &&op_done };\n'
        '  uint64_t acc = 1; int i = 0;\n'
        '  goto *dispatch[ops[i]];\n'
        'op_add: acc += (uint64_t)(i + 7); if (++i >= n) goto op_done; goto *dispatch[ops[i]];\n'
        'op_mul: acc = acc * 3 + 5; if (++i >= n) goto op_done; goto *dispatch[ops[i]];\n'
        'op_done: return acc;\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t leaf_fn(uint64_t x) noexcept {\n'
        '  volatile uint64_t v = x; v = v * 3 + 7; v ^= v >> 2; v = v * 5 + 11; return v;\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t mid_fn(uint64_t x) noexcept {\n'
        '  volatile uint64_t y = leaf_fn(x + 1); return y + 1;\n'
        '}\n'
        'int main() {\n'
        '  uint8_t prog[] = {0, 1, 0, 1, 2};\n'
        '  if (cg_eval(prog, 5) != 119) std::abort();\n'
        '  if (dc_find("cg_eval") != nullptr) std::abort();\n'
        '  const DcFunction *fn = dc_find("leaf_fn");\n'
        '  if (!fn) std::abort();\n'
        '  dc_enable(fn, DcHooks{hook_bt, nullptr, nullptr});\n'
        '  volatile uint64_t r = mid_fn(41); (void)r;\n'
        '  if (g_bt < 5) std::abort();\n'
        '  return 0;\n'
        '}\n'
    )
    safety_obj = output / "safety_test.o"
    safety_exe = output / "safety_test"
    run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
         "-fno-exceptions", "-fno-omit-frame-pointer", *enable_all_flags,
         "-Iruntime", "-c", safety_cc, "-o", safety_obj], env=min_insts_env)
    run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17", "-O2",
         "-fno-omit-frame-pointer", "-pthread", "-Iruntime",
         ROOT / "runtime/dynamic_control.cc", safety_obj, "-o", safety_exe])
    run([safety_exe])

    # Verify C++ exception handling (invoke + cleanup landingpad):
    # - body throws -> __dc_exit still runs (0 permit tears), RAII cleans up
    # - acquire throws (load shedding) -> body & __dc_exit skipped, outer
    #   guarded caller's landingpad still runs its __dc_exit cleanly
    # - disabled throwing function unwinds cleanly through musttail fast path
    eh_targets = output / "eh_targets.cc"
    eh_targets.write_text(
        '#include <cstdint>\n'
        '#include <stdexcept>\n'
        'struct ShedException { int code; };\n'
        'extern int g_raii_destroyed;\n'
        'extern int g_inner_body_runs;\n'
        'struct RaiiGuard {\n'
        '  ~RaiiGuard() { ++g_raii_destroyed; }\n'
        '};\n'
        'extern "C" __attribute__((noinline)) uint64_t eh_inner(uint64_t x, bool should_throw) {\n'
        '  RaiiGuard guard;\n'
        '  ++g_inner_body_runs;\n'
        '  volatile uint64_t v = x; v = v * 3 + 7; v ^= v >> 2; v = v * 5 + 11;\n'
        '  if (should_throw) throw std::runtime_error("body_boom");\n'
        '  return v;\n'
        '}\n'
        'extern "C" __attribute__((noinline)) void eh_void_throw(bool should_throw) {\n'
        '  RaiiGuard guard;\n'
        '  volatile int k = 1; k = k * 3 + 7; k ^= k >> 1; (void)k;\n'
        '  if (should_throw) throw std::runtime_error("void_boom");\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t eh_outer(uint64_t x, bool should_throw) {\n'
        '  RaiiGuard guard;\n'
        '  volatile uint64_t v = eh_inner(x + 1, should_throw);\n'
        '  return v + 1;\n'
        '}\n'
    )
    eh_main = output / "eh_main.cc"
    eh_main.write_text(
        '#include "dynamic_control.h"\n'
        '#include <cstdint>\n'
        '#include <cstdlib>\n'
        '#include <cstring>\n'
        '#include <stdexcept>\n'
        'struct ShedException { int code; };\n'
        'int g_raii_destroyed = 0;\n'
        'int g_inner_body_runs = 0;\n'
        'extern "C" uint64_t eh_inner(uint64_t x, bool should_throw);\n'
        'extern "C" void eh_void_throw(bool should_throw);\n'
        'extern "C" uint64_t eh_outer(uint64_t x, bool should_throw);\n'
        'struct HookCounters { int acq = 0; int rel = 0; bool shed = false; };\n'
        'static void hook_acq(void *ctx) {\n'
        '  auto *c = static_cast<HookCounters *>(ctx);\n'
        '  if (c->shed) throw ShedException{429};\n'
        '  ++c->acq;\n'
        '}\n'
        'static void hook_rel(void *ctx) noexcept {\n'
        '  ++static_cast<HookCounters *>(ctx)->rel;\n'
        '}\n'
        'static void check(bool ok) { if (!ok) std::abort(); }\n'
        'int main() {\n'
        '  const DcFunction *fn_inner = dc_find("eh_inner");\n'
        '  const DcFunction *fn_outer = dc_find("eh_outer");\n'
        '  const DcFunction *fn_void = dc_find("eh_void_throw");\n'
        '  check(fn_inner && fn_outer && fn_void);\n'
        '  check(dc_can_throw(fn_inner) && dc_can_throw(fn_outer) && dc_can_throw(fn_void));\n'
        '  // 1) Disabled throwing function unwinds cleanly via fast musttail.\n'
        '  bool caught = false;\n'
        '  try { eh_outer(10, true); } catch (const std::runtime_error &e) {\n'
        '    caught = std::strcmp(e.what(), "body_boom") == 0;\n'
        '  }\n'
        '  check(caught && g_raii_destroyed == 2 && g_inner_body_runs == 1);\n'
        '  // 2) Enabled outer + inner: normal return runs paired hooks.\n'
        '  HookCounters oc, ic, vc;\n'
        '  dc_enable(fn_outer, DcHooks{hook_acq, hook_rel, &oc});\n'
        '  dc_enable(fn_inner, DcHooks{hook_acq, hook_rel, &ic});\n'
        '  dc_enable(fn_void, DcHooks{hook_acq, hook_rel, &vc});\n'
        '  (void)eh_outer(10, false);\n'
        '  check(oc.acq == 1 && oc.rel == 1 && ic.acq == 1 && ic.rel == 1);\n'
        '  // 3) Enabled outer + inner: inner body throws -> both release via lpad.\n'
        '  caught = false;\n'
        '  try { eh_outer(10, true); } catch (const std::runtime_error &e) {\n'
        '    caught = std::strcmp(e.what(), "body_boom") == 0;\n'
        '  }\n'
        '  check(caught && oc.acq == 2 && oc.rel == 2 && ic.acq == 2 && ic.rel == 2);\n'
        '  // 4) Void throwing function releases via lpad.\n'
        '  caught = false;\n'
        '  try { eh_void_throw(true); } catch (const std::runtime_error &e) {\n'
        '    caught = std::strcmp(e.what(), "void_boom") == 0;\n'
        '  }\n'
        '  check(caught && vc.acq == 1 && vc.rel == 1);\n'
        '  // 5) inner acquire throws ShedException -> inner skips body & release,\n'
        '  //    outer landingpad still releases outer!\n'
        '  ic.shed = true;\n'
        '  int body_before = g_inner_body_runs;\n'
        '  int raii_before = g_raii_destroyed;\n'
        '  int shed_code = 0;\n'
        '  try { eh_outer(10, false); } catch (const ShedException &s) {\n'
        '    shed_code = s.code;\n'
        '  }\n'
        '  check(shed_code == 429);\n'
        '  check(g_inner_body_runs == body_before);\n'
        '  check(g_raii_destroyed == raii_before + 1); // outer RaiiGuard only\n'
        '  check(ic.acq == 2 && ic.rel == 2);          // inner neither acq nor rel\n'
        '  check(oc.acq == 3 && oc.rel == 3);          // outer released cleanly!\n'
        '  return 0;\n'
        '}\n'
    )
    for level in (0, 2):
        eh_obj = output / f"eh_targets-O{level}.o"
        eh_exe = output / f"eh_test-O{level}"
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", f"-O{level}",
             *enable_all_flags, "-c", eh_targets, "-o", eh_obj], env=min_insts_env)
        run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17",
             "-O2", "-pthread", "-Iruntime", ROOT / "runtime/dynamic_control.cc",
             eh_main, eh_obj, "-o", eh_exe])
        run([eh_exe])

    # On Linux LTO with lld, verify PostLink plugin loading (-Wl,--load-pass-plugin):
    # cross-TU helpers inline normally before instrumentation, and surviving
    # functions are registered and hookable at runtime (runtime stays non-LTO).
    if args.lto and platform.system() == "Linux":
        rt_obj = output / "dynamic_control-nolto.o"
        run([args.clang, *target_flags, "-std=c++17", "-O2", "-Iruntime",
             "-c", ROOT / "runtime/dynamic_control.cc", "-o", rt_obj])
        pl_helper = output / "postlink_helper.cc"
        pl_helper.write_text(
            "#include <cstdint>\n"
            "uint64_t inlineable_helper(uint64_t x) noexcept {\n"
            "  x ^= x >> 12; x ^= x << 25; x ^= x >> 27; return x * 0x9e3779b9ULL + 1;\n"
            "}\n"
            'extern "C" __attribute__((noinline)) uint64_t kept_target(uint64_t x) noexcept {\n'
            "  volatile uint64_t v = x; v = v * 3 + 7; v ^= v >> 2; v = v * 5 + 11; return v;\n"
            "}\n"
        )
        pl_main = output / "postlink_main.cc"
        pl_main.write_text(
            '#include "dynamic_control.h"\n'
            "#include <cstdint>\n"
            "#include <cstdlib>\n"
            "uint64_t inlineable_helper(uint64_t x) noexcept;\n"
            'extern "C" uint64_t kept_target(uint64_t x) noexcept;\n'
            "static int g_acq = 0, g_rel = 0;\n"
            "static void acq(void *) noexcept { ++g_acq; }\n"
            "static void rel(void *) noexcept { ++g_rel; }\n"
            "int main() {\n"
            "  const DcFunction *fn = dc_find(\"kept_target\");\n"
            "  if (!fn) std::abort();\n"
            "  dc_enable(fn, DcHooks{acq, rel, nullptr});\n"
            "  volatile uint64_t r = kept_target(inlineable_helper(42));\n"
            "  (void)r;\n"
            "  if (g_acq != 1 || g_rel != 1) std::abort();\n"
            "  return 0;\n"
            "}\n"
        )
        pl_h_obj = output / f"postlink_helper-{args.lto}.o"
        pl_m_obj = output / f"postlink_main-{args.lto}.o"
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
             "-fno-exceptions", "-c", pl_helper, "-o", pl_h_obj])
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
             "-fno-exceptions", "-Iruntime", "-c", pl_main, "-o", pl_m_obj])
        post_exe = output / f"postlink-{args.lto}"
        run([args.cxx, *target_flags, *lto_flags, *link_flags,
             f"-Wl,--load-pass-plugin={plugin}",
             "-pthread", rt_obj, pl_m_obj, pl_h_obj, "-o", post_exe],
            env=min_insts_env)
        run([post_exe])

    print("plugin: generalized checks passed")


if __name__ == "__main__":
    main()
