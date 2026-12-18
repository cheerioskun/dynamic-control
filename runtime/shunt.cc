#include "shunt.h"

#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <type_traits>
#include <unordered_set>

static_assert(std::is_standard_layout_v<ShuntHooks>);
static_assert(std::is_standard_layout_v<ShuntFn>);
static_assert(sizeof(ShuntEntry) == sizeof(void *));
static_assert(sizeof(uintptr_t) == sizeof(uint64_t));
static_assert(sizeof(ShuntFn) == 7 * sizeof(void *));
static_assert(offsetof(ShuntFn, entry) == sizeof(void *));
static_assert(offsetof(ShuntFn, body) == 2 * sizeof(void *));
static_assert(offsetof(ShuntFn, guard) == 3 * sizeof(void *));
static_assert(offsetof(ShuntFn, enabled) == 4 * sizeof(void *));
static_assert(offsetof(ShuntFn, hooks) == 5 * sizeof(void *));
static_assert(offsetof(ShuntFn, flags) == 6 * sizeof(void *));
static_assert(sizeof(ShuntModule) == 3 * sizeof(void *));
static_assert(offsetof(ShuntModule, count) == sizeof(void *));
static_assert(offsetof(ShuntModule, next) == 2 * sizeof(void *));
static_assert(__atomic_always_lock_free(sizeof(uint8_t), nullptr));
static_assert(__atomic_always_lock_free(sizeof(const ShuntHooks *), nullptr));

namespace {
// Module constructors register their tables before main.
ShuntModule *modules = nullptr;

// Serializes control-plane updates (shunt_enable / shunt_disable) so concurrent
// callers cannot interleave hook-pointer and enable-flag stores.
std::mutex control_mutex;

// Runtime-owned pool of interned ShuntHooks records. std::deque preserves pointer
// stability across push_back, so in-flight callers always hold valid pointers.
std::deque<ShuntHooks> hook_pool;

const ShuntHooks *intern_hooks(ShuntHooks hooks) noexcept {
  for (const auto &entry : hook_pool) {
    if (entry.enter == hooks.enter && entry.leave == hooks.leave &&
        entry.ctx == hooks.ctx)
      return &entry;
  }
  hook_pool.push_back(hooks);
  return &hook_pool.back();
}
}

extern "C" void __shunt_register_module(ShuntModule *module) noexcept {
  module->next = modules;
  modules = module;
}

extern "C" const ShuntHooks *__shunt_fn_enter(const ShuntHooks *const *hooks_slot,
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

extern "C" void __shunt_fn_leave(const ShuntHooks *hooks, uintptr_t token) noexcept {
  if (hooks && hooks->leave)
    hooks->leave(hooks->ctx, token);
}

extern "C" const ShuntFn *shunt_find(const char *name) noexcept {
  if (!name)
    return nullptr;
  for (auto *module = modules; module; module = module->next) {
    for (size_t i = 0; i < module->count; ++i) {
      const auto *function = &module->functions[i];
      if (std::strcmp(name, function->name) == 0)
        return function;
    }
  }
  return nullptr;
}

extern "C" const ShuntFn *shunt_find_by_addr(const void *addr) noexcept {
  if (!addr)
    return nullptr;
  for (auto *module = modules; module; module = module->next) {
    for (size_t i = 0; i < module->count; ++i) {
      const auto *function = &module->functions[i];
      if (addr == reinterpret_cast<const void *>(function->entry) ||
          addr == reinterpret_cast<const void *>(function->body) ||
          addr == reinterpret_cast<const void *>(function->guard))
        return function;
    }
  }
  return nullptr;
}

extern "C" void shunt_for_each(ShuntVisitor visitor, void *ctx) noexcept {
  if (!visitor)
    return;
  // Deduplicate COMDAT/linkonce_odr descriptors that resolved to the same entry.
  std::unordered_set<const void *> seen;
  for (auto *module = modules; module; module = module->next) {
    for (size_t i = 0; i < module->count; ++i) {
      const auto *function = &module->functions[i];
      if (!seen.insert(reinterpret_cast<const void *>(function->entry)).second)
        continue;
      if (!visitor(function, ctx))
        return;
    }
  }
}

extern "C" void shunt_enable(const ShuntFn *function, ShuntHooks hooks) noexcept {
  std::lock_guard<std::mutex> lock(control_mutex);
  const ShuntHooks *stored = intern_hooks(hooks);
  // Publish hooks before exposing guard so any caller entering guard sees
  // the matching hook pair.
  __atomic_store_n(function->hooks, stored, __ATOMIC_RELEASE);
  __atomic_store_n(function->enabled, uint8_t{1}, __ATOMIC_RELEASE);
}

extern "C" void shunt_disable(const ShuntFn *function) noexcept {
  std::lock_guard<std::mutex> lock(control_mutex);
  // Only redirect future entries back to body; leave hooks intact so any
  // caller racing into guard still observes a consistent hook pair.
  __atomic_store_n(function->enabled, uint8_t{0}, __ATOMIC_RELEASE);
}
