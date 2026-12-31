#include "shunt.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

struct ShedException {
  int code;
};

int g_raii_destroyed = 0;
int g_inner_body_runs = 0;

extern "C" uint64_t eh_inner(uint64_t x, bool should_throw);
extern "C" void eh_void_throw(bool should_throw);
extern "C" uint64_t eh_outer(uint64_t x, bool should_throw);

struct HookCounters {
  uint64_t tag = 0;
  int acq = 0;
  int rel = 0;
  uint64_t acq_sum = 0;
  uint64_t rel_sum = 0;
  int bad_tokens = 0;
  bool shed = false;
};

static uintptr_t hook_acq(void *ctx) {
  auto *c = static_cast<HookCounters *>(ctx);
  if (c->shed)
    throw ShedException{429};
  uintptr_t tok = static_cast<uintptr_t>(c->tag | static_cast<uint64_t>(++c->acq));
  c->acq_sum += tok;
  return tok;
}

static void hook_rel(void *ctx, uintptr_t tok) noexcept {
  auto *c = static_cast<HookCounters *>(ctx);
  if ((tok & 0xffff000000000000ULL) != c->tag)
    ++c->bad_tokens;
  c->rel_sum += tok;
  ++c->rel;
}

static void check(bool ok) {
  if (!ok)
    std::abort();
}

int main() {
  const ShuntFn *fn_inner = shunt_find("eh_inner");
  const ShuntFn *fn_outer = shunt_find("eh_outer");
  const ShuntFn *fn_void = shunt_find("eh_void_throw");
  check(fn_inner && fn_outer && fn_void);
  check(shunt_can_throw(fn_inner) && shunt_can_throw(fn_outer) &&
        shunt_can_throw(fn_void));

  // 1) Disabled throwing function unwinds cleanly via fast musttail.
  bool caught = false;
  try {
    eh_outer(10, true);
  } catch (const std::runtime_error &e) {
    caught = std::strcmp(e.what(), "body_boom") == 0;
  }
  check(caught && g_raii_destroyed == 2 && g_inner_body_runs == 1);

  // 2) Enabled outer + inner: normal return runs paired hooks.
  HookCounters oc{0x1111000000000000ULL}, ic{0x2222000000000000ULL},
      vc{0x3333000000000000ULL};
  const ShuntHooks hooks_outer{hook_acq, hook_rel, &oc};
  const ShuntHooks hooks_inner{hook_acq, hook_rel, &ic};
  const ShuntHooks hooks_void{hook_acq, hook_rel, &vc};
  check(shunt_attach(fn_outer, &hooks_outer) && shunt_enable(fn_outer));
  check(shunt_attach(fn_inner, &hooks_inner) && shunt_enable(fn_inner));
  check(shunt_attach(fn_void, &hooks_void) && shunt_enable(fn_void));
  (void)eh_outer(10, false);
  check(oc.acq == 1 && oc.rel == 1 && ic.acq == 1 && ic.rel == 1);
  check(oc.acq_sum == oc.rel_sum && oc.bad_tokens == 0);
  check(ic.acq_sum == ic.rel_sum && ic.bad_tokens == 0);

  // 3) Enabled outer + inner: inner body throws -> both release via lpad with exact tokens.
  caught = false;
  try {
    eh_outer(10, true);
  } catch (const std::runtime_error &e) {
    caught = std::strcmp(e.what(), "body_boom") == 0;
  }
  check(caught && oc.acq == 2 && oc.rel == 2 && ic.acq == 2 && ic.rel == 2);
  check(oc.acq_sum == oc.rel_sum && oc.bad_tokens == 0);
  check(ic.acq_sum == ic.rel_sum && ic.bad_tokens == 0);

  // 4) Void throwing function releases via lpad with exact token.
  caught = false;
  try {
    eh_void_throw(true);
  } catch (const std::runtime_error &e) {
    caught = std::strcmp(e.what(), "void_boom") == 0;
  }
  check(caught && vc.acq == 1 && vc.rel == 1);
  check(vc.acq_sum == vc.rel_sum && vc.bad_tokens == 0);

  // 5) inner acquire throws ShedException -> inner skips body & release,
  //    outer landingpad still releases outer with its exact token!
  ic.shed = true;
  int body_before = g_inner_body_runs;
  int raii_before = g_raii_destroyed;
  int shed_code = 0;
  try {
    eh_outer(10, false);
  } catch (const ShedException &s) {
    shed_code = s.code;
  }
  check(shed_code == 429);
  check(g_inner_body_runs == body_before);
  check(g_raii_destroyed == raii_before + 1); // outer RaiiGuard only
  check(ic.acq == 2 && ic.rel == 2);          // inner neither acq nor rel
  check(oc.acq == 3 && oc.rel == 3);          // outer released cleanly!
  check(oc.acq_sum == oc.rel_sum && oc.bad_tokens == 0);
  check(ic.acq_sum == ic.rel_sum && ic.bad_tokens == 0);
  return 0;
}
