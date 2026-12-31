# Shunt

Shunt is an LLVM compiler plugin that lets you attach entry and exit hooks to
individual C and C++ functions at runtime.

Compile your application once with stock Clang and Shunt, without changing a
line of source code. Decide which functions to instrument while your program
is running. Switch hooks on and off without rewriting executable code or
pausing other threads.

Shunt is designed to be cheap to leave off.

## How it works

At compile time, Shunt transforms each eligible function into three — the
original, a guard, and a dispatcher.

![With hooks off, foo jumps directly to foo.body. With hooks on, foo.guard calls enter, runs the same body, then passes the token from enter to leave.](assets/architecture.svg)

**With hooks off**, `foo` checks a one-byte atomic flag and jumps directly to
`foo.body`.

**With hooks on**, `foo` jumps to `foo.guard`, which wraps the original
function with `enter()` and `leave()`.

Each call carries its own state. The guard saves the token returned by
`enter()` on the stack and passes it to `leave()`. The token can hold a
timestamp, a request ID, or a pointer to arbitrary application state.

This works naturally with recursion, fibers, and user-level threads, even
across OS threads.

Once `enter()` returns, its matching `leave()` will run even if hooks are
disabled mid-call or the original function throws an exception.

## Runtime API

Before `main()`, each module registers its prepared functions with the Shunt
runtime. You can discover them by name (`shunt_find`), address
(`shunt_find_by_addr`), or enumeration (`shunt_for_each`).

Shunt provides two ways to carry state.

- **Context (`void *ctx`)** — a user-supplied pointer shared across calls,
  passed to both hooks.
- **Token (`uintptr_t`)** — a machine word returned by `enter()` and passed
  to the corresponding `leave()`.

In this example, the application provides `now_ns()`, `Histogram`, and
`histogram_record()`.

```c
static uintptr_t enter(void *ctx) {
    return now_ns();
}

static void leave(void *ctx, uintptr_t start) {
    Histogram *hist = ctx;
    histogram_record(hist, now_ns() - start);
}
```

The same hooks can be reused across functions, each with its own histogram.

```c
static Histogram foo_hist, bar_hist;

static const ShuntHooks foo_hooks = { enter, leave, &foo_hist };
static const ShuntHooks bar_hooks = { enter, leave, &bar_hist };
```

**Attach** a pair of hooks to a prepared function. Each function can have
one attachment at a time.

```c
const ShuntFn *fn = shunt_find("foo");

if (!shunt_attach(fn, &foo_hooks))
    return;
```

**Enable and disable** the hooks as often as needed. *This is very cheap to do.*

```c
foo();              // Unmeasured

shunt_enable(fn);
foo();              // Measured

shunt_disable(fn);
foo();              // Unmeasured
```

**Detach** the hooks from a disabled function.

```c
shunt_detach(fn);
```

The hooks and their context must remain valid until all in-flight calls have
completed.

## Shunt vs. LLVM XRay

Both Shunt and [LLVM XRay](https://llvm.org/docs/XRay.html) support dynamically
enabling and disabling instrumentation on individual functions.

| | LLVM XRay | Shunt |
|---|---|---|
| Switching mechanism | Patch executable instructions | Flip a one-byte atomic flag |
| Hook dispatch | Shared handler receiving function IDs | Independent hooks per function |
| Per-call state | Managed by the hook author | Passed directly from entry to exit |
| Entry/exit pairing during toggles | Can produce unmatched events | Preserved for in-flight calls |
