#include <benchmark/benchmark.h>
#include <xray/xray_interface.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" std::uint64_t bench_xray(std::uint64_t) noexcept;
extern "C" const char *bench_xray_compiler() noexcept;

[[clang::xray_never_instrument]]
static void empty_xray_handler(int32_t, XRayEntryType) noexcept {}

[[clang::xray_never_instrument]]
static void BM_XRay(benchmark::State &state) {
  std::uint64_t value = 1;
  for (auto _ : state) {
    value = bench_xray(value);
  }
  benchmark::DoNotOptimize(value);
}

[[clang::xray_never_instrument]]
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
  const bool toggle = mode && std::strcmp(mode, "xray-toggle") == 0;
  if (!mode || (!toggle && std::strcmp(mode, "xray-unhooked") != 0 &&
                std::strcmp(mode, "xray-hooked") != 0)) {
    std::fprintf(stderr, "Usage: %s --shunt-mode=xray-unhooked|xray-hooked|xray-toggle [benchmark options]\n", argv[0]);
    return 1;
  }

  __xray_init();
  int32_t id = 0;
  for (size_t i = 1; i <= __xray_max_function_id(); ++i) {
    if (__xray_function_address(i) == reinterpret_cast<uintptr_t>(&bench_xray)) {
      id = i;
      break;
    }
  }
  if (!id || !__xray_set_handler(empty_xray_handler) ||
      __xray_unpatch_function(id) != XRayPatchingStatus::SUCCESS) {
    std::fprintf(stderr, "Failed to prepare bench_xray\n");
    return 1;
  }
  if (toggle) {
    benchmark::RegisterBenchmark(mode, [id](benchmark::State &state) {
      for (auto _ : state) {
        if (__xray_patch_function(id) != XRayPatchingStatus::SUCCESS ||
            __xray_unpatch_function(id) != XRayPatchingStatus::SUCCESS) {
          state.SkipWithError("XRay toggle failed");
          break;
        }
      }
    })->Unit(benchmark::kNanosecond);
  } else {
    if (std::strcmp(mode, "xray-hooked") == 0 &&
        __xray_patch_function(id) != XRayPatchingStatus::SUCCESS) {
      std::fprintf(stderr, "Failed to patch bench_xray\n");
      return 1;
    }
    benchmark::RegisterBenchmark(mode, &BM_XRay)->Unit(benchmark::kNanosecond);
  }

  benchmark::AddCustomContext("shunt_mode", mode);
  benchmark::AddCustomContext("hook_backend", "xray-empty");
  benchmark::AddCustomContext("target_compiler", bench_xray_compiler());
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv))
    return 1;
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
}
