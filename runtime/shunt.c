#include "shunt.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

_Static_assert(sizeof(ShuntEntry) == sizeof(void *),
               "ShuntEntry must be pointer-sized");
_Static_assert(sizeof(uintptr_t) == sizeof(uint64_t),
               "uintptr_t must be 64-bit");
_Static_assert(sizeof(ShuntFn) == 7 * sizeof(void *),
               "ShuntFn must be 7 pointer-sized fields");
_Static_assert(offsetof(ShuntFn, entry) == sizeof(void *),
               "ShuntFn.entry offset mismatch");
_Static_assert(offsetof(ShuntFn, body) == 2 * sizeof(void *),
               "ShuntFn.body offset mismatch");
_Static_assert(offsetof(ShuntFn, guard) == 3 * sizeof(void *),
               "ShuntFn.guard offset mismatch");
_Static_assert(offsetof(ShuntFn, enabled) == 4 * sizeof(void *),
               "ShuntFn.enabled offset mismatch");
_Static_assert(offsetof(ShuntFn, hooks) == 5 * sizeof(void *),
               "ShuntFn.hooks offset mismatch");
_Static_assert(offsetof(ShuntFn, flags) == 6 * sizeof(void *),
               "ShuntFn.flags offset mismatch");
_Static_assert(sizeof(ShuntModule) == 3 * sizeof(void *),
               "ShuntModule must be 3 pointer-sized fields");
_Static_assert(offsetof(ShuntModule, count) == sizeof(void *),
               "ShuntModule.count offset mismatch");
_Static_assert(offsetof(ShuntModule, next) == 2 * sizeof(void *),
               "ShuntModule.next offset mismatch");
_Static_assert(__atomic_always_lock_free(sizeof(uint8_t), NULL),
               "1-byte enabled flag must be lock-free");
_Static_assert(__atomic_always_lock_free(sizeof(const ShuntHooks *), NULL),
               "hooks pointer slot must be lock-free");

// Module constructors register their tables before main.
static ShuntModule *modules = NULL;

static inline bool is_weak(const ShuntFn *fn) {
  return (fn->flags & SHUNT_FN_WEAK) != 0;
}

static bool weak_already_visited(const ShuntModule *cur_mod, size_t cur_idx,
                                 ShuntEntry entry) {
  uintptr_t target = (uintptr_t)entry;
  // Pass 1 already emitted every strong entry.
  for (const ShuntModule *mod = modules; mod; mod = mod->next) {
    for (size_t i = 0; i < mod->count; ++i) {
      const ShuntFn *other = &mod->functions[i];
      if (!is_weak(other) && (uintptr_t)other->entry == target)
        return true;
    }
  }
  // Skip weak duplicates that were already emitted earlier in Pass 2.
  for (const ShuntModule *mod = modules; mod; mod = mod->next) {
    size_t limit = (mod == cur_mod) ? cur_idx : mod->count;
    for (size_t i = 0; i < limit; ++i) {
      const ShuntFn *other = &mod->functions[i];
      if (is_weak(other) && (uintptr_t)other->entry == target)
        return true;
    }
    if (mod == cur_mod)
      break;
  }
  return false;
}

void __shunt_register_module(ShuntModule *module) {
  module->next = modules;
  modules = module;
}

const ShuntHooks *__shunt_fn_enter(const ShuntHooks *const *hooks_slot,
                                   uintptr_t *token_out) {
  // Pairs with shunt_enable()'s release store to enabled when the dispatcher's
  // relaxed load observed 1, ensuring hooks_slot and *hooks are visible.
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  const ShuntHooks *hooks = __atomic_load_n(hooks_slot, __ATOMIC_ACQUIRE);
  uintptr_t token = 0;
  if (hooks && hooks->enter)
    token = hooks->enter(hooks->ctx);
  if (token_out)
    *token_out = token;
  return hooks;
}

void __shunt_fn_leave(const ShuntHooks *hooks, uintptr_t token) {
  if (hooks && hooks->leave)
    hooks->leave(hooks->ctx, token);
}

const ShuntFn *shunt_find(const char *name) {
  if (!name)
    return NULL;
  const ShuntFn *fallback = NULL;
  for (const ShuntModule *module = modules; module; module = module->next) {
    for (size_t i = 0; i < module->count; ++i) {
      const ShuntFn *function = &module->functions[i];
      if (strcmp(name, function->name) == 0) {
        if (!is_weak(function))
          return function;
        if (!fallback)
          fallback = function;
      }
    }
  }
  return fallback;
}

const ShuntFn *shunt_find_by_addr(const void *addr) {
  if (!addr)
    return NULL;
  uintptr_t target = (uintptr_t)addr;
  const ShuntFn *fallback = NULL;
  for (const ShuntModule *module = modules; module; module = module->next) {
    for (size_t i = 0; i < module->count; ++i) {
      const ShuntFn *function = &module->functions[i];
      if (target == (uintptr_t)function->entry ||
          target == (uintptr_t)function->body ||
          target == (uintptr_t)function->guard) {
        if (!is_weak(function))
          return function;
        if (!fallback)
          fallback = function;
      }
    }
  }
  return fallback;
}

void shunt_for_each(ShuntVisitor visitor, void *ctx) {
  if (!visitor)
    return;
  // Pass 1: strong entries (unique across modules, preferred over weak).
  for (const ShuntModule *module = modules; module; module = module->next) {
    for (size_t i = 0; i < module->count; ++i) {
      const ShuntFn *function = &module->functions[i];
      if (is_weak(function))
        continue;
      if (!visitor(function, ctx))
        return;
    }
  }
  // Pass 2: weak/linkonce_odr entries, deduplicated without allocating.
  for (const ShuntModule *cur_mod = modules; cur_mod; cur_mod = cur_mod->next) {
    for (size_t i = 0; i < cur_mod->count; ++i) {
      const ShuntFn *function = &cur_mod->functions[i];
      if (!is_weak(function))
        continue;
      if (weak_already_visited(cur_mod, i, function->entry))
        continue;
      if (!visitor(function, ctx))
        return;
    }
  }
}

bool shunt_attach(const ShuntFn *function, const ShuntHooks *hooks) {
  if (!function || !hooks)
    return false;
  if (__atomic_load_n(function->enabled, __ATOMIC_ACQUIRE) != 0)
    return false;
  // Strict single-owner claim: only transition NULL -> hooks while disabled.
  const ShuntHooks *expected = NULL;
  return __atomic_compare_exchange_n(function->hooks, &expected, hooks,
                                     /*weak=*/false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE);
}

bool shunt_detach(const ShuntFn *function) {
  if (!function)
    return false;
  if (__atomic_load_n(function->enabled, __ATOMIC_ACQUIRE) != 0)
    return false;
  const ShuntHooks *prev =
      __atomic_exchange_n(function->hooks, NULL, __ATOMIC_ACQ_REL);
  return prev != NULL;
}

bool shunt_enable(const ShuntFn *function) {
  if (!function)
    return false;
  if (!__atomic_load_n(function->hooks, __ATOMIC_ACQUIRE))
    return false;
  __atomic_store_n(function->enabled, (uint8_t)1, __ATOMIC_RELEASE);
  return true;
}

void shunt_disable(const ShuntFn *function) {
  if (!function)
    return;
  // Only redirect future entries back to body; leave hooks intact so any
  // caller racing into guard still observes a consistent hook pair.
  __atomic_store_n(function->enabled, (uint8_t)0, __ATOMIC_RELEASE);
}
