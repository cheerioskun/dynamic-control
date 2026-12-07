#include <cstdint>
#ifdef XR
#define ATTR [[clang::xray_always_instrument]]
#define NAME xr_scalar
#else
#define ATTR
#define NAME dc_scalar
#endif
extern "C" ATTR __attribute__((noinline)) uint64_t NAME(uint64_t x) noexcept {
  return x * 3 + 1;
}
