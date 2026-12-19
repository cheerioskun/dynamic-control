#include "shunt_plugin.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct ExitEntry {
  ShuntExitFn cb;
  void *ctx;
};

std::mutex exit_mutex;
std::vector<ExitEntry> exit_callbacks;
std::once_flag exit_atexit_once;
std::once_flag bootstrap_once;
std::atomic<bool> bootstrapped{false};

void run_exit_callbacks() {
  std::vector<ExitEntry> pending;
  {
    std::lock_guard<std::mutex> lock(exit_mutex);
    pending.swap(exit_callbacks);
  }
  for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
    if (it->cb)
      it->cb(it->ctx);
  }
}

using PluginArgs = std::vector<std::string>;

[[noreturn]] void fail_spec(const char *reason) {
  std::fprintf(stderr, "shunt: malformed SHUNT_PLUGINS: %s\n", reason);
  std::exit(1);
}

bool parse_size_token(std::string_view input, size_t &pos, char delim,
                      size_t &out) {
  if (pos >= input.size())
    return false;
  size_t value = 0;
  size_t digits = 0;
  while (pos < input.size()) {
    char c = input[pos];
    if (c == delim)
      break;
    if (c < '0' || c > '9')
      return false;
    size_t d = static_cast<size_t>(c - '0');
    if (value > (std::numeric_limits<size_t>::max() - d) / 10)
      return false;
    value = value * 10 + d;
    ++digits;
    ++pos;
  }
  if (digits == 0 || pos >= input.size() || input[pos] != delim)
    return false;
  ++pos; // consume delim
  out = value;
  return true;
}

// Length-prefixed wire format:
//   v1:<argc>:<len>:<arg0><len>:<arg1>...;<argc2>:<len>:<arg0>...
std::vector<PluginArgs> parse_v1_plugins(std::string_view spec) {
  std::vector<PluginArgs> result;
  size_t pos = 3; // skip "v1:"
  if (pos >= spec.size())
    fail_spec("empty v1 payload");

  while (pos < spec.size()) {
    size_t argc = 0;
    if (!parse_size_token(spec, pos, ':', argc))
      fail_spec("invalid argc field");
    if (argc == 0 || argc > static_cast<size_t>(std::numeric_limits<int>::max()))
      fail_spec("argc out of range");

    PluginArgs args;
    args.reserve(argc);
    for (size_t i = 0; i < argc; ++i) {
      size_t len = 0;
      if (!parse_size_token(spec, pos, ':', len))
        fail_spec("invalid argument length field");
      if (len > spec.size() - pos)
        fail_spec("argument length exceeds remaining input");
      args.emplace_back(spec.substr(pos, len));
      pos += len;
    }
    if (args[0].empty())
      fail_spec("empty plugin path");
    result.push_back(std::move(args));

    if (pos < spec.size()) {
      if (spec[pos] != ';')
        fail_spec("expected ';' between plugin entries");
      ++pos;
      if (pos >= spec.size())
        fail_spec("trailing ';' with no plugin entry");
    }
  }
  return result;
}

bool is_ascii_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
         c == '\f';
}

// Simple shorthand: semicolon-separated entries split on ASCII whitespace.
std::vector<PluginArgs> parse_shorthand_plugins(std::string_view spec) {
  std::vector<PluginArgs> result;
  size_t start = 0;
  while (start <= spec.size()) {
    size_t semi = spec.find(';', start);
    std::string_view entry = (semi == std::string_view::npos)
                                 ? spec.substr(start)
                                 : spec.substr(start, semi - start);
    PluginArgs args;
    size_t i = 0;
    while (i < entry.size()) {
      while (i < entry.size() && is_ascii_space(entry[i]))
        ++i;
      if (i >= entry.size())
        break;
      size_t tok_start = i;
      while (i < entry.size() && !is_ascii_space(entry[i]))
        ++i;
      args.emplace_back(entry.substr(tok_start, i - tok_start));
    }
    if (!args.empty())
      result.push_back(std::move(args));
    if (semi == std::string_view::npos)
      break;
    start = semi + 1;
  }
  return result;
}

std::vector<PluginArgs> parse_plugins(std::string_view spec) {
  if (spec.substr(0, 3) == "v1:")
    return parse_v1_plugins(spec);
  return parse_shorthand_plugins(spec);
}

void run_bootstrap() {
  bootstrapped.store(true, std::memory_order_relaxed);
  const char *env = std::getenv("SHUNT_PLUGINS");
  if (!env || !*env)
    return;

  std::string spec(env);
  unsetenv("SHUNT_PLUGINS");

  std::vector<PluginArgs> plugins = parse_plugins(spec);
  if (plugins.empty())
    return;

  static const ShuntApi kApi = {
      SHUNT_PLUGIN_ABI_V1,
      static_cast<uint32_t>(sizeof(ShuntApi)),
      shunt_find,
      shunt_find_by_addr,
      shunt_for_each,
      shunt_enable,
      shunt_disable,
      shunt_is_enabled,
      shunt_on_exit,
  };

  for (const PluginArgs &args : plugins) {
    const std::string &path = args[0];
    void *handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
      std::fprintf(stderr, "shunt: dlopen(%s) failed: %s\n", path.c_str(),
                   dlerror());
      std::exit(1);
    }
    dlerror(); // clear stale error
    void *sym = dlsym(handle, "shunt_plugin_init");
    const char *err = dlerror();
    if (err || !sym) {
      std::fprintf(stderr, "shunt: dlsym(shunt_plugin_init) in %s failed: %s\n",
                   path.c_str(), err ? err : "symbol is null");
      std::exit(1);
    }
    auto init = reinterpret_cast<ShuntPluginInitFn>(sym);

    std::vector<const char *> argv_ptrs;
    argv_ptrs.reserve(args.size() + 1);
    for (const std::string &arg : args)
      argv_ptrs.push_back(arg.c_str());
    argv_ptrs.push_back(nullptr);

    int rc = init(&kApi, static_cast<int>(args.size()), argv_ptrs.data());
    if (rc != 0) {
      std::fprintf(stderr, "shunt: plugin '%s' init failed (exit %d)\n",
                   path.c_str(), rc);
      std::exit(rc);
    }
  }
}

__attribute__((destructor)) static void check_unprepared_main() {
  if (!bootstrapped.load(std::memory_order_relaxed)) {
    const char *env = std::getenv("SHUNT_PLUGINS");
    if (env && *env) {
      std::fprintf(stderr,
                   "shunt: warning: SHUNT_PLUGINS was set, but main() was "
                   "not prepared (compile the TU defining main with "
                   "ShuntPlugin.so or call shunt_bootstrap()).\n");
    }
  }
}

} // namespace

extern "C" void shunt_on_exit(ShuntExitFn cb, void *ctx) noexcept {
  if (!cb)
    return;
  std::call_once(exit_atexit_once, [] { std::atexit(run_exit_callbacks); });
  std::lock_guard<std::mutex> lock(exit_mutex);
  exit_callbacks.push_back(ExitEntry{cb, ctx});
}

extern "C" void __shunt_bootstrap(void) noexcept {
  std::call_once(bootstrap_once, run_bootstrap);
}

extern "C" void shunt_bootstrap(void) noexcept { __shunt_bootstrap(); }
