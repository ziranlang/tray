#ifndef ZIRAN_TRAY_COMMANDS_H
#define ZIRAN_TRAY_COMMANDS_H

enum {
  TRAY_VERSION = 1,
  TRAY_MAX_ITEMS = 256,
  TRAY_MAX_DEPTH = 4,
  TRAY_MAX_ID = 64,
  TRAY_MAX_LABEL = 256,
  TRAY_MAX_TEXT = 1024,
  TRAY_MAX_EVENTS = 64
};

/* Capability bits reported by the provider. */
enum { TRAY_ICON = 1, TRAY_WINDOW = 2 };

/* Flags of one entry in the flattened menu. */
enum {
  TRAY_ITEM_ENABLED = 1,
  TRAY_ITEM_CHECKMARK = 2,
  TRAY_ITEM_RADIO = 4,
  TRAY_ITEM_CHECKED = 8,
  TRAY_ITEM_SEPARATOR = 16
};

enum { TRAY_PASSIVE, TRAY_ACTIVE, TRAY_ATTENTION };

enum { TRAY_EVENT_ACTIVATE, TRAY_EVENT_MENU };

typedef enum {
  TRAY_CAPABILITIES,
  TRAY_SHOW,
  TRAY_HIDE,
  TRAY_EVENTS,
  TRAY_WINDOW_VISIBLE,
  TRAY_SECONDARY_SHOW,
  TRAY_SECONDARY_HIDE,
  TRAY_SECONDARY_EVENTS
} TrayCommand;

/* The version 1 service takes [version, command, payload]. SHOW carries
   [id, title, tooltip, status, icon resource or -1, items], where every item
   is [id, label, parent index or -1, flags] and parents precede children.
   EVENTS answers [visible, [[kind, item id], ...]]. WINDOW_VISIBLE carries a
   boolean. CAPABILITIES answers the capability bits. */
#endif
