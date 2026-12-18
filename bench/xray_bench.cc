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
    benchmark::DoNotOptimize(value);
  }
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
  if (!mode || (std::strcmp(mode, "xray-unhooked") != 0 &&
                std::strcmp(mode, "xray-hooked") != 0)) {
    std::fprintf(stderr, "Usage: %s --shunt-mode=xray-unhooked|xray-hooked [benchmark options]\n", argv[0]);
    return 1;
  }

  if (std::strcmp(mode, "xray-hooked") == 0) {
    if (__xray_set_handler(empty_xray_handler) == 0) {
      std::fprintf(stderr, "Failed to install XRay handler\n");
      return 1;
    }
    if (__xray_patch() != XRayPatchingStatus::SUCCESS) {
      std::fprintf(stderr, "Failed to patch XRay sleds\n");
      return 1;
    }
  } else {
    if (__xray_unpatch() != XRayPatchingStatus::SUCCESS) {
      std::fprintf(stderr, "Failed to unpatch XRay sleds\n");
      return 1;
    }
  }

  benchmark::RegisterBenchmark(mode, &BM_XRay)->Unit(benchmark::kNanosecond);
  benchmark::AddCustomContext("shunt_mode", mode);
  benchmark::AddCustomContext("hook_backend", "xray-empty");
  benchmark::AddCustomContext("target_compiler", bench_xray_compiler());
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv))
    return 1;
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
}
