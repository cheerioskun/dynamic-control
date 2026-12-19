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
                        default=ROOT / "build/plugin/ShuntPlugin.so")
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
        run_pipe([opt, f"-load-pass-plugin={plugin}", "-passes=shunt-plugin",
                  "-verify-each", "-S", ir_test], [filecheck, ir_test])
        run_pipe([opt, f"-load-pass-plugin={plugin}",
                  "-passes=shunt-plugin,shunt-plugin", "-verify-each", "-S", ir_test],
                 [filecheck, ir_test])
        run_pipe([opt, f"-load-pass-plugin={plugin}", "-passes=default<O2>",
                  "-verify-each", "-S", ir_test], [filecheck, ir_test, "--check-prefix=OPT"])
        run_pipe([opt, "-passes=default<O2>", "-S", ir_test],
                 [filecheck, ir_test, "--check-prefix=OFF"])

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
                 ROOT / "runtime/shunt.cc", ROOT / "runtime/bootstrap.cc",
                 ROOT / "tests/smoke.cc", *objects, "-ldl", "-o", exe])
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
         ROOT / "runtime/shunt.cc", ROOT / "runtime/bootstrap.cc",
         ROOT / "tests/smoke.cc", *default_objects, "-ldl", "-o", default_exe])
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
        '#include "shunt.h"\n'
        '#include <cstdlib>\n'
        '#include <cstring>\n'
        'static int g_acq = 0, g_rel = 0;\n'
        'static uintptr_t acq(void *) noexcept { return static_cast<uintptr_t>(++g_acq); }\n'
        'static void rel(void *, uintptr_t) noexcept { ++g_rel; }\n'
        'int main() {\n'
        '  struct State { int count = 0; const char *name = nullptr; } st;\n'
        '  shunt_for_each([](const ShuntFn *f, void *ctx) noexcept {\n'
        '    auto *s = static_cast<State *>(ctx);\n'
        '    if (std::strstr(f->name, "comdat_fn")) { s->count++; s->name = f->name; }\n'
        '    return true;\n'
        '  }, &st);\n'
        '  if (st.count != 1 || !st.name) std::abort();\n'
        '  const ShuntFn *fn = shunt_find(st.name);\n'
        '  if (!fn) std::abort();\n'
        '  static const ShuntHooks hooks{acq, rel, nullptr};\n'
        '  shunt_enable(fn, &hooks);\n'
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
             "-Iruntime", f"-I{output}", ROOT / "runtime/shunt.cc",
             ROOT / "runtime/bootstrap.cc", comdat_main,
             pair[0], pair[1], "-ldl", "-o", cexe])
        run([cexe])

    # Verify computed-goto (blockaddress) functions are skipped safely and
    # -fno-omit-frame-pointer / uwtable unwinding stays intact inside hooks.
    safety_cc = output / "safety_test.cc"
    safety_cc.write_text(
        '#include "shunt.h"\n'
        '#include <cstdint>\n'
        '#include <cstdlib>\n'
        '#include <execinfo.h>\n'
        'static int g_bt = 0;\n'
        'static uintptr_t hook_bt(void *) noexcept {\n'
        '  void *buf[16];\n'
        '  g_bt = backtrace(buf, 16);\n'
        '  return 0;\n'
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
        '  if (shunt_find("cg_eval") != nullptr) std::abort();\n'
        '  const ShuntFn *fn = shunt_find("leaf_fn");\n'
        '  if (!fn) std::abort();\n'
        '  static const ShuntHooks hooks{hook_bt, nullptr, nullptr};\n'
        '  shunt_enable(fn, &hooks);\n'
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
         ROOT / "runtime/shunt.cc", ROOT / "runtime/bootstrap.cc",
         safety_obj, "-ldl", "-o", safety_exe])
    run([safety_exe])

    # Verify C++ exception handling (invoke + cleanup landingpad):
    # - body throws -> __shunt_fn_leave still runs (0 permit tears), RAII cleans up
    # - acquire throws (load shedding) -> body & __shunt_fn_leave skipped, outer
    #   guarded caller's landingpad still runs its __shunt_fn_leave cleanly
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
        '#include "shunt.h"\n'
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
        'struct HookCounters {\n'
        '  uint64_t tag = 0;\n'
        '  int acq = 0;\n'
        '  int rel = 0;\n'
        '  uint64_t acq_sum = 0;\n'
        '  uint64_t rel_sum = 0;\n'
        '  int bad_tokens = 0;\n'
        '  bool shed = false;\n'
        '};\n'
        'static uintptr_t hook_acq(void *ctx) {\n'
        '  auto *c = static_cast<HookCounters *>(ctx);\n'
        '  if (c->shed) throw ShedException{429};\n'
        '  uintptr_t tok = static_cast<uintptr_t>(c->tag | static_cast<uint64_t>(++c->acq));\n'
        '  c->acq_sum += tok;\n'
        '  return tok;\n'
        '}\n'
        'static void hook_rel(void *ctx, uintptr_t tok) noexcept {\n'
        '  auto *c = static_cast<HookCounters *>(ctx);\n'
        '  if ((tok & 0xffff000000000000ULL) != c->tag) ++c->bad_tokens;\n'
        '  c->rel_sum += tok;\n'
        '  ++c->rel;\n'
        '}\n'
        'static void check(bool ok) { if (!ok) std::abort(); }\n'
        'int main() {\n'
        '  const ShuntFn *fn_inner = shunt_find("eh_inner");\n'
        '  const ShuntFn *fn_outer = shunt_find("eh_outer");\n'
        '  const ShuntFn *fn_void = shunt_find("eh_void_throw");\n'
        '  check(fn_inner && fn_outer && fn_void);\n'
        '  check(shunt_can_throw(fn_inner) && shunt_can_throw(fn_outer) && shunt_can_throw(fn_void));\n'
        '  // 1) Disabled throwing function unwinds cleanly via fast musttail.\n'
        '  bool caught = false;\n'
        '  try { eh_outer(10, true); } catch (const std::runtime_error &e) {\n'
        '    caught = std::strcmp(e.what(), "body_boom") == 0;\n'
        '  }\n'
        '  check(caught && g_raii_destroyed == 2 && g_inner_body_runs == 1);\n'
        '  // 2) Enabled outer + inner: normal return runs paired hooks.\n'
        '  HookCounters oc{0x1111000000000000ULL}, ic{0x2222000000000000ULL}, vc{0x3333000000000000ULL};\n'
        '  const ShuntHooks hooks_outer{hook_acq, hook_rel, &oc};\n'
        '  const ShuntHooks hooks_inner{hook_acq, hook_rel, &ic};\n'
        '  const ShuntHooks hooks_void{hook_acq, hook_rel, &vc};\n'
        '  shunt_enable(fn_outer, &hooks_outer);\n'
        '  shunt_enable(fn_inner, &hooks_inner);\n'
        '  shunt_enable(fn_void, &hooks_void);\n'
        '  (void)eh_outer(10, false);\n'
        '  check(oc.acq == 1 && oc.rel == 1 && ic.acq == 1 && ic.rel == 1);\n'
        '  check(oc.acq_sum == oc.rel_sum && oc.bad_tokens == 0);\n'
        '  check(ic.acq_sum == ic.rel_sum && ic.bad_tokens == 0);\n'
        '  // 3) Enabled outer + inner: inner body throws -> both release via lpad with exact tokens.\n'
        '  caught = false;\n'
        '  try { eh_outer(10, true); } catch (const std::runtime_error &e) {\n'
        '    caught = std::strcmp(e.what(), "body_boom") == 0;\n'
        '  }\n'
        '  check(caught && oc.acq == 2 && oc.rel == 2 && ic.acq == 2 && ic.rel == 2);\n'
        '  check(oc.acq_sum == oc.rel_sum && oc.bad_tokens == 0);\n'
        '  check(ic.acq_sum == ic.rel_sum && ic.bad_tokens == 0);\n'
        '  // 4) Void throwing function releases via lpad with exact token.\n'
        '  caught = false;\n'
        '  try { eh_void_throw(true); } catch (const std::runtime_error &e) {\n'
        '    caught = std::strcmp(e.what(), "void_boom") == 0;\n'
        '  }\n'
        '  check(caught && vc.acq == 1 && vc.rel == 1);\n'
        '  check(vc.acq_sum == vc.rel_sum && vc.bad_tokens == 0);\n'
        '  // 5) inner acquire throws ShedException -> inner skips body & release,\n'
        '  //    outer landingpad still releases outer with its exact token!\n'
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
        '  check(oc.acq_sum == oc.rel_sum && oc.bad_tokens == 0);\n'
        '  check(ic.acq_sum == ic.rel_sum && ic.bad_tokens == 0);\n'
        '  return 0;\n'
        '}\n'
    )
    for level in (0, 2):
        eh_obj = output / f"eh_targets-O{level}.o"
        eh_exe = output / f"eh_test-O{level}"
        run([args.clang, *target_flags, *lto_flags, "-std=c++17", f"-O{level}",
             *enable_all_flags, "-c", eh_targets, "-o", eh_obj], env=min_insts_env)
        run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17",
             "-O2", "-pthread", "-Iruntime", ROOT / "runtime/shunt.cc",
             ROOT / "runtime/bootstrap.cc", eh_main, eh_obj, "-ldl", "-o", eh_exe])
        run([eh_exe])

    # On Linux LTO with lld, verify PostLink plugin loading (-Wl,--load-pass-plugin):
    # cross-TU helpers inline normally before instrumentation, and surviving
    # functions are registered and hookable at runtime (runtime stays non-LTO).
    if args.lto and platform.system() == "Linux":
        rt_obj = output / "shunt-nolto.o"
        bs_obj = output / "bootstrap-nolto.o"
        run([args.clang, *target_flags, "-std=c++17", "-O2", "-Iruntime",
             "-c", ROOT / "runtime/shunt.cc", "-o", rt_obj])
        run([args.clang, *target_flags, "-std=c++17", "-O2", "-Iruntime",
             "-c", ROOT / "runtime/bootstrap.cc", "-o", bs_obj])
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
            '#include "shunt.h"\n'
            "#include <cstdint>\n"
            "#include <cstdlib>\n"
            "uint64_t inlineable_helper(uint64_t x) noexcept;\n"
            'extern "C" uint64_t kept_target(uint64_t x) noexcept;\n'
            "static int g_acq = 0, g_rel = 0;\n"
            "static uintptr_t acq(void *) noexcept { return static_cast<uintptr_t>(++g_acq); }\n"
            "static void rel(void *, uintptr_t) noexcept { ++g_rel; }\n"
            "int main() {\n"
            "  const ShuntFn *fn = shunt_find(\"kept_target\");\n"
            "  if (!fn) std::abort();\n"
            "  static const ShuntHooks hooks{acq, rel, nullptr};\n"
            "  shunt_enable(fn, &hooks);\n"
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
             "-pthread", rt_obj, bs_obj, pl_m_obj, pl_h_obj, "-ldl", "-o", post_exe],
            env=min_insts_env)
        run([post_exe])

    # Verify zero-TLS multi-function latency profiler using per-invocation tokens:
    # the same (latency_enter, latency_leave) pair profiles nested functions
    # (lat_outer -> lat_inner), recursive calls (lat_recurse), and throwing calls
    # (lat_throwing) concurrently across threads with zero thread_local storage.
    lat_targets = output / "latency_targets.cc"
    lat_targets.write_text(
        '#include <cstdint>\n'
        '#include <stdexcept>\n'
        'static uint64_t burn(uint64_t n, uint64_t seed) noexcept {\n'
        '  volatile uint64_t v = seed;\n'
        '  for (uint64_t i = 0; i < n; ++i) v = v * 6364136223846793005ULL + 1;\n'
        '  return v;\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t lat_inner(uint64_t x) noexcept {\n'
        '  return burn(200, x ^ 0x55aaULL);\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t lat_outer(uint64_t x) noexcept {\n'
        '  uint64_t a = burn(150, x);\n'
        '  uint64_t b = lat_inner(a);\n'
        '  return burn(150, b);\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t lat_recurse(uint64_t depth, uint64_t x) noexcept {\n'
        '  uint64_t v = burn(80, x + depth);\n'
        '  if (depth == 0) return v;\n'
        '  uint64_t child = lat_recurse(depth - 1, v);\n'
        '  return burn(40, child ^ v);\n'
        '}\n'
        'extern "C" __attribute__((noinline)) uint64_t lat_throwing(uint64_t x, bool fail) {\n'
        '  uint64_t v = burn(100, x);\n'
        '  if (fail) throw std::runtime_error("lat_fail");\n'
        '  return v;\n'
        '}\n'
    )
    lat_main = output / "latency_main.cc"
    lat_main.write_text(
        '#include "shunt.h"\n'
        '#include <atomic>\n'
        '#include <chrono>\n'
        '#include <cstdint>\n'
        '#include <cstdio>\n'
        '#include <cstdlib>\n'
        '#include <stdexcept>\n'
        '#include <thread>\n'
        '#include <vector>\n'
        'extern "C" uint64_t lat_inner(uint64_t x) noexcept;\n'
        'extern "C" uint64_t lat_outer(uint64_t x) noexcept;\n'
        'extern "C" uint64_t lat_recurse(uint64_t depth, uint64_t x) noexcept;\n'
        'extern "C" uint64_t lat_throwing(uint64_t x, bool fail);\n'
        'struct FnLatency {\n'
        '  const char *name;\n'
        '  std::atomic<uint64_t> count{0};\n'
        '  std::atomic<uint64_t> total_ns{0};\n'
        '  std::atomic<uint64_t> inversions{0};\n'
        '  std::atomic<uint64_t> buckets[64]{};\n'
        '};\n'
        'static inline uint64_t now_ns() noexcept {\n'
        '  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(\n'
        '      std::chrono::steady_clock::now().time_since_epoch()).count());\n'
        '}\n'
        'static uintptr_t latency_enter(void *) noexcept {\n'
        '  return static_cast<uintptr_t>(now_ns());\n'
        '}\n'
        'static void latency_leave(void *ctx, uintptr_t start_tok) noexcept {\n'
        '  auto *st = static_cast<FnLatency *>(ctx);\n'
        '  uint64_t end = now_ns();\n'
        '  uint64_t start = static_cast<uint64_t>(start_tok);\n'
        '  if (end < start) {\n'
        '    st->inversions.fetch_add(1, std::memory_order_relaxed);\n'
        '    return;\n'
        '  }\n'
        '  uint64_t dt = end - start;\n'
        '  int b = dt ? 63 - __builtin_clzll(dt) : 0;\n'
        '  st->buckets[b].fetch_add(1, std::memory_order_relaxed);\n'
        '  st->total_ns.fetch_add(dt, std::memory_order_relaxed);\n'
        '  st->count.fetch_add(1, std::memory_order_relaxed);\n'
        '}\n'
        'static void check(bool ok, const char *msg) {\n'
        '  if (!ok) { std::fprintf(stderr, "latency test failed: %s\\n", msg); std::abort(); }\n'
        '}\n'
        'int main() {\n'
        '  const ShuntFn *f_outer = shunt_find("lat_outer");\n'
        '  const ShuntFn *f_inner = shunt_find("lat_inner");\n'
        '  const ShuntFn *f_rec = shunt_find("lat_recurse");\n'
        '  const ShuntFn *f_thr = shunt_find("lat_throwing");\n'
        '  check(f_outer && f_inner && f_rec && f_thr, "all targets found");\n'
        '  FnLatency h_outer{"lat_outer"}, h_inner{"lat_inner"}, h_rec{"lat_recurse"}, h_thr{"lat_throwing"};\n'
        '  const ShuntHooks hooks_outer{latency_enter, latency_leave, &h_outer};\n'
        '  const ShuntHooks hooks_inner{latency_enter, latency_leave, &h_inner};\n'
        '  const ShuntHooks hooks_rec{latency_enter, latency_leave, &h_rec};\n'
        '  const ShuntHooks hooks_thr{latency_enter, latency_leave, &h_thr};\n'
        '  shunt_enable(f_outer, &hooks_outer);\n'
        '  shunt_enable(f_inner, &hooks_inner);\n'
        '  shunt_enable(f_rec, &hooks_rec);\n'
        '  shunt_enable(f_thr, &hooks_thr);\n'
        '  constexpr int kThreads = 4;\n'
        '  constexpr int kIters = 100;\n'
        '  std::vector<std::thread> threads;\n'
        '  std::atomic<uint64_t> sink{0};\n'
        '  for (int t = 0; t < kThreads; ++t) {\n'
        '    threads.emplace_back([&, t] {\n'
        '      uint64_t acc = static_cast<uint64_t>(t + 1);\n'
        '      for (int i = 0; i < kIters; ++i) {\n'
        '        acc ^= lat_outer(acc);\n'
        '        acc ^= lat_recurse(5, acc);\n'
        '        try {\n'
        '          acc ^= lat_throwing(acc, (i & 1) != 0);\n'
        '        } catch (const std::runtime_error &) {}\n'
        '      }\n'
        '      sink.fetch_xor(acc, std::memory_order_relaxed);\n'
        '    });\n'
        '  }\n'
        '  for (auto &th : threads) th.join();\n'
        '  shunt_disable(f_outer); shunt_disable(f_inner); shunt_disable(f_rec); shunt_disable(f_thr);\n'
        '  check(h_outer.count == kThreads * kIters, "outer count");\n'
        '  check(h_inner.count == kThreads * kIters, "inner count");\n'
        '  check(h_rec.count == kThreads * kIters * 6, "recursive depth-6 count");\n'
        '  check(h_thr.count == kThreads * kIters, "throwing count (normal + unwind)");\n'
        '  check(h_outer.inversions == 0 && h_inner.inversions == 0 &&\n'
        '        h_rec.inversions == 0 && h_thr.inversions == 0, "zero timestamp inversions");\n'
        '  check(h_outer.total_ns >= h_inner.total_ns, "outer duration >= nested inner duration");\n'
        '  check(h_rec.total_ns > 0 && h_thr.total_ns > 0, "positive measured latency");\n'
        '  for (FnLatency *h : {&h_outer, &h_inner, &h_rec, &h_thr}) {\n'
        '    uint64_t bsum = 0;\n'
        '    for (int b = 0; b < 64; ++b) bsum += h->buckets[b].load();\n'
        '    check(bsum == h->count.load(), "histogram bucket sum == count");\n'
        '    std::printf("latency[%s]: calls=%llu avg=%llu ns\\n",\n'
        '                h->name, (unsigned long long)h->count.load(),\n'
        '                (unsigned long long)(h->total_ns.load() / h->count.load()));\n'
        '  }\n'
        '  (void)sink.load();\n'
        '  return 0;\n'
        '}\n'
    )
    lat_obj = output / "latency_targets.o"
    lat_exe = output / "latency_test"
    run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
         *enable_all_flags, "-c", lat_targets, "-o", lat_obj], env=min_insts_env)
    run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17", "-O2",
         "-pthread", "-Iruntime", ROOT / "runtime/shunt.cc",
         ROOT / "runtime/bootstrap.cc", lat_main, lat_obj, "-ldl", "-o", lat_exe])
    run([lat_exe])

    # Verify large main() (>= 10 insts) gets __shunt_bootstrap() BEFORE the
    # atomic enable flag load so a plugin loaded during bootstrap can hook main.
    if opt and filecheck:
        large_main_ll = output / "large_main.ll"
        large_main_ll.write_text(
            'target datalayout = "e-m:e-p:64:64-i64:64-n8:16:32:64-S128"\n'
            'define i32 @main(i32 %argc, ptr %argv) nounwind {\n'
            '; CHECK-LABEL: define i32 @main(\n'
            '; CHECK: call void @__shunt_bootstrap()\n'
            '; CHECK: load atomic i8, ptr @main.shunt_enabled monotonic, align 1\n'
            '; CHECK: musttail call i32 @main.shunt_body(\n'
            '; CHECK: musttail call i32 @main.shunt_guard(\n'
            '  %a0 = add i32 %argc, 1\n'
            '  %a1 = add i32 %a0, 2\n'
            '  %a2 = add i32 %a1, 3\n'
            '  %a3 = add i32 %a2, 4\n'
            '  %a4 = add i32 %a3, 5\n'
            '  %a5 = add i32 %a4, 6\n'
            '  %a6 = add i32 %a5, 7\n'
            '  %a7 = add i32 %a6, 8\n'
            '  %a8 = add i32 %a7, 9\n'
            '  %a9 = add i32 %a8, 10\n'
            '  ret i32 %a9\n'
            '}\n'
        )
        run_pipe([opt, f"-load-pass-plugin={plugin}",
                  "-passes=shunt-plugin,shunt-plugin", "-verify-each", "-S",
                  large_main_ll], [filecheck, large_main_ll])

    # End-to-end shared-object plugin ABI suite (standalone C plugins with no
    # -lshunt and no -rdynamic).
    clang_c = find_tool(tools, "clang") or args.clang
    latency_plugin_c = output / "latency_plugin.c"
    latency_plugin_c.write_text(
        '#include "shunt_plugin.h"\n'
        '#include <stdio.h>\n'
        '#include <stdlib.h>\n'
        'typedef struct FnState {\n'
        '  const char *name;\n'
        '  unsigned long long count;\n'
        '  ShuntHooks hooks;\n'
        '} FnState;\n'
        'static uintptr_t on_enter(void *ctx) {\n'
        '  (void)ctx;\n'
        '  return 1u;\n'
        '}\n'
        'static void on_leave(void *ctx, uintptr_t token) {\n'
        '  FnState *st = (FnState *)ctx;\n'
        '  __atomic_fetch_add(&st->count, (unsigned long long)token, __ATOMIC_RELAXED);\n'
        '}\n'
        'static void on_exit(void *ctx) {\n'
        '  FnState *st = (FnState *)ctx;\n'
        '  printf("PLUGIN_REPORT %s %llu\\n", st->name,\n'
        '         __atomic_load_n(&st->count, __ATOMIC_RELAXED));\n'
        '  fflush(stdout);\n'
        '}\n'
        'int shunt_plugin_init(const ShuntApi *shunt, int argc, const char **argv) {\n'
        '  if (!shunt || shunt->abi_version != SHUNT_PLUGIN_ABI_V1 ||\n'
        '      shunt->struct_size < sizeof(ShuntApi)) {\n'
        '    return 1;\n'
        '  }\n'
        '  for (int i = 1; i < argc; ++i) {\n'
        '    const ShuntFn *fn = shunt->find(argv[i]);\n'
        '    if (!fn) {\n'
        '      fprintf(stderr, "plugin: function not found: %s\\n", argv[i]);\n'
        '      return 3;\n'
        '    }\n'
        '    if (shunt->is_enabled(fn)) {\n'
        '      fprintf(stderr, "plugin: conflict on %s\\n", argv[i]);\n'
        '      return 2;\n'
        '    }\n'
        '    FnState *st = (FnState *)calloc(1, sizeof(FnState));\n'
        '    if (!st) return 4;\n'
        '    st->name = fn->name;\n'
        '    st->hooks.enter = on_enter;\n'
        '    st->hooks.leave = on_leave;\n'
        '    st->hooks.ctx = st;\n'
        '    shunt->enable(fn, &st->hooks);\n'
        '    shunt->on_exit(on_exit, st);\n'
        '  }\n'
        '  return 0;\n'
        '}\n'
    )
    fail_plugin_c = output / "fail_plugin.c"
    fail_plugin_c.write_text(
        '#include "shunt_plugin.h"\n'
        'int shunt_plugin_init(const ShuntApi *shunt, int argc, const char **argv) {\n'
        '  (void)shunt; (void)argc; (void)argv;\n'
        '  return 7;\n'
        '}\n'
    )
    latency_plugin_so = output / "latency_plugin.so"
    fail_plugin_so = output / "fail_plugin.so"
    run([clang_c, *target_flags, "-O2", "-shared", "-fPIC", "-Iruntime",
         latency_plugin_c, "-o", latency_plugin_so])
    run([clang_c, *target_flags, "-O2", "-shared", "-fPIC", "-Iruntime",
         fail_plugin_c, "-o", fail_plugin_so])

    plugin_app_cc = output / "plugin_app.cc"
    plugin_app_cc.write_text(
        '#include <cstdint>\n'
        '#include <cstdio>\n'
        '#include <cstdlib>\n'
        'extern "C" __attribute__((noinline)) uint64_t app_work(uint64_t x) noexcept {\n'
        '  volatile uint64_t v = x;\n'
        '  v = v * 3 + 7;\n'
        '  v ^= v >> 2;\n'
        '  v = v * 5 + 11;\n'
        '  return v;\n'
        '}\n'
        'int main() {\n'
        '  if (std::getenv("SHUNT_PLUGINS") != nullptr) {\n'
        '    std::fprintf(stderr, "SHUNT_PLUGINS was not unset!\\n");\n'
        '    return 99;\n'
        '  }\n'
        '  volatile uint64_t acc = 0;\n'
        '  for (uint64_t i = 0; i < 5; ++i) {\n'
        '    acc += app_work(i);\n'
        '  }\n'
        '  acc ^= (acc >> 3) + 17;\n'
        '  acc = acc * 13 + 29;\n'
        '  return acc == 0 ? 1 : 0;\n'
        '}\n'
    )
    plugin_app_obj = output / "plugin_app.o"
    plugin_app_exe = output / "plugin_app"
    run([args.clang, *target_flags, *lto_flags, "-std=c++17", "-O2",
         "-fno-exceptions", *enable_all_flags, "-c", plugin_app_cc,
         "-o", plugin_app_obj], env=default_env)
    run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17",
         "-O2", "-pthread", "-Iruntime", ROOT / "runtime/shunt.cc",
         ROOT / "runtime/bootstrap.cc", plugin_app_obj, "-ldl",
         "-o", plugin_app_exe])

    def run_plugin_case(exe, spec):
        env = {**os.environ, "SHUNT_PLUGINS": spec}
        return subprocess.run([str(exe)], cwd=ROOT, env=env,
                              capture_output=True, text=True)

    # 1) Shorthand hooking both app_work and main itself.
    p_so = str(latency_plugin_so)
    r = run_plugin_case(plugin_app_exe, f"{p_so} app_work main")
    assert r.returncode == 0, f"shorthand failed: rc={r.returncode} stderr={r.stderr}"
    assert "PLUGIN_REPORT app_work 5" in r.stdout, f"missing app_work report: {r.stdout!r}"
    assert "PLUGIN_REPORT main 1" in r.stdout, f"missing main report: {r.stdout!r}"

    # 2) Length-prefixed v1: format with TWO plugins.
    def encode_v1(entries):
        parts = []
        for entry in entries:
            encoded_args = "".join(f"{len(a)}:{a}" for a in entry)
            parts.append(f"{len(entry)}:{encoded_args}")
        return "v1:" + ";".join(parts)

    r = run_plugin_case(plugin_app_exe,
                        encode_v1([[p_so, "app_work"], [p_so, "main"]]))
    assert r.returncode == 0, f"v1 failed: rc={r.returncode} stderr={r.stderr}"
    assert "PLUGIN_REPORT app_work 5" in r.stdout, f"missing app_work report: {r.stdout!r}"
    assert "PLUGIN_REPORT main 1" in r.stdout, f"missing main report: {r.stdout!r}"

    # 3) Conflict detection: loading latency_plugin.so twice on app_work -> exit 2.
    r = run_plugin_case(plugin_app_exe,
                        encode_v1([[p_so, "app_work"], [p_so, "app_work"]]))
    assert r.returncode == 2, f"expected conflict exit 2, got {r.returncode}: {r.stderr}"

    # 4) Init failure: fail_plugin.so returns 7.
    r = run_plugin_case(plugin_app_exe, str(fail_plugin_so))
    assert r.returncode == 7, f"expected fail exit 7, got {r.returncode}: {r.stderr}"

    # 5) Unprepared main warning on stderr.
    unprep_cc = output / "unprepared_main.cc"
    unprep_cc.write_text("int main() { return 0; }\n")
    unprep_exe = output / "unprepared_main"
    run([args.cxx, *target_flags, *lto_flags, *link_flags, "-std=c++17",
         "-O2", "-pthread", "-Iruntime", ROOT / "runtime/shunt.cc",
         ROOT / "runtime/bootstrap.cc", unprep_cc, "-ldl", "-o", unprep_exe])
    r = run_plugin_case(unprep_exe, f"{p_so} app_work")
    assert r.returncode == 0, f"unprepared main failed: {r.returncode}"
    assert "SHUNT_PLUGINS was set, but main() was not prepared" in r.stderr, (
        f"missing unprepared warning: {r.stderr!r}"
    )

    print("plugin: generalized checks passed")


if __name__ == "__main__":
    main()
