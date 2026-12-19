#ifndef SHUNT_PLUGIN_H
#define SHUNT_PLUGIN_H

#include "shunt.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHUNT_PLUGIN_ABI_V1 1u

typedef struct ShuntApi {
  uint32_t abi_version;
  uint32_t struct_size;

  const ShuntFn *(*find)(const char *name);
  const ShuntFn *(*find_by_addr)(const void *addr);
  void (*for_each)(ShuntVisitor visitor, void *ctx);

  void (*enable)(const ShuntFn *fn, const ShuntHooks *hooks);
  void (*disable)(const ShuntFn *fn);
  bool (*is_enabled)(const ShuntFn *fn);

  // Register a callback invoked once during normal process exit (LIFO order).
  void (*on_exit)(ShuntExitFn cb, void *ctx);
} ShuntApi;

// Exported by each plugin .so. Return 0 on success; non-zero aborts startup.
typedef int (*ShuntPluginInitFn)(const ShuntApi *shunt, int argc,
                                 const char **argv);

int shunt_plugin_init(const ShuntApi *shunt, int argc, const char **argv);

#ifdef __cplusplus
}
#endif

#endif
