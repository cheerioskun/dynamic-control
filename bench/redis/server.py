"""Isolated Redis process and out-of-band hook controls."""
from contextlib import contextmanager
from pathlib import Path
import os
import socket
import struct
import subprocess
import tempfile
import time


def connection(port):
    sock = socket.create_connection(("127.0.0.1", port), timeout=5)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return sock


def receive(sock, size):
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise EOFError("Short response")
        data.extend(chunk)
    return data


def switch(ctl, enabled, n_fns=1):
    ctl.sendall(struct.pack("=cB", b"E" if enabled else b"D", n_fns))
    return struct.unpack("=QQ", receive(ctl, 16))


def start_toggle_loop(ctl, start_ns, stop_ns, min_us, max_us, seed, n_fns=1):
    ctl.sendall(b"L" + struct.pack("=QQIIII", start_ns, stop_ns, min_us, max_us, seed, n_fns))


def finish_toggle_loop(ctl):
    (count,) = struct.unpack("=Q", receive(ctl, 8))
    if not count:
        return []
    raw = receive(ctl, count * 24)
    return [struct.unpack_from("=QQQ", raw, i * 24) for i in range(count)]


@contextmanager
def server(out, kind, cpu, control):
    with tempfile.TemporaryDirectory() as tmp, socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
        probe.close()
        parent, child = socket.socketpair()
        parent.settimeout(60)
        hist = Path(tmp) / "histogram"
        env = dict(os.environ, BENCH_CONTROL_FD=str(child.fileno()), BENCH_CONTROL_CPU=str(control),
                   BENCH_HISTOGRAM=str(hist), XRAY_OPTIONS="patch_premain=false")
        log = Path(tmp) / "server.log"
        cmd = ["taskset", "-c", str(cpu), out.resolve() / kind / "observed", "--port", str(port),
               "--bind", "127.0.0.1", "--save", "", "--appendonly", "no", "--dir", tmp,
               "--logfile", str(log), "--io-threads", "1", "--activedefrag", "no"]
        with parent, child, subprocess.Popen(cmd, cwd=tmp, env=env, pass_fds=[child.fileno()]) as proc:
            child.close()
            try:
                for _ in range(300):
                    if proc.poll() is not None:
                        raise RuntimeError(f"{kind} startup failed ({proc.returncode})")
                    try:
                        with connection(port) as test:
                            test.sendall(b"PING\r\n")
                            if receive(test, 7) == b"+PONG\r\n":
                                break
                    except ConnectionRefusedError:
                        time.sleep(0.01)
                else:
                    raise TimeoutError("Redis startup")
                result = {}
                yield port, parent, result
                with connection(port) as sock:
                    sock.sendall(b"SHUTDOWN NOSAVE\r\n")
                if proc.wait(timeout=5) != 0:
                    raise RuntimeError(f"Redis exited with {proc.returncode}")
                lines = hist.read_text().strip().splitlines()
                orphan, missing = map(int, lines[0].split())
                set_bins = list(map(int, lines[1].split()))
                lookup_bins = list(map(int, lines[2].split()))
                if len(set_bins) != 65 or len(lookup_bins) != 65:
                    raise ValueError("Invalid histogram")
                result.update(
                    orphan_exits=orphan,
                    missing_exits=missing,
                    set_samples=sum(set_bins),
                    lookup_samples=sum(lookup_bins),
                    set_bins=set_bins,
                    lookup_bins=lookup_bins,
                )
            except BaseException:
                if log.exists():
                    print(log.read_text()[-1200:])
                if proc.poll() is None:
                    proc.kill()
                raise


def check(out, cpu, control):
    for kind in ("vanilla", "shunt", "xray"):
        with server(out, kind, cpu, control) as (port, ctl, res), connection(port) as s:
            s.sendall(b"SET key value\r\n")
            assert receive(s, 5) == b"+OK\r\n"
            switch(ctl, True, n_fns=2)
            s.sendall(b"GET key\r\nSET key value\r\n" * 100)
            expected = b"$5\r\nvalue\r\n+OK\r\n" * 100
            if receive(s, len(expected)) != expected:
                raise ValueError(f"{kind}: unexpected reply")
            switch(ctl, False, n_fns=2)
        want_set = 0 if kind == "vanilla" else 100
        want_lookup = 0 if kind == "vanilla" else 200  # 100 GET + 100 nested inside setKey
        if (res["set_samples"] != want_set or res["lookup_samples"] != want_lookup or
                res["orphan_exits"] or res["missing_exits"]):
            raise ValueError(f"{kind}: unexpected observations {res}")
        print(f"{kind}: {want_set} setKey + {want_lookup} lookupKey observations, all paired")
