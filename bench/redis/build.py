#!/usr/bin/env python3
"""Build vanilla, Shunt and XRay Redis from one source archive on Linux."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SHA256 = "98a8502a2e902d2a9785ef46a69a5f8d5e24cbf9ea3ae4d845afcfc6778aa783"


def output(*cmd):
    return subprocess.check_output(cmd, text=True)


def compile_pair(cmd, out, plugin):
    obj = cmd[cmd.index("-o") + 1]
    shunt = out / "shunt" / obj
    xray = out / "xray" / obj
    args = cmd.copy()
    args[args.index("-o") + 1] = shunt
    subprocess.run([*args, f"-fpass-plugin={plugin}"], check=True)
    names = sorted(s.removesuffix(".guard") for s in output(
        "llvm-nm", "-j", "--defined-only", shunt).splitlines() if s.endswith(".guard"))
    if any(not re.fullmatch(r'[a-zA-Z_][a-zA-Z0-9_]*', name) for name in names):
        raise ValueError(f"Cannot safely express {obj} names as exact XRay rules")
    # Per-object rules disambiguate static C functions that share a name.
    rules = xray.with_suffix(".list")
    rules.write_text("[always]\n" + "".join(f"fun:{s}\n" for s in names))
    args[args.index("-o") + 1] = xray
    subprocess.run([*args, "-fxray-instrument", "-fxray-ignore-loops",
                    "-fxray-instruction-threshold=100000000", f"-fxray-attr-list={rules}"],
                   check=True)
    return obj, names


def validate(out, manifest):
    expected = Counter(n for names in manifest.values() for n in names)
    shunt = output("llvm-nm", "-j", "--defined-only", out / "shunt/redis-server")
    guards = Counter(n.removesuffix(".guard") for n in shunt.splitlines() if n.endswith(".guard"))
    xray = output("llvm-xray", "extract", "--symbolize", out / "xray/redis-server")
    (out / "xray.yaml").write_text(xray)
    entries = Counter(re.findall(r'kind: function-enter, .*?function-name: ([^,]+),', xray))
    print(f"Shunt guards: {guards.total()}, XRay entries: {entries.total()}")
    if expected["setKey"] != 1 or guards != expected or entries != expected:
        raise ValueError(f"Coverage mismatch: missing guards {expected-guards}, extra {guards-expected}, "
                         f"missing XRay entries {expected-entries}, extra {entries-expected}")


def link_servers(out, link, runtime, here):
    for kind in ("vanilla", "shunt", "xray"):
        target = out / kind / "redis-server"
        flags = [out / kind / s if kind != "vanilla" and s.endswith(".o") else s for s in link]
        flags[flags.index("-o")+1] = target
        if kind == "shunt":
            flags.extend([runtime, "-lstdc++"])
        elif kind == "xray":
            flags.append("-fxray-instrument")
        subprocess.run(flags, check=True)
        obj = target.with_name("observer.o")
        subprocess.run(["clang++", "-O2", "-std=c++17", "-c", here / "observer.cc",
                        "-I", here.parents[1] / "runtime", "-DUSE_" + kind.upper(),
                        "-o", obj], check=True)
        flags[flags.index("-o")+1] = target.with_name("observed")
        subprocess.run([*flags[:1], obj, "-Wl,--wrap=main", *flags[1:], "-lstdc++"], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--plugin", type=Path, default=ROOT / "build/plugin/ShuntPlugin.so")
    parser.add_argument("--runtime", type=Path, default=ROOT / "build/runtime/runtime/libshunt.a")
    args = parser.parse_args()
    out = args.out.resolve()
    plugin, runtime = args.plugin.resolve(strict=True), args.runtime.resolve(strict=True)
    if hashlib.sha256(args.archive.read_bytes()).hexdigest() != SHA256:
        parser.error("Expected the original Redis 7.2.5 release archive")
    out.mkdir(parents=True)
    os.environ.update(SHUNT_MIN_INSTS="10", SOURCE_DATE_EPOCH="1700000000")
    subprocess.run(["tar", "xzf", args.archive, "-C", out], check=True)
    os.chdir(out / "redis-7.2.5/src")
    log = out / "make.log"
    with log.open("w") as f:
        subprocess.run(["make", f"-j{args.jobs}", "V=1", "CC=clang", "OPTIMIZATION=-O2",
                        "MALLOC=jemalloc", "USE_SYSTEMD=no", "redis-server"],
                       stdout=f, stderr=subprocess.STDOUT, check=True)

    # Reuse the exact Redis commands, object order and uninstrumented dependencies.
    commands = [shlex.split(line) for line in log.read_text().splitlines()
                if line.startswith("clang ") and " -o " in line]
    link, = [c for c in commands if c[c.index("-o")+1] == "redis-server"]
    objects = [x for x in link if x.endswith(".o")]
    compiled = [c for c in commands if "-c" in c and c[c.index("-o")+1] in objects]
    if not objects or Counter(objects) != Counter(c[c.index("-o")+1] for c in compiled):
        raise ValueError("Redis build did not produce one compile command per linked object")
    for kind in ("vanilla", "shunt", "xray"):
        (out / kind).mkdir()
    with ThreadPoolExecutor(args.jobs) as pool:
        manifest = dict(pool.map(lambda c: compile_pair(c, out, plugin), compiled))
    (out / "targets.json").write_text(json.dumps(manifest, sort_keys=True, indent=2))
    link_servers(out, link, runtime, HERE)
    subprocess.run(["clang++", "-O2", "-std=c++17", HERE / "load.cc", "-o", out / "load"], check=True)
    validate(out, manifest)


if __name__ == "__main__":
    main()
