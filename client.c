#include "commands.h"
#include <ziran_value.h>

static zx_value failure_text(const char *code, zx_value message) {
  zx_value reply = zxv_object();
  zxv_set(reply, zxv_string("ok"), zxv_boolean(0));
  zxv_set(reply, zxv_string("error"), zxv_string(code));
  zxv_set(reply, zxv_string("message"), message);
  return reply;
}

static zx_value failure(const char *code, const char *message) {
  return failure_text(code, zxv_string(message));
}

static zx_value success(void) {
  zx_value reply = zxv_object();
  zxv_set(reply, zxv_string("ok"), zxv_boolean(1));
  return reply;
}

static int object(zx_value value) {
  return zxv_equal(zxv_typeof(value), zxv_string("object")) &&
         !zxv_equal(value, zxv_null()) && !zxv_is_array(value);
}

static int text(zx_value value, int min, int max) {
  return zxv_is_string(value) && zxv_length(value) >= min && zxv_length(value) <= max &&
         zxv_as_number(zxv_method1(value, "indexOf", zxv_char(0))) < 0;
}

static int absent(zx_value value) {
  return zxv_equal(value, zxv_undefined());
}

static int flag(zx_value value) {
  return zxv_equal(value, zxv_boolean(1)) || zxv_equal(value, zxv_boolean(0));
}

static int identifier(zx_value value) {
  if (!text(value, 1, TRAY_MAX_ID)) {
    return 0;
  }
  for (int i = 0; i < zxv_length(value); i++) {
    int c = zxv_char_code(value, i);
    int letter = c >= 'a' && c <= 'z';
    int digit = c >= '0' && c <= '9';
    if (!letter && !(i > 0 && (digit || c == '-' || c == '.' || c == '_'))) {
      return 0;
    }
  }
  return 1;
}

static zx_value reply_failure(zx_value reply, const char *fallback) {
  if (absent(reply)) {
    return failure("unsupported", "The tray is not supported on this host");
  }
  if (!object(reply)) {
    return failure("protocol", fallback);
  }
  zx_value ok = zxv_get(reply, zxv_string("ok"));
  if (zxv_equal(ok, zxv_boolean(1))) {
    return success();
  }
  if (zxv_equal(ok, zxv_boolean(0)) &&
      zxv_is_string(zxv_get(reply, zxv_string("error"))) &&
      zxv_is_string(zxv_get(reply, zxv_string("message")))) {
    return reply;
  }
  return failure("protocol", fallback);
}

static zx_value call(int command, zx_value payload) {
  zx_value message = zxv_array();
  zxv_set(message, zxv_number(0), zxv_number(TRAY_VERSION));
  zxv_set(message, zxv_number(1), zxv_number(command));
  zxv_set(message, zxv_number(2), payload);
  return zxv_call1(zxv_value_service("tray"), message);
}

/* Appends ITEMS below PARENT to the flattened list; returns 0 for an invalid
   menu, which leaves the reason in ERROR. */
static int flatten(zx_value items, int parent, int depth, zx_value list, zx_value ids,
                   zx_value error) {
  if (!zxv_is_array(items)) {
    zxv_set(error, zxv_number(0), zxv_string("A menu must be an array of items"));
    return 0;
  }
  if (depth > TRAY_MAX_DEPTH) {
    zxv_set(error, zxv_number(0), zxv_string("The menu is nested too deeply"));
    return 0;
  }
  for (int i = 0; i < zxv_length(items); i++) {
    zx_value item = zxv_get(items, zxv_number(i));
    if (!object(item)) {
      zxv_set(error, zxv_number(0), zxv_string("Every menu item must be an object"));
      return 0;
    }
    if (zxv_length(list) >= TRAY_MAX_ITEMS) {
      zxv_set(error, zxv_number(0), zxv_string("The menu has too many items"));
      return 0;
    }
    zx_value entry = zxv_array();
    int index = zxv_length(list);
    if (zxv_equal(zxv_get(item, zxv_string("separator")), zxv_boolean(1))) {
      zxv_set(entry, zxv_number(0), zxv_string(""));
      zxv_set(entry, zxv_number(1), zxv_string(""));
      zxv_set(entry, zxv_number(2), zxv_number(parent));
      zxv_set(entry, zxv_number(3), zxv_number(TRAY_ITEM_SEPARATOR));
      zxv_set(list, zxv_number(index), entry);
      continue;
    }
    zx_value id = zxv_get(item, zxv_string("id"));
    zx_value label = zxv_get(item, zxv_string("label"));
    zx_value enabled = zxv_get(item, zxv_string("enabled"));
    zx_value checked = zxv_get(item, zxv_string("checked"));
    zx_value toggle = zxv_get(item, zxv_string("toggle"));
    zx_value children = zxv_get(item, zxv_string("children"));
    if (!identifier(id)) {
      zxv_set(error, zxv_number(0),
              zxv_string("Menu item IDs are short lowercase identifiers"));
      return 0;
    }
    if (zxv_truth(zxv_method1(ids, "has", id))) {
      zxv_set(error, zxv_number(0), zxv_string("Menu item IDs must be unique"));
      return 0;
    }
    zxv_method1(ids, "add", id);
    if (!text(label, 1, TRAY_MAX_LABEL)) {
      zxv_set(error, zxv_number(0), zxv_string("Menu items need a label"));
      return 0;
    }
    if ((!absent(enabled) && !flag(enabled)) || (!absent(checked) && !flag(checked))) {
      zxv_set(error, zxv_number(0), zxv_string("Menu item states must be booleans"));
      return 0;
    }
    int flags = zxv_equal(enabled, zxv_boolean(0)) ? 0 : TRAY_ITEM_ENABLED;
    if (zxv_equal(toggle, zxv_string("check"))) {
      flags |= TRAY_ITEM_CHECKMARK;
    } else if (zxv_equal(toggle, zxv_string("radio"))) {
      flags |= TRAY_ITEM_RADIO;
    } else if (!absent(toggle)) {
      zxv_set(error, zxv_number(0), zxv_string("A menu toggle is check or radio"));
      return 0;
    }
    if (zxv_equal(checked, zxv_boolean(1))) {
      if (!(flags & (TRAY_ITEM_CHECKMARK | TRAY_ITEM_RADIO))) {
        zxv_set(error, zxv_number(0), zxv_string("Only toggle items can be checked"));
        return 0;
      }
      flags |= TRAY_ITEM_CHECKED;
    }
    zxv_set(entry, zxv_number(0), id);
    zxv_set(entry, zxv_number(1), label);
    zxv_set(entry, zxv_number(2), zxv_number(parent));
    zxv_set(entry, zxv_number(3), zxv_number(flags));
    zxv_set(list, zxv_number(index), entry);
    if (!absent(children) && !flatten(children, index, depth + 1, list, ids, error)) {
      return 0;
    }
  }
  return 1;
}

zx_value tray_capabilities(void) {
  zx_value reply = call(TRAY_CAPABILITIES, zxv_undefined());
  int bits = zxv_is_number(reply) ? (int)zxv_as_number(reply) : 0;
  zx_value result = zxv_object();
  zxv_set(result, zxv_string("ok"), zxv_boolean(1));
  zxv_set(result, zxv_string("icon"), zxv_boolean((bits & TRAY_ICON) != 0));
  zxv_set(result, zxv_string("window"), zxv_boolean((bits & TRAY_WINDOW) != 0));
  return result;
}

static zx_value publish(zx_value indicator, int command) {
  if (!object(indicator)) {
    return failure("invalid", "Expected a tray indicator");
  }
  zx_value id = zxv_get(indicator, zxv_string("id"));
  zx_value title = zxv_get(indicator, zxv_string("title"));
  zx_value tooltip = zxv_get(indicator, zxv_string("tooltip"));
  zx_value status = zxv_get(indicator, zxv_string("status"));
  zx_value icon = zxv_get(indicator, zxv_string("icon"));
  if (!identifier(id)) {
    return failure("invalid", "The indicator ID is a short lowercase identifier");
  }
  if (!text(title, 1, TRAY_MAX_LABEL)) {
    return failure("invalid", "The indicator needs a title");
  }
  if (absent(tooltip)) {
    tooltip = zxv_string("");
  } else if (!text(tooltip, 0, TRAY_MAX_TEXT)) {
    return failure("invalid", "Invalid tooltip");
  }
  int state = TRAY_ACTIVE;
  if (zxv_equal(status, zxv_string("passive"))) {
    state = TRAY_PASSIVE;
  } else if (zxv_equal(status, zxv_string("attention"))) {
    state = TRAY_ATTENTION;
  } else if (!absent(status) && !zxv_equal(status, zxv_string("active"))) {
    return failure("invalid", "The status is passive, active or attention");
  }
  zx_value resource = zxv_number(-1);
  if (!absent(icon)) {
    resource = object(icon) ? zxv_get(icon, zxv_string("__ziranResource")) : icon;
    if (!zxv_is_number(resource) || zxv_as_number(resource) < 0 ||
        zxv_as_number(resource) != (int)zxv_as_number(resource)) {
      return failure("invalid", "The icon must be an image resource");
    }
  }
  zx_value items = zxv_array();
  zx_value error = zxv_array();
  if (!flatten(zxv_get(indicator, zxv_string("menu")), -1, 1, items,
               zxv_new_set(zxv_array()), error)) {
    return failure_text("invalid", zxv_get(error, zxv_number(0)));
  }
  zx_value payload = zxv_array();
  zxv_set(payload, zxv_number(0), id);
  zxv_set(payload, zxv_number(1), title);
  zxv_set(payload, zxv_number(2), tooltip);
  zxv_set(payload, zxv_number(3), zxv_number(state));
  zxv_set(payload, zxv_number(4), resource);
  zxv_set(payload, zxv_number(5), items);
  return reply_failure(call(command, payload), "Invalid tray response");
}

zx_value tray_show(zx_value indicator) {
  return publish(indicator, TRAY_SHOW);
}

zx_value tray_secondary_show(zx_value indicator) {
  return publish(indicator, TRAY_SECONDARY_SHOW);
}

zx_value tray_secondary_hide(void) {
  return reply_failure(call(TRAY_SECONDARY_HIDE, zxv_undefined()),
                       "Invalid tray response");
}

zx_value tray_hide(void) {
  return reply_failure(call(TRAY_HIDE, zxv_undefined()), "Invalid tray response");
}

zx_value tray_window(zx_value visible) {
  if (!flag(visible)) {
    return failure("invalid", "Window visibility is a boolean");
  }
  return reply_failure(call(TRAY_WINDOW_VISIBLE, visible), "Invalid window response");
}

static zx_value read_events(int command) {
  zx_value reply = call(command, zxv_undefined());
  if (absent(reply)) {
    return failure("unsupported", "The tray is not supported on this host");
  }
  if (object(reply)) {
    return reply_failure(reply, "Invalid tray events");
  }
  if (!zxv_is_array(reply) || zxv_length(reply) != 2 ||
      !flag(zxv_get(reply, zxv_number(0))) ||
      !zxv_is_array(zxv_get(reply, zxv_number(1)))) {
    return failure("protocol", "Invalid tray events");
  }
  zx_value raw = zxv_get(reply, zxv_number(1));
  zx_value events = zxv_array();
  for (int i = 0; i < zxv_length(raw) && i < TRAY_MAX_EVENTS; i++) {
    zx_value pair = zxv_get(raw, zxv_number(i));
    if (!zxv_is_array(pair) || zxv_length(pair) != 2) {
      return failure("protocol", "Invalid tray event");
    }
    zx_value kind = zxv_get(pair, zxv_number(0));
    zx_value event = zxv_object();
    if (zxv_equal(kind, zxv_number(TRAY_EVENT_ACTIVATE))) {
      zxv_set(event, zxv_string("type"), zxv_string("activate"));
    } else if (zxv_equal(kind, zxv_number(TRAY_EVENT_MENU)) &&
               identifier(zxv_get(pair, zxv_number(1)))) {
      zxv_set(event, zxv_string("type"), zxv_string("menu"));
      zxv_set(event, zxv_string("id"), zxv_get(pair, zxv_number(1)));
    } else {
      return failure("protocol", "Invalid tray event");
    }
    zxv_set(events, zxv_number(zxv_length(events)), event);
  }
  zx_value result = zxv_object();
  zxv_set(result, zxv_string("ok"), zxv_boolean(1));
  zxv_set(result, zxv_string("visible"), zxv_get(reply, zxv_number(0)));
  zxv_set(result, zxv_string("events"), events);
  return result;
}

zx_value tray_events(void) {
  return read_events(TRAY_EVENTS);
}

zx_value tray_secondary_events(void) {
  return read_events(TRAY_SECONDARY_EVENTS);
}
