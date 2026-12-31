#include "shunt.h"
#include <benchmark/benchmark.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
std::uint64_t bench_plain(std::uint64_t) noexcept;
std::uint64_t bench_controlled(std::uint64_t) noexcept;
const char *bench_target_compiler() noexcept;
std::uintptr_t bench_empty_enter(void *) noexcept;
void bench_empty_leave(void *, std::uintptr_t) noexcept;
}

static const ShuntHooks kEmptyHooks{bench_empty_enter, bench_empty_leave, nullptr};

template <auto Target>
static void BM_Call(benchmark::State &state) {
  std::uint64_t value = 1;
  for (auto _ : state) {
    value = Target(value);
  }
  benchmark::DoNotOptimize(value);
}

int main(int argc, char **argv) {
  const char *mode = nullptr;
  int remaining = 1;
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--shunt-mode=", 13) == 0) {
      mode = argv[i] + 13;
    } else {
      argv[remaining++] = argv[i];
    }
  }
  argc = remaining;
  argv[argc] = nullptr;
  const bool toggle = mode && std::strcmp(mode, "toggle") == 0;
  if (!mode || (!toggle && std::strcmp(mode, "baseline") != 0 &&
                std::strcmp(mode, "unhooked") != 0 &&
                std::strcmp(mode, "hooked") != 0)) {
    std::fprintf(stderr, "Usage: %s --shunt-mode=baseline|unhooked|hooked|toggle [benchmark options]\n", argv[0]);
    return 1;
  }
  const ShuntFn *function = shunt_find("bench_controlled");
  if (!function || shunt_find("bench_plain")) {
    std::fprintf(stderr, "Expected bench_controlled (and not bench_plain) to be registered\n");
    return 1;
  }
  if (toggle || std::strcmp(mode, "hooked") == 0) {
    if (!shunt_attach(function, &kEmptyHooks) || (!toggle && !shunt_enable(function))) {
      std::fprintf(stderr, "Failed to attach/enable bench_controlled\n");
      return 1;
    }
  } else {
    shunt_disable(function);
  }

  auto *loop = std::strcmp(mode, "baseline") == 0 ? &BM_Call<bench_plain>
                                                 : &BM_Call<bench_controlled>;
  if (toggle) {
    benchmark::RegisterBenchmark(mode, [function](benchmark::State &state) {
      for (auto _ : state) {
        if (!shunt_enable(function)) {
          state.SkipWithError("Enable failed");
          break;
        }
        shunt_disable(function);
      }
    })->Unit(benchmark::kNanosecond);
  } else {
    benchmark::RegisterBenchmark(mode, loop)->Unit(benchmark::kNanosecond);
  }
  benchmark::AddCustomContext("shunt_mode", mode);
  benchmark::AddCustomContext("hook_backend", "empty");
  benchmark::AddCustomContext("target_compiler", bench_target_compiler());
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv))
    return 1;
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
}
