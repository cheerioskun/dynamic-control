"""Generate identical, separately compiled ABI fixtures for the three mechanisms."""

from pathlib import Path
import sys

out = Path(sys.argv[1])
out.mkdir(exist_ok=True)
shapes = {}
for n in (1, 2, 4, 8):
    for kind in ("U", "double"):
        name = ("u" if kind == "U" else "f") + str(n)
        expr = ("a0*3+1" if kind == "U" else "1.0-a0") + "".join(
            f"+a{i}" for i in range(1, n)
        )
        shapes[name] = ([kind] * n, kind, "return " + expr + ";")
shapes["mixed"] = (["double", "U"] * 4, "double", "return 1.0-a0+a1+a2+a3+a4+a5+a6+a7;")
shapes["ret_void"] = (["U"], "void", 'asm volatile("" :: "r"(a0));')
shapes["ret_u"] = (["U"], "U", "return a0+1;")
shapes["ret_f"] = (["U"], "double", "return double(a0);")
shapes["ret_pair"] = (["U"], "Pair", "return {a0,a0+1};")
shapes["ret_hfa"] = (["U"], "Hfa", "double d=double(a0); return {d,d+1,d+2,d+3};")
if "--fixed-body" in sys.argv[2:]:
    for name, (args, ret, _) in list(shapes.items()):
        if name.startswith("ret_"):
            continue
        # The empty input-only asm emits no operation, but each value must be
        # available to the body in its ABI register class after the entry hook.
        operands = ", ".join(
            ('"r"' if typ == "U" else '"w"') + f"(a{i})" for i, typ in enumerate(args)
        )
        expr = "return a0*3+1;" if ret == "U" else "return 1.0-a0;"
        shapes[name] = (args, ret, 'asm volatile("" :: ' + operands + "); " + expr)
names = list(shapes)
for i in range(256):
    shapes[f"set{i}"] = (["U"], "U", f"return a0*3+{i + 1};")

types = "#pragma once\n#include <cstdint>\nusing U=uint64_t;\nstruct Pair { U a,b; };\nstruct Hfa { double a,b,c,d; };\n"
(out / "types.h").write_text(types)
decl = ['#include "types.h"']
targets = []
loops = []
descriptors = []
cases = []


def operand_list(args, first):
    return ", ".join(
        [first]
        + [
            f"{i + 1}.0" if typ == "double" else str(i + 1)
            for i, typ in list(enumerate(args))[1:]
        ]
    )


for prefix in ("plain", "dc", "xr", "direct"):
    body = ['#include "types.h"']
    for name, (args, ret, expr) in shapes.items():
        params = ", ".join(f"{typ} a{i}" for i, typ in enumerate(args))
        fn = f"{prefix}_{name}"
        sig = f'extern "C" {ret} {fn}({params}) noexcept'
        alias = f' asm("dc_{name}.shunt_guard")' if prefix == "direct" else ""
        decl.append(sig + alias + ";")
        if prefix != "direct":
            attr = "[[clang::xray_always_instrument]] " if prefix == "xr" else ""
            body.append(
                sig.replace(
                    'extern "C" ', 'extern "C" ' + attr + "__attribute__((noinline)) "
                )
                + f" {{ {expr} }}"
            )
        if name.startswith("set"):
            continue
        # Arguments use the previous result; return-shape tests hold the input convention fixed.
        call = f"{fn}({operand_list(args, 'i' if name.startswith('ret_') else 'v')})"
        start = ""
        if not name.startswith("ret_"):
            start = f"{ret} v=1;"
            consume = "v=" + call + ";"
            finish = 'asm volatile("" :: "' + ("r" if ret == "U" else "w") + '"(v));'
        else:
            finish = ""
            if ret == "void":
                consume = call + ";"
            else:
                members = {"Pair": ("r", "ab"), "Hfa": ("w", "abcd")}.get(ret)
                operands = (
                    ", ".join(f'"{members[0]}"(v.{m})' for m in members[1])
                    if members
                    else ('"r"(v)' if ret == "U" else '"w"(v)')
                )
                consume = f'auto v={call}; asm volatile("" :: {operands});'
        loops.append(
            f"static void loop_{fn}(int count) {{ {start} for (int i=0;i<count;i++) {{ {consume} }} {finish} }}"
        )
        cases.append(f'{{"{prefix}", "{name}", loop_{fn}}}')
    if prefix != "direct":
        (out / f"{prefix}.cc").write_text("\n".join(body))
    array = ", ".join(f"{prefix}_set{i}" for i in range(256))
    loops.append(f"static Fptr {prefix}_table[]={{{array}}};")
    loops.append(
        f"static void loop_{prefix}_set(int n) {{ run_set({prefix}_table,n); }}"
    )
    cases.append(f'{{"{prefix}","set",loop_{prefix}_set}}')
for name in shapes:
    descriptors.append(f'{{"dc_{name}",reinterpret_cast<uintptr_t>(xr_{name})}}')
# Independent return-value checks using nonuniform run-time arguments on every path.
checks = []
for name in names:
    args, ret, _ = shapes[name]
    vals = ", ".join(f"({typ})(seed+{i})" for i, typ in enumerate(args))
    if ret == "void":
        checks.extend(
            f"{prefix}_{name}({vals});" for prefix in ("plain", "dc", "xr", "direct")
        )
    else:
        checks.append("{")
        checks.append(f"auto expected=plain_{name}({vals});")
        for prefix in ("dc", "xr", "direct"):
            checks.append(
                f"auto value_{prefix}={prefix}_{name}({vals}); assert(!memcmp(&value_{prefix},&expected,sizeof(expected)));"
            )
        checks.append("}")
(out / "fixture.h").write_text("\n".join(decl))
(out / "generated.inc").write_text(
    "\n".join(loops)
    + "\nstatic Case cases[]={"
    + ",".join(cases)
    + "};\nstatic Desc descs[]={"
    + ",".join(descriptors)
    + "};\nstatic void check_results(U seed){\n"
    + "\n".join(checks)
    + "\n}"
)
(out / "guards.txt").write_text("".join(f"dc_{name}.shunt_guard\n" for name in shapes))
