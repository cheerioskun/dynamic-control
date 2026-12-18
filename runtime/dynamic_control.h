#ifndef DYNAMIC_CONTROL_H
#define DYNAMIC_CONTROL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define DC_NOEXCEPT noexcept
extern "C" {
#else
#define DC_NOEXCEPT
#endif

// Erased addresses are stored, never called through this type. Dispatchers
// restore the original signature. Slot accesses must always be atomic.
typedef void (*DcEntry)(void);

// Per-function entry hook invoked with the context pointer from DcHooks.
// Returns a 1-word per-invocation token forwarded to the matching DcRelease.
typedef uintptr_t (*DcAcquire)(void *ctx);

// Per-function exit hook invoked with the context pointer from DcHooks and
// the token returned by the matching DcAcquire (or 0 if acquire is NULL).
typedef void (*DcRelease)(void *ctx, uintptr_t token);

// Hook pair attached to a function when enabled. Must remain valid while
// attached and while any in-flight guarded call may still be executing.
typedef struct DcHooks {
  DcAcquire acquire;
  DcRelease release;
  void *ctx;
} DcHooks;

// Per-function descriptor flags populated by DynamicControlPlugin.
enum {
  DC_FN_CAN_THROW = 1u << 0, // Guard uses invoke + cleanup landingpad; throwing acquire is safe.
};

// Compiler ABI: seven pointer-sized fields, in this order. Descriptors are
// immutable; enabled points to a 1-byte atomic flag in .bss and hooks points
// to a pointer-aligned writable slot.
typedef struct DcFunction {
  const char *name;
  // Pointer to the wrapped function. Used in dc_find_by_addr
  DcEntry entry;
  // Pointer to the original function body
  DcEntry body;
  // Pointer to the entry->body->exit wrapped impl
  DcEntry guard;
  // 1-byte atomic enable flag (0 = body, 1 = guard)
  uint8_t *enabled;
  // Pointer to the actual implementations of entry and exit hooks
  const DcHooks **hooks;
  // Bitmask of DC_FN_* flags (e.g. DC_FN_CAN_THROW)
  uint64_t flags;
} DcFunction;

static inline bool dc_can_throw(const DcFunction *fn) DC_NOEXCEPT {
  return fn != NULL && (fn->flags & DC_FN_CAN_THROW) != 0;
}

// One registration node per module, linked by its constructor before main.
// Nodes and descriptors live until exit.
typedef struct DcModule {
  const DcFunction *functions;
  size_t count;
  struct DcModule *next;
} DcModule;

typedef bool (*DcVisitor)(const DcFunction *function, void *ctx);

// Compiler-called runtime entry points.
// __dc_enter stores the per-invocation token returned by hooks.acquire into
// *token_out (0 if acquire is NULL) and may propagate an exception thrown by
// hooks.acquire (e.g., load shedding on an exception-enabled target);
// __dc_exit must not throw.
void __dc_register_module(DcModule *module) DC_NOEXCEPT;
const DcHooks *__dc_enter(const DcHooks *const *hooks_slot,
                          uintptr_t *token_out);
void __dc_exit(const DcHooks *hooks, uintptr_t token) DC_NOEXCEPT;

// Discovery API. Call after startup registration. Handles live until exit.
const DcFunction *dc_find(const char *name) DC_NOEXCEPT;
const DcFunction *dc_find_by_addr(const void *addr) DC_NOEXCEPT;
void dc_for_each(DcVisitor visitor, void *ctx) DC_NOEXCEPT;

// Control API (serialized internally by a control-plane mutex).
// DcHooks is copied and interned inside the runtime (living until exit); if
// hooks.ctx is non-null, the caller ensures the pointed-to context stays valid
// while in-flight calls may still use it.
void dc_enable(const DcFunction *function, DcHooks hooks) DC_NOEXCEPT;
void dc_disable(const DcFunction *function) DC_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef DC_NOEXCEPT
#endif
