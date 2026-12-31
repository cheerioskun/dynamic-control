# Shunt

Shunt is an LLVM compiler plugin that prepares C and C++ programs for
dynamically attachable, per-function entry and exit hooks.

## Features

- **Cheap to leave off.** Prepare your entire application upfront and pay very
  little for the hooks you aren't using.
- **No source edits.** Compile your existing application with stock Clang and
  the Shunt compiler plugin. No annotations or custom LLVM builds required.
- **Choose what to hook at runtime.** Discover prepared functions and attach
  independent entry and exit hooks to each.
- **Switch hooks on the fly.** Enable and disable hooks without rewriting
  executable code, making system calls, or pausing other threads.
- **Give each call its own state.** Pass a value from entry to exit without
  thread-local storage. Works with recursion, fibers, and user-level threads,
  even when execution moves between OS threads.
- **Keep entry and exit paired.** Disable a hook while a function is running
  and its matching exit hook still runs, even if the function throws an exception.

## Shunt vs. LLVM XRay

| | [LLVM XRay](https://llvm.org/docs/XRay.html) | Shunt |
|---|---|---|
| Switching mechanism | Patch executable instructions | Flip a one-byte atomic flag |
| Hook dispatch | Shared handler receiving function IDs | Independent hooks per function |
| Per-call state | Managed by the hook author | Passed directly from entry to exit |
| Entry/exit pairing during toggles | Can produce unmatched events | Preserved for in-flight calls |

## How it works

At compile time, Shunt transforms each eligible function into three — the
original, a guard, and a dispatcher.

- **Original** (`foo.body`) — the original function implementation.
- **Guard** (`foo.guard`) — wraps the original with entry and exit hooks.
- **Dispatcher** (`foo`) — retains the original function's name and signature.
  It checks a one-byte atomic flag (`foo.enabled`) to decide which of the two
  to call.

![With hooks off, foo jumps directly to foo.body. With hooks on, foo.guard calls enter, runs the same body, then passes the token from enter to leave.](assets/architecture.svg)

When hooks are disabled, the dispatcher jumps directly to the original function
body. No hook lookup, synchronization locks, or extra stack frames.

When hooks are enabled, the guard reads the current hook pair from `foo.hooks`
and calls `enter()`. It saves the return value, called a *token*, on the stack
and passes it to `leave()` when the function returns or unwinds through an
exception.

### Controlling hooks at runtime

Before `main()`, each module registers its prepared functions with the Shunt
runtime. The runtime exposes four operations for managing hooks.

| Operation | Effect |
|---|---|
| `shunt_attach` | Bind a pair of hooks to a function. |
| `shunt_enable` | Route subsequent calls through the guard. |
| `shunt_disable` | Route subsequent calls directly to the original body. |
| `shunt_detach` | Remove the binding from a disabled function. |

Attaching hooks and enabling them are separate operations. You can prepare a
set of hooks ahead of time and switch them on and off as often as needed.
