#include "platform.h"
#include "services.h"
#include "windows_shell.h"

static ZxValue status(ZxRuntime *r, const char *error, const char *message) {
  ZxValue result = zx_object(r, NULL, NULL, 0);
  zx_set(r, result, zx_utf8(r, "ok"), zx_boolean(!error));
  if (error) {
    zx_set(r, result, zx_utf8(r, "error"), zx_utf8(r, error));
    zx_set(r, result, zx_utf8(r, "message"), zx_utf8(r, message));
  }
  return result;
}

static int integer(ZxValue value, int low, int high) {
  return value.type == ZX_NUMBER && value.number >= low && value.number <= high &&
         value.number == (int)value.number;
}

static int text(ZxRuntime *r, ZxValue value, WCHAR *wide, int capacity, char *id) {
  if (value.type != ZX_STRING) {
    return 0;
  }
  size_t n = 0;
  char *s = zx_to_utf8_bytes(r, value, &n);
  int ok = s && !memchr(s, 0, n);
  if (ok && id) {
    ok = n <= TRAY_MAX_ID;
    if (ok) {
      memcpy(id, s, n);
      id[n] = 0;
    }
  } else if (ok) {
    ok = n <= TRAY_MAX_TEXT * 4 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s,
                                                       (int)n, wide, capacity - 1) > 0;
    if (!n) {
      wide[0] = 0;
      ok = 1;
    }
  }
  free(s);
  return ok;
}

static int parse(ZxRuntime *r, const ZxValue *fields, Published *state) {
  WCHAR title[2 * TRAY_MAX_LABEL + 1] = {0}, tip[2 * TRAY_MAX_TEXT + 1] = {0};
  char id[TRAY_MAX_ID + 1];
  if (!text(r, fields[0], NULL, 0, id) || !*id ||
      !text(r, fields[1], title, ARRAYSIZE(title), NULL) || !*title ||
      !text(r, fields[2], tip, ARRAYSIZE(tip), NULL)) {
    return 0;
  }
  wcsncpy(state->tip, *tip ? tip : title, ARRAYSIZE(state->tip) - 1);
  if (IS_HIGH_SURROGATE(state->tip[126])) {
    state->tip[126] = 0;
  }
  ZxValue items = fields[5];
  if (items.type != ZX_ARRAY || items.heap->length > TRAY_MAX_ITEMS) {
    return 0;
  }
  state->count = (int)items.heap->length;
  for (int i = 0; i < state->count; i++) {
    ZxValue item = items.heap->items[i];
    if (item.type != ZX_ARRAY || item.heap->length != 4) {
      return 0;
    }
    const ZxValue *p = item.heap->items;
    Entry *e = &state->entries[i];
    if (!text(r, p[0], NULL, 0, e->id) || !integer(p[2], -1, i - 1) ||
        !integer(p[3], 0, TRAY_ITEM_SEPARATOR)) {
      return 0;
    }
    e->flags = (int)p[3].number;
    e->parent = (int)p[2].number;
    if (e->parent >= 0) {
      Entry *parent = &state->entries[e->parent];
      if (parent->flags & TRAY_ITEM_SEPARATOR) {
        return 0;
      }
      e->depth = parent->depth + 1;
    }
    if (e->depth >= TRAY_MAX_DEPTH || (!*e->id && e->flags != TRAY_ITEM_SEPARATOR)) {
      return 0;
    }
  }
  state->menu = CreatePopupMenu();
  if (!state->menu) {
    return 0;
  }
  for (int i = 0; i < state->count; i++) {
    WCHAR label[2 * TRAY_MAX_LABEL + 1] = {0};
    if (!text(r, items.heap->items[i].heap->items[1], label, ARRAYSIZE(label), NULL) ||
        !insert_entry(state, i, label)) {
      return 0;
    }
  }
  if (!integer(fields[4], -1, INT_MAX)) {
    return 0;
  }
  int icon = (int)fields[4].number;
  if (icon < 0) {
    state->icon = CopyIcon(LoadIconW(NULL, MAKEINTRESOURCEW(32512)));
  } else {
    if ((uint32_t)icon >= r->program.resource_count) {
      return 0;
    }
    const ZxResource *res = &r->program.resources[icon];
    state->icon = png_icon(res->bytes, res->length);
  }
  return state->icon != NULL;
}

static ZxValue show(ZxRuntime *r, Tray *tray, ZxValue payload) {
  if (payload.type != ZX_ARRAY || payload.heap->length != 6 ||
      !integer(payload.heap->items[3], TRAY_PASSIVE, TRAY_ATTENTION)) {
    return status(r, "invalid", "Malformed indicator");
  }
  Published *next = calloc(1, sizeof(*next));
  if (!next) {
    return status(r, "unavailable", "Cannot allocate indicator");
  }
  if (!parse(r, payload.heap->items, next)) {
    release_state(next);
    return status(r, "invalid", "Invalid menu or PNG icon");
  }
  if (payload.heap->items[3].number == TRAY_PASSIVE) {
    withdraw(tray);
    release_state(next);
  } else if (!publish(tray, next)) {
    release_state(next);
    return status(r, "unavailable", "Cannot publish notification icon");
  }
  return status(r, NULL, NULL);
}

static ZxValue call(ZxRuntime *r, void *data, ZxValue request) {
  Tray *tray = data;
  if (request.type != ZX_ARRAY || request.heap->length != 3) {
    return zx_void();
  }
  const ZxValue *args = request.heap->items;
  if (!integer(args[0], TRAY_VERSION, TRAY_VERSION) ||
      !integer(args[1], TRAY_CAPABILITIES, TRAY_WINDOW_VISIBLE)) {
    return zx_void();
  }
  switch ((int)args[1].number) {
  case TRAY_CAPABILITIES:
    return zx_number(TRAY_ICON | TRAY_WINDOW);
  case TRAY_SHOW:
    return show(r, tray, args[2]);
  case TRAY_HIDE:
    withdraw(tray);
    return status(r, NULL, NULL);
  case TRAY_EVENTS: {
    ZxValue list = zx_array(r, NULL, 0);
    for (int i = 0; i < tray->count; i++) {
      const char *id = tray->events[(tray->first + i) % TRAY_MAX_EVENTS];
      ZxValue pair[] = {zx_number(*id ? TRAY_EVENT_MENU : TRAY_EVENT_ACTIVATE),
                        zx_utf8(r, id)};
      zx_set(r, list, zx_number(i), zx_array(r, pair, 2));
    }
    tray->count = 0;
    ZxValue reply[] = {zx_boolean(tray->visible), list};
    return zx_array(r, reply, 2);
  }
  case TRAY_WINDOW_VISIBLE:
    if (args[2].type != ZX_BOOLEAN) {
      return status(r, "invalid", "Window visibility is a boolean");
    }
    if (!platform_window_visible(args[2].number != 0)) {
      return status(r, "unsupported", "Cannot change window visibility");
    }
    return status(r, NULL, NULL);
  }
  return zx_void();
}

static void dispose(void *data) {
  Tray *tray = data;
  withdraw(tray);
  if (tray->receiver) {
    DestroyWindow(tray->receiver);
  }
  free(tray);
}

void zx_tray_prepare(ZxRuntime *r, void *platform) {
  (void)platform;
  Tray *tray = calloc(1, sizeof(*tray));
  if (!tray) {
    zx_error("tray: cannot allocate provider");
  }
  zx_register_value_service(r, "tray", call, tray, dispose);
}
