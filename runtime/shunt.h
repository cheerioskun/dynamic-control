#ifndef SHUNT_H
#define SHUNT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define SHUNT_NOEXCEPT noexcept
extern "C" {
#else
#define SHUNT_NOEXCEPT
#endif

// Erased addresses are stored, never called through this type. Dispatchers
// restore the original signature. Slot accesses must always be atomic.
typedef void (*ShuntEntry)(void);

// Per-function entry hook invoked with the context pointer from ShuntHooks.
// Returns a 1-word per-invocation token forwarded to the matching ShuntLeaveFn.
typedef uintptr_t (*ShuntEnterFn)(void *ctx);

// Per-function exit hook invoked with the context pointer from ShuntHooks and
// the token returned by the matching ShuntEnterFn (or 0 if enter is NULL).
typedef void (*ShuntLeaveFn)(void *ctx, uintptr_t token);

// Hook pair attached to a function when enabled. Must remain valid while
// attached and while any in-flight guarded call may still be executing.
typedef struct ShuntHooks {
  ShuntEnterFn enter;
  ShuntLeaveFn leave;
  void *ctx;
} ShuntHooks;

// Per-function descriptor flags populated by ShuntPlugin.
enum {
  SHUNT_FN_CAN_THROW = 1u << 0, // Guard uses invoke + cleanup landingpad; throwing enter is safe.
  SHUNT_FN_WEAK = 1u << 1,      // Weak/linkonce_odr definition; may duplicate across modules.
};

// Compiler ABI: seven pointer-sized fields, in this order. Descriptors are
// immutable; enabled points to a 1-byte atomic flag in .bss and hooks points
// to a pointer-aligned writable slot.
typedef struct ShuntFn {
  const char *name;
  // Pointer to the wrapped function. Used in shunt_find_by_addr
  ShuntEntry entry;
  // Pointer to the original function body
  ShuntEntry body;
  // Pointer to the entry->body->exit wrapped impl
  ShuntEntry guard;
  // 1-byte atomic enable flag (0 = body, 1 = guard)
  uint8_t *enabled;
  // Pointer to the actual implementations of entry and exit hooks
  const ShuntHooks **hooks;
  // Bitmask of SHUNT_FN_* flags (e.g. SHUNT_FN_CAN_THROW)
  uint64_t flags;
} ShuntFn;

static inline bool shunt_can_throw(const ShuntFn *fn) SHUNT_NOEXCEPT {
  return fn != NULL && (fn->flags & SHUNT_FN_CAN_THROW) != 0;
}

// One registration node per module, linked by its constructor before main.
// Nodes and descriptors live until exit.
typedef struct ShuntModule {
  const ShuntFn *functions;
  size_t count;
  struct ShuntModule *next;
} ShuntModule;

typedef bool (*ShuntVisitor)(const ShuntFn *function, void *ctx);

// Compiler-called runtime entry points.
// __shunt_fn_enter stores the per-invocation token returned by hooks.enter into
// *token_out (0 if enter is NULL) and may propagate an exception thrown by
// hooks.enter (e.g., load shedding on an exception-enabled target);
// __shunt_fn_leave must not throw.
void __shunt_register_module(ShuntModule *module) SHUNT_NOEXCEPT;
const ShuntHooks *__shunt_fn_enter(const ShuntHooks *const *hooks_slot,
                                   uintptr_t *token_out);
void __shunt_fn_leave(const ShuntHooks *hooks, uintptr_t token) SHUNT_NOEXCEPT;

// Discovery API. Call after startup registration. Handles live until exit.
const ShuntFn *shunt_find(const char *name) SHUNT_NOEXCEPT;
const ShuntFn *shunt_find_by_addr(const void *addr) SHUNT_NOEXCEPT;
void shunt_for_each(ShuntVisitor visitor, void *ctx) SHUNT_NOEXCEPT;

// Control API (lock-free, O(1)).
// Strict single-owner lifecycle: attach -> enable <-> disable -> detach.
// Caller must ensure *hooks and any pointed-to hooks->ctx stay valid while
// attached and while any in-flight guarded call may still execute.
bool shunt_attach(const ShuntFn *function,
                  const ShuntHooks *hooks) SHUNT_NOEXCEPT;
bool shunt_detach(const ShuntFn *function) SHUNT_NOEXCEPT;
bool shunt_enable(const ShuntFn *function) SHUNT_NOEXCEPT;
void shunt_disable(const ShuntFn *function) SHUNT_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef SHUNT_NOEXCEPT
#endif
