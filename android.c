#include "commands.h"
#include "services.h"

/* Android has no notification area for status icons. The service answers
 * capability queries so applications can leave the indicator out; every
 * other request is unsupported. */

static ZxValue call(ZxRuntime *r, void *data, ZxValue request) {
  (void)r;
  (void)data;
  if (request.type == ZX_ARRAY && request.heap->length == 3 &&
      request.heap->items[0].type == ZX_NUMBER &&
      request.heap->items[0].number == TRAY_VERSION &&
      request.heap->items[1].type == ZX_NUMBER &&
      request.heap->items[1].number == TRAY_CAPABILITIES) {
    return zx_number(0);
  }
  return zx_void();
}

void zx_tray_prepare(ZxRuntime *r, void *platform) {
  (void)platform;
  zx_register_value_service(r, "tray", call, NULL, NULL);
}
