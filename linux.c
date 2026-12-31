#define _GNU_SOURCE 1
#include "commands.h"
#include "platform.h"
#include "services.h"
#include <errno.h>
#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The provider serves one StatusNotifierItem and its com.canonical.dbusmenu
 * menu from a private session-bus connection. A worker thread owns that
 * connection and its GLib main context; the UI thread replaces the published
 * state under the lock and receives activations through a pipe that wakes the
 * UI loop. */

#define ITEM_PATH "/StatusNotifierItem"
#define MENU_PATH "/MenuBar"
#define WATCHER_NAME "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"

static const int icon_sizes[] = {16, 22, 24, 32, 48, 64};

static const char introspection[] =
    "<node>"
    " <interface name='org.kde.StatusNotifierItem'>"
    "  <property name='Category' type='s' access='read'/>"
    "  <property name='Id' type='s' access='read'/>"
    "  <property name='Title' type='s' access='read'/>"
    "  <property name='Status' type='s' access='read'/>"
    "  <property name='WindowId' type='i' access='read'/>"
    "  <property name='IconName' type='s' access='read'/>"
    "  <property name='IconPixmap' type='a(iiay)' access='read'/>"
    "  <property name='OverlayIconName' type='s' access='read'/>"
    "  <property name='OverlayIconPixmap' type='a(iiay)' access='read'/>"
    "  <property name='AttentionIconName' type='s' access='read'/>"
    "  <property name='AttentionIconPixmap' type='a(iiay)' access='read'/>"
    "  <property name='AttentionMovieName' type='s' access='read'/>"
    "  <property name='IconThemePath' type='s' access='read'/>"
    "  <property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "  <property name='ItemIsMenu' type='b' access='read'/>"
    "  <property name='Menu' type='o' access='read'/>"
    "  <method name='ContextMenu'><arg name='x' type='i' direction='in'/>"
    "   <arg name='y' type='i' direction='in'/></method>"
    "  <method name='Activate'><arg name='x' type='i' direction='in'/>"
    "   <arg name='y' type='i' direction='in'/></method>"
    "  <method name='SecondaryActivate'><arg name='x' type='i' direction='in'/>"
    "   <arg name='y' type='i' direction='in'/></method>"
    "  <method name='Scroll'><arg name='delta' type='i' direction='in'/>"
    "   <arg name='orientation' type='s' direction='in'/></method>"
    "  <signal name='NewTitle'/>"
    "  <signal name='NewIcon'/>"
    "  <signal name='NewAttentionIcon'/>"
    "  <signal name='NewOverlayIcon'/>"
    "  <signal name='NewToolTip'/>"
    "  <signal name='NewStatus'><arg name='status' type='s'/></signal>"
    " </interface>"
    " <interface name='com.canonical.dbusmenu'>"
    "  <property name='Version' type='u' access='read'/>"
    "  <property name='TextDirection' type='s' access='read'/>"
    "  <property name='Status' type='s' access='read'/>"
    "  <property name='IconThemePath' type='as' access='read'/>"
    "  <method name='GetLayout'>"
    "   <arg name='parentId' type='i' direction='in'/>"
    "   <arg name='recursionDepth' type='i' direction='in'/>"
    "   <arg name='propertyNames' type='as' direction='in'/>"
    "   <arg name='revision' type='u' direction='out'/>"
    "   <arg name='layout' type='(ia{sv}av)' direction='out'/>"
    "  </method>"
    "  <method name='GetGroupProperties'>"
    "   <arg name='ids' type='ai' direction='in'/>"
    "   <arg name='propertyNames' type='as' direction='in'/>"
    "   <arg name='properties' type='a(ia{sv})' direction='out'/>"
    "  </method>"
    "  <method name='GetProperty'>"
    "   <arg name='id' type='i' direction='in'/>"
    "   <arg name='name' type='s' direction='in'/>"
    "   <arg name='value' type='v' direction='out'/>"
    "  </method>"
    "  <method name='Event'>"
    "   <arg name='id' type='i' direction='in'/>"
    "   <arg name='eventId' type='s' direction='in'/>"
    "   <arg name='data' type='v' direction='in'/>"
    "   <arg name='timestamp' type='u' direction='in'/>"
    "  </method>"
    "  <method name='EventGroup'>"
    "   <arg name='events' type='a(isvu)' direction='in'/>"
    "   <arg name='idErrors' type='ai' direction='out'/>"
    "  </method>"
    "  <method name='AboutToShow'>"
    "   <arg name='id' type='i' direction='in'/>"
    "   <arg name='needUpdate' type='b' direction='out'/>"
    "  </method>"
    "  <method name='AboutToShowGroup'>"
    "   <arg name='ids' type='ai' direction='in'/>"
    "   <arg name='updatesNeeded' type='ai' direction='out'/>"
    "   <arg name='idErrors' type='ai' direction='out'/>"
    "  </method>"
    "  <signal name='ItemsPropertiesUpdated'>"
    "   <arg name='updatedProps' type='a(ia{sv})'/>"
    "   <arg name='removedProps' type='a(ias)'/>"
    "  </signal>"
    "  <signal name='LayoutUpdated'>"
    "   <arg name='revision' type='u'/>"
    "   <arg name='parent' type='i'/>"
    "  </signal>"
    "  <signal name='ItemActivationRequested'>"
    "   <arg name='id' type='i'/>"
    "   <arg name='timestamp' type='u'/>"
    "  </signal>"
    " </interface>"
    "</node>";

typedef struct {
  char *id;
  char *label;
  int parent;
  int flags;
  int children;
} MenuItem;

typedef struct {
  char *id;
  char *title;
  char *tooltip;
  int status;
  int icon;
  GVariant *pixmaps;
  MenuItem *items;
  int count;
} Published;

typedef struct {
  int kind;
  char *id;
} Activation;

typedef struct Tray {
  struct Tray *secondary;
  ZxRuntime *runtime;
  GMutex lock;
  GCond ready_signal;
  Published state;
  guint revision;
  GArray *events;
  int visible;
  int pipe[2];
  int woken;

  GThread *thread;
  GMainContext *context;
  GMainLoop *loop;
  int ready, failed;
  char failure[256];

  /* Owned by the worker thread. */
  GDBusConnection *bus;
  GDBusNodeInfo *node;
  guint item_object, menu_object, owner, watcher, host_added, host_removed;
  int named, watched, registered;
  char name[96];
} Tray;

static ZxValue status(ZxRuntime *r, const char *error, const char *message) {
  ZxValue result = zx_object(r, NULL, NULL, 0);
  zx_set(r, result, zx_utf8(r, "ok"), zx_boolean(!error));
  if (error) {
    zx_set(r, result, zx_utf8(r, "error"), zx_utf8(r, error));
    zx_set(r, result, zx_utf8(r, "message"), zx_utf8(r, message));
  }
  return result;
}

static void clear_published(Published *state) {
  for (int i = 0; i < state->count; i++) {
    g_free(state->items[i].id);
    g_free(state->items[i].label);
  }
  g_free(state->items);
  g_free(state->id);
  g_free(state->title);
  g_free(state->tooltip);
  if (state->pixmaps) {
    g_variant_unref(state->pixmaps);
  }
  memset(state, 0, sizeof *state);
  state->icon = -1;
}

static void wake_ui(Tray *tray) {
  char byte = 1;
  while (write(tray->pipe[1], &byte, 1) < 0 && errno == EINTR) {
  }
}

static void push_event(Tray *tray, int kind, const char *id) {
  g_mutex_lock(&tray->lock);
  if (tray->events->len >= TRAY_MAX_EVENTS) {
    Activation *oldest = &g_array_index(tray->events, Activation, 0);
    g_free(oldest->id);
    g_array_remove_index(tray->events, 0);
  }
  Activation event = {kind, g_strdup(id ? id : "")};
  g_array_append_val(tray->events, event);
  g_mutex_unlock(&tray->lock);
  wake_ui(tray);
}

static void set_visible(Tray *tray, int visible) {
  g_mutex_lock(&tray->lock);
  int changed = tray->visible != visible;
  tray->visible = visible;
  g_mutex_unlock(&tray->lock);
  if (changed) {
    wake_ui(tray);
  }
}

/* Pixmaps are ARGB32 in network byte order, one entry per offered size. */
static GVariant *decode_icon(const ZxResource *resource) {
  GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
  GError *error = NULL;
  if (!gdk_pixbuf_loader_write(loader, resource->bytes, resource->length, &error) ||
      !gdk_pixbuf_loader_close(loader, &error)) {
    g_clear_error(&error);
    g_object_unref(loader);
    return NULL;
  }
  GdkPixbuf *source = gdk_pixbuf_loader_get_pixbuf(loader);
  if (!source) {
    g_object_unref(loader);
    return NULL;
  }
  GVariantBuilder sizes;
  g_variant_builder_init(&sizes, G_VARIANT_TYPE("a(iiay)"));
  for (size_t s = 0; s < G_N_ELEMENTS(icon_sizes); s++) {
    int size = icon_sizes[s];
    GdkPixbuf *scaled = gdk_pixbuf_scale_simple(source, size, size, GDK_INTERP_HYPER);
    if (!scaled) {
      continue;
    }
    GdkPixbuf *rgba = gdk_pixbuf_get_has_alpha(scaled)
                          ? g_object_ref(scaled)
                          : gdk_pixbuf_add_alpha(scaled, FALSE, 0, 0, 0);
    int stride = gdk_pixbuf_get_rowstride(rgba);
    const guchar *pixels = gdk_pixbuf_read_pixels(rgba);
    guchar *argb = g_malloc((gsize)size * size * 4);
    for (int y = 0; y < size; y++) {
      for (int x = 0; x < size; x++) {
        const guchar *in = pixels + y * stride + x * 4;
        guchar *out = argb + ((gsize)y * size + x) * 4;
        out[0] = in[3];
        out[1] = in[0];
        out[2] = in[1];
        out[3] = in[2];
      }
    }
    GVariant *bytes = g_variant_new_from_data(
        G_VARIANT_TYPE("ay"), argb, (gsize)size * size * 4, TRUE, g_free, argb);
    g_variant_builder_add(&sizes, "(ii@ay)", size, size, bytes);
    g_object_unref(rgba);
    g_object_unref(scaled);
  }
  g_object_unref(loader);
  return g_variant_ref_sink(g_variant_builder_end(&sizes));
}

static GVariant *empty_pixmaps(void) {
  return g_variant_new_array(G_VARIANT_TYPE("(iiay)"), NULL, 0);
}

static const char *status_name(int status) {
  return status == TRAY_PASSIVE     ? "Passive"
         : status == TRAY_ATTENTION ? "NeedsAttention"
                                    : "Active";
}

/* Underscores mark mnemonics in dbusmenu labels; keep them literal. */
static GVariant *menu_label(const char *label) {
  GString *text = g_string_new(NULL);
  for (const char *c = label; *c; c++) {
    if (*c == '_') {
      g_string_append_c(text, '_');
    }
    g_string_append_c(text, *c);
  }
  return g_variant_new_take_string(g_string_free(text, FALSE));
}

static GVariant *item_properties(const Published *state, int id) {
  GVariantBuilder properties;
  g_variant_builder_init(&properties, G_VARIANT_TYPE("a{sv}"));
  if (id == 0) {
    g_variant_builder_add(&properties, "{sv}", "children-display",
                          g_variant_new_string("submenu"));
    return g_variant_builder_end(&properties);
  }
  const MenuItem *item = &state->items[id - 1];
  if (item->flags & TRAY_ITEM_SEPARATOR) {
    g_variant_builder_add(&properties, "{sv}", "type",
                          g_variant_new_string("separator"));
    return g_variant_builder_end(&properties);
  }
  g_variant_builder_add(&properties, "{sv}", "label", menu_label(item->label));
  g_variant_builder_add(&properties, "{sv}", "enabled",
                        g_variant_new_boolean((item->flags & TRAY_ITEM_ENABLED) != 0));
  if (item->flags & (TRAY_ITEM_CHECKMARK | TRAY_ITEM_RADIO)) {
    g_variant_builder_add(
        &properties, "{sv}", "toggle-type",
        g_variant_new_string(item->flags & TRAY_ITEM_RADIO ? "radio" : "checkmark"));
    g_variant_builder_add(&properties, "{sv}", "toggle-state",
                          g_variant_new_int32((item->flags & TRAY_ITEM_CHECKED) != 0));
  }
  if (item->children) {
    g_variant_builder_add(&properties, "{sv}", "children-display",
                          g_variant_new_string("submenu"));
  }
  return g_variant_builder_end(&properties);
}

static GVariant *layout(const Published *state, int id, int depth) {
  GVariantBuilder children;
  g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
  if (depth != 0) {
    for (int i = 0; i < state->count; i++) {
      if (state->items[i].parent + 1 == id) {
        g_variant_builder_add(&children, "v", layout(state, i + 1, depth - 1));
      }
    }
  }
  return g_variant_new("(i@a{sv}av)", id, item_properties(state, id), &children);
}

static GVariant *item_property(Tray *tray, const char *name) {
  const Published *state = &tray->state;
  if (!strcmp(name, "Category")) {
    return g_variant_new_string("ApplicationStatus");
  }
  if (!strcmp(name, "Id")) {
    return g_variant_new_string(state->id ? state->id : "");
  }
  if (!strcmp(name, "Title")) {
    return g_variant_new_string(state->title ? state->title : "");
  }
  if (!strcmp(name, "Status")) {
    return g_variant_new_string(status_name(state->status));
  }
  if (!strcmp(name, "WindowId")) {
    return g_variant_new_int32(0);
  }
  if (!strcmp(name, "IconPixmap")) {
    return state->pixmaps ? g_variant_ref(state->pixmaps) : empty_pixmaps();
  }
  if (!strcmp(name, "OverlayIconPixmap") || !strcmp(name, "AttentionIconPixmap")) {
    return empty_pixmaps();
  }
  if (!strcmp(name, "IconName") || !strcmp(name, "OverlayIconName") ||
      !strcmp(name, "AttentionIconName") || !strcmp(name, "AttentionMovieName") ||
      !strcmp(name, "IconThemePath")) {
    return g_variant_new_string("");
  }
  if (!strcmp(name, "ToolTip")) {
    return g_variant_new("(s@a(iiay)ss)", "", empty_pixmaps(),
                         state->title ? state->title : "",
                         state->tooltip ? state->tooltip : "");
  }
  if (!strcmp(name, "ItemIsMenu")) {
    return g_variant_new_boolean(FALSE);
  }
  if (!strcmp(name, "Menu")) {
    return g_variant_new_object_path(MENU_PATH);
  }
  return NULL;
}

static GVariant *menu_property(const char *name) {
  if (!strcmp(name, "Version")) {
    return g_variant_new_uint32(3);
  }
  if (!strcmp(name, "TextDirection")) {
    return g_variant_new_string("ltr");
  }
  if (!strcmp(name, "Status")) {
    return g_variant_new_string("normal");
  }
  if (!strcmp(name, "IconThemePath")) {
    return g_variant_new_strv(NULL, 0);
  }
  return NULL;
}

static GVariant *get_property(GDBusConnection *connection, const char *sender,
                              const char *path, const char *interface, const char *name,
                              GError **error, gpointer data) {
  (void)connection;
  (void)sender;
  (void)path;
  Tray *tray = data;
  g_mutex_lock(&tray->lock);
  GVariant *value = !strcmp(interface, "com.canonical.dbusmenu")
                        ? menu_property(name)
                        : item_property(tray, name);
  g_mutex_unlock(&tray->lock);
  if (!value) {
    g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                "Unknown property %s", name);
  }
  return value;
}

/* A click on an enabled leaf entry becomes one menu activation. */
static int menu_event(Tray *tray, int id, const char *event) {
  g_mutex_lock(&tray->lock);
  int valid = id >= 0 && id <= tray->state.count;
  char *activated = NULL;
  if (valid && id > 0 && !strcmp(event, "clicked")) {
    const MenuItem *item = &tray->state.items[id - 1];
    if ((item->flags & TRAY_ITEM_ENABLED) && !(item->flags & TRAY_ITEM_SEPARATOR) &&
        !item->children) {
      activated = g_strdup(item->id);
    }
  }
  g_mutex_unlock(&tray->lock);
  if (activated) {
    push_event(tray, TRAY_EVENT_MENU, activated);
    g_free(activated);
  }
  return valid;
}

static void call_menu(Tray *tray, const char *method, GVariant *parameters,
                      GDBusMethodInvocation *invocation) {
  if (!strcmp(method, "GetLayout")) {
    int parent, depth;
    g_variant_get(parameters, "(ii@as)", &parent, &depth, NULL);
    g_mutex_lock(&tray->lock);
    if (parent < 0 || parent > tray->state.count) {
      g_mutex_unlock(&tray->lock);
      g_dbus_method_invocation_return_error(
          invocation, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "Unknown menu item");
      return;
    }
    GVariant *reply = g_variant_new("(u@(ia{sv}av))", tray->revision,
                                    layout(&tray->state, parent, depth));
    g_mutex_unlock(&tray->lock);
    g_dbus_method_invocation_return_value(invocation, reply);
  } else if (!strcmp(method, "GetGroupProperties")) {
    GVariant *ids = g_variant_get_child_value(parameters, 0);
    gsize requested = 0;
    const gint32 *list = g_variant_get_fixed_array(ids, &requested, sizeof(gint32));
    GVariantBuilder groups;
    g_variant_builder_init(&groups, G_VARIANT_TYPE("a(ia{sv})"));
    g_mutex_lock(&tray->lock);
    int total = requested ? (int)requested : tray->state.count + 1;
    for (int i = 0; i < total; i++) {
      int id = requested ? list[i] : i;
      if (id >= 0 && id <= tray->state.count) {
        g_variant_builder_add(&groups, "(i@a{sv})", id,
                              item_properties(&tray->state, id));
      }
    }
    g_mutex_unlock(&tray->lock);
    g_variant_unref(ids);
    g_dbus_method_invocation_return_value(invocation,
                                          g_variant_new("(a(ia{sv}))", &groups));
  } else if (!strcmp(method, "GetProperty")) {
    int id;
    const char *name;
    g_variant_get(parameters, "(i&s)", &id, &name);
    g_mutex_lock(&tray->lock);
    GVariant *value = NULL;
    if (id >= 0 && id <= tray->state.count) {
      GVariant *properties = item_properties(&tray->state, id);
      value = g_variant_lookup_value(properties, name, NULL);
      g_variant_unref(g_variant_ref_sink(properties));
    }
    g_mutex_unlock(&tray->lock);
    if (!value) {
      g_dbus_method_invocation_return_error(
          invocation, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "Unknown property");
      return;
    }
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(v)", value));
    g_variant_unref(value);
  } else if (!strcmp(method, "Event")) {
    int id;
    const char *event;
    g_variant_get(parameters, "(i&s@vu)", &id, &event, NULL, NULL);
    if (!menu_event(tray, id, event)) {
      g_dbus_method_invocation_return_error(
          invocation, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "Unknown menu item");
      return;
    }
    g_dbus_method_invocation_return_value(invocation, NULL);
  } else if (!strcmp(method, "EventGroup")) {
    GVariantIter *events;
    GVariantBuilder errors;
    g_variant_builder_init(&errors, G_VARIANT_TYPE("ai"));
    g_variant_get(parameters, "(a(isvu))", &events);
    int id;
    const char *event;
    GVariant *payload;
    guint32 timestamp;
    while (g_variant_iter_loop(events, "(i&svu)", &id, &event, &payload, &timestamp)) {
      if (!menu_event(tray, id, event)) {
        g_variant_builder_add(&errors, "i", id);
      }
    }
    g_variant_iter_free(events);
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(ai)", &errors));
  } else if (!strcmp(method, "AboutToShow")) {
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", FALSE));
  } else if (!strcmp(method, "AboutToShowGroup")) {
    g_dbus_method_invocation_return_value(
        invocation,
        g_variant_new("(@ai@ai)", g_variant_new_array(G_VARIANT_TYPE_INT32, NULL, 0),
                      g_variant_new_array(G_VARIANT_TYPE_INT32, NULL, 0)));
  } else {
    g_dbus_method_invocation_return_error(
        invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
  }
}

static void call_method(GDBusConnection *connection, const char *sender,
                        const char *path, const char *interface, const char *method,
                        GVariant *parameters, GDBusMethodInvocation *invocation,
                        gpointer data) {
  (void)connection;
  (void)sender;
  (void)path;
  Tray *tray = data;
  if (!strcmp(interface, "com.canonical.dbusmenu")) {
    call_menu(tray, method, parameters, invocation);
    return;
  }
  if (!strcmp(method, "Activate") || !strcmp(method, "SecondaryActivate")) {
    push_event(tray, TRAY_EVENT_ACTIVATE, NULL);
  }
  g_dbus_method_invocation_return_value(invocation, NULL);
}

static const GDBusInterfaceVTable vtable = {call_method, get_property, NULL, {0}};

static void host_registered(GObject *source, GAsyncResult *result, gpointer data) {
  Tray *tray = data;
  GVariant *reply =
      g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, NULL);
  int hosted = 0;
  if (reply) {
    GVariant *value;
    g_variant_get(reply, "(v)", &value);
    hosted = g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN) &&
             g_variant_get_boolean(value);
    g_variant_unref(value);
    g_variant_unref(reply);
  }
  set_visible(tray, tray->registered && hosted);
}

static void query_host(Tray *tray) {
  g_dbus_connection_call(
      tray->bus, WATCHER_NAME, WATCHER_PATH, "org.freedesktop.DBus.Properties", "Get",
      g_variant_new("(ss)", WATCHER_NAME, "IsStatusNotifierHostRegistered"),
      G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, host_registered, tray);
}

static void item_registered(GObject *source, GAsyncResult *result, gpointer data) {
  Tray *tray = data;
  GVariant *reply =
      g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, NULL);
  tray->registered = reply != NULL;
  if (reply) {
    g_variant_unref(reply);
    query_host(tray);
  } else {
    set_visible(tray, 0);
  }
}

static void register_item(Tray *tray) {
  if (!tray->named || !tray->watched) {
    return;
  }
  g_dbus_connection_call(tray->bus, WATCHER_NAME, WATCHER_PATH, WATCHER_NAME,
                         "RegisterStatusNotifierItem", g_variant_new("(s)", tray->name),
                         NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, item_registered, tray);
}

static void name_acquired(GDBusConnection *connection, const char *name,
                          gpointer data) {
  (void)connection;
  (void)name;
  Tray *tray = data;
  tray->named = 1;
  register_item(tray);
}

static void name_lost(GDBusConnection *connection, const char *name, gpointer data) {
  (void)connection;
  (void)name;
  Tray *tray = data;
  tray->named = tray->registered = 0;
  set_visible(tray, 0);
}

static void watcher_appeared(GDBusConnection *connection, const char *name,
                             const char *owner, gpointer data) {
  (void)connection;
  (void)name;
  (void)owner;
  Tray *tray = data;
  tray->watched = 1;
  register_item(tray);
}

static void watcher_vanished(GDBusConnection *connection, const char *name,
                             gpointer data) {
  (void)connection;
  (void)name;
  Tray *tray = data;
  tray->watched = tray->registered = 0;
  set_visible(tray, 0);
}

static void host_changed(GDBusConnection *connection, const char *sender,
                         const char *path, const char *interface, const char *signal,
                         GVariant *parameters, gpointer data) {
  (void)connection;
  (void)sender;
  (void)path;
  (void)interface;
  (void)signal;
  (void)parameters;
  Tray *tray = data;
  if (tray->registered) {
    query_host(tray);
  }
}

static gboolean emit_changes(gpointer data) {
  Tray *tray = data;
  if (!tray->bus) {
    return G_SOURCE_REMOVE;
  }
  g_mutex_lock(&tray->lock);
  guint revision = tray->revision;
  const char *state = status_name(tray->state.status);
  g_mutex_unlock(&tray->lock);
  static const char *signals[] = {"NewTitle", "NewIcon", "NewToolTip"};
  for (size_t i = 0; i < G_N_ELEMENTS(signals); i++) {
    g_dbus_connection_emit_signal(tray->bus, NULL, ITEM_PATH,
                                  "org.kde.StatusNotifierItem", signals[i], NULL, NULL);
  }
  g_dbus_connection_emit_signal(tray->bus, NULL, ITEM_PATH,
                                "org.kde.StatusNotifierItem", "NewStatus",
                                g_variant_new("(s)", state), NULL);
  g_dbus_connection_emit_signal(tray->bus, NULL, MENU_PATH, "com.canonical.dbusmenu",
                                "LayoutUpdated", g_variant_new("(ui)", revision, 0),
                                NULL);
  return G_SOURCE_REMOVE;
}

static void report_ready(Tray *tray, const char *failure) {
  g_mutex_lock(&tray->lock);
  tray->ready = 1;
  tray->failed = failure != NULL;
  if (failure) {
    g_strlcpy(tray->failure, failure, sizeof tray->failure);
  }
  g_cond_signal(&tray->ready_signal);
  g_mutex_unlock(&tray->lock);
}

static gboolean announce_ready(gpointer data) {
  report_ready(data, NULL);
  return G_SOURCE_REMOVE;
}

static char *session_address(void) {
  const char *address = g_getenv("DBUS_SESSION_BUS_ADDRESS");
  if (address && *address) {
    return g_strdup(address);
  }
  const char *runtime = g_getenv("XDG_RUNTIME_DIR");
  if (!runtime || !*runtime) {
    return NULL;
  }
  char *socket = g_build_filename(runtime, "bus", NULL);
  struct stat info;
  char *found = NULL;
  if (stat(socket, &info) == 0 && S_ISSOCK(info.st_mode)) {
    char *escaped = g_dbus_address_escape_value(socket);
    found = g_strconcat("unix:path=", escaped, NULL);
    g_free(escaped);
  }
  g_free(socket);
  return found;
}

static gpointer worker(gpointer data) {
  static int serial;
  Tray *tray = data;
  g_main_context_push_thread_default(tray->context);
  char *address = session_address();
  GError *error = NULL;
  if (address) {
    tray->bus = g_dbus_connection_new_for_address_sync(
        address,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
            G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
        NULL, NULL, &error);
    g_free(address);
  }
  if (!tray->bus) {
    report_ready(tray, error ? error->message : "No desktop session bus");
    g_clear_error(&error);
    g_main_context_pop_thread_default(tray->context);
    return NULL;
  }
  g_dbus_connection_set_exit_on_close(tray->bus, FALSE);
  tray->node = g_dbus_node_info_new_for_xml(introspection, NULL);
  tray->item_object = g_dbus_connection_register_object(
      tray->bus, ITEM_PATH, tray->node->interfaces[0], &vtable, tray, NULL, &error);
  if (tray->item_object) {
    tray->menu_object = g_dbus_connection_register_object(
        tray->bus, MENU_PATH, tray->node->interfaces[1], &vtable, tray, NULL, &error);
  }
  if (!tray->menu_object) {
    report_ready(tray, error ? error->message : "Could not export the status item");
    g_clear_error(&error);
  } else {
    g_snprintf(tray->name, sizeof tray->name, "org.kde.StatusNotifierItem-%d-%d",
               (int)getpid(), ++serial);
    tray->owner =
        g_bus_own_name_on_connection(tray->bus, tray->name, G_BUS_NAME_OWNER_FLAGS_NONE,
                                     name_acquired, name_lost, tray, NULL);
    tray->watcher = g_bus_watch_name_on_connection(
        tray->bus, WATCHER_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE, watcher_appeared,
        watcher_vanished, tray, NULL);
    static const char *changes[] = {"StatusNotifierHostRegistered",
                                    "StatusNotifierHostUnregistered"};
    guint *subscriptions[] = {&tray->host_added, &tray->host_removed};
    for (int i = 0; i < 2; i++) {
      *subscriptions[i] = g_dbus_connection_signal_subscribe(
          tray->bus, WATCHER_NAME, WATCHER_NAME, changes[i], WATCHER_PATH, NULL,
          G_DBUS_SIGNAL_FLAGS_NONE, host_changed, tray, NULL);
    }
    GSource *announce = g_idle_source_new();
    g_source_set_callback(announce, announce_ready, tray, NULL);
    g_source_attach(announce, tray->context);
    g_source_unref(announce);
    g_main_loop_run(tray->loop);
    g_dbus_connection_signal_unsubscribe(tray->bus, tray->host_added);
    g_dbus_connection_signal_unsubscribe(tray->bus, tray->host_removed);
    g_bus_unwatch_name(tray->watcher);
    g_bus_unown_name(tray->owner);
  }
  if (tray->menu_object) {
    g_dbus_connection_unregister_object(tray->bus, tray->menu_object);
  }
  if (tray->item_object) {
    g_dbus_connection_unregister_object(tray->bus, tray->item_object);
  }
  g_dbus_connection_flush_sync(tray->bus, NULL, NULL);
  g_dbus_connection_close_sync(tray->bus, NULL, NULL);
  g_clear_object(&tray->bus);
  g_dbus_node_info_unref(tray->node);
  tray->node = NULL;
  tray->item_object = tray->menu_object = tray->owner = tray->watcher = 0;
  tray->named = tray->watched = tray->registered = 0;
  while (g_main_context_iteration(tray->context, FALSE)) {
  }
  g_main_context_pop_thread_default(tray->context);
  return NULL;
}

static void stop(Tray *tray) {
  if (!tray->thread) {
    return;
  }
  g_main_loop_quit(tray->loop);
  g_thread_join(tray->thread);
  tray->thread = NULL;
  g_main_loop_unref(tray->loop);
  g_main_context_unref(tray->context);
  tray->loop = NULL;
  tray->context = NULL;
  set_visible(tray, 0);
  if (tray->woken && tray->runtime->wake) {
    tray->runtime->wake(tray->runtime, tray->pipe[0], 0);
  }
  tray->woken = 0;
}

static ZxValue start(Tray *tray) {
  ZxRuntime *r = tray->runtime;
  if (tray->thread) {
    return zx_void();
  }
  tray->context = g_main_context_new();
  tray->loop = g_main_loop_new(tray->context, FALSE);
  tray->ready = tray->failed = 0;
  tray->thread = g_thread_new("tray", worker, tray);
  g_mutex_lock(&tray->lock);
  while (!tray->ready) {
    g_cond_wait(&tray->ready_signal, &tray->lock);
  }
  int failed = tray->failed;
  g_mutex_unlock(&tray->lock);
  if (failed) {
    char message[sizeof tray->failure];
    g_strlcpy(message, tray->failure, sizeof message);
    stop(tray);
    return status(r, "unavailable", message);
  }
  tray->woken = r->wake && r->wake(r, tray->pipe[0], 1) == 0;
  return zx_void();
}

static char *string_value(ZxRuntime *r, ZxValue value, size_t limit) {
  if (value.type != ZX_STRING) {
    return NULL;
  }
  size_t length = 0;
  char *text = zx_to_utf8_bytes(r, value, &length);
  if (!text || length > limit * 4 || memchr(text, 0, length)) {
    free(text);
    return NULL;
  }
  char *copy = g_strndup(text, length);
  free(text);
  return copy;
}

/* Parses SHOW's payload into NEXT; returns NULL or the reason it is invalid. */
static const char *parse(Tray *tray, ZxValue payload, Published *next) {
  ZxRuntime *r = tray->runtime;
  if (payload.type != ZX_ARRAY || payload.heap->length != 6) {
    return "Malformed indicator";
  }
  const ZxValue *fields = payload.heap->items;
  next->id = string_value(r, fields[0], TRAY_MAX_ID);
  next->title = string_value(r, fields[1], TRAY_MAX_LABEL);
  next->tooltip = string_value(r, fields[2], TRAY_MAX_TEXT);
  if (!next->id || !next->title || !next->tooltip) {
    return "Malformed indicator text";
  }
  if (fields[3].type != ZX_NUMBER ||
      !(fields[3].number >= TRAY_PASSIVE && fields[3].number <= TRAY_ATTENTION)) {
    return "Malformed indicator status";
  }
  next->status = (int)fields[3].number;
  if (fields[4].type != ZX_NUMBER || fields[4].number < -1 ||
      fields[4].number != (int)fields[4].number) {
    return "Malformed icon";
  }
  next->icon = (int)fields[4].number;
  ZxValue items = fields[5];
  if (items.type != ZX_ARRAY || items.heap->length > TRAY_MAX_ITEMS) {
    return "Malformed menu";
  }
  next->count = (int)items.heap->length;
  next->items = g_new0(MenuItem, next->count ? next->count : 1);
  for (int i = 0; i < next->count; i++) {
    ZxValue entry = items.heap->items[i];
    if (entry.type != ZX_ARRAY || entry.heap->length != 4 ||
        entry.heap->items[2].type != ZX_NUMBER ||
        entry.heap->items[3].type != ZX_NUMBER) {
      return "Malformed menu item";
    }
    MenuItem *item = &next->items[i];
    item->id = string_value(r, entry.heap->items[0], TRAY_MAX_ID);
    item->label = string_value(r, entry.heap->items[1], TRAY_MAX_LABEL);
    double parent = entry.heap->items[2].number;
    if (!item->id || !item->label || parent != (int)parent || parent < -1 ||
        parent >= i) {
      return "Malformed menu item";
    }
    item->parent = (int)parent;
    item->flags = (int)entry.heap->items[3].number;
    if (item->parent >= 0) {
      next->items[item->parent].children++;
    }
  }
  return NULL;
}

static ZxValue show(Tray *tray, ZxValue payload) {
  ZxRuntime *r = tray->runtime;
  Published next = {0};
  next.icon = -1;
  const char *invalid = parse(tray, payload, &next);
  if (invalid) {
    clear_published(&next);
    return status(r, "invalid", invalid);
  }
  if (next.icon >= 0) {
    if ((uint32_t)next.icon >= r->program.resource_count) {
      clear_published(&next);
      return status(r, "invalid", "Unknown icon resource");
    }
    g_mutex_lock(&tray->lock);
    int same = tray->state.icon == next.icon && tray->state.pixmaps;
    if (same) {
      next.pixmaps = g_variant_ref(tray->state.pixmaps);
    }
    g_mutex_unlock(&tray->lock);
    if (!same) {
      const ZxResource *resource = &r->program.resources[next.icon];
      next.pixmaps =
          strncmp(resource->mime, "image/", 6) ? NULL : decode_icon(resource);
      if (!next.pixmaps) {
        clear_published(&next);
        return status(r, "invalid", "The icon is not a decodable image");
      }
    }
  }
  ZxValue failure = start(tray);
  if (failure.type != ZX_VOID) {
    clear_published(&next);
    return failure;
  }
  g_mutex_lock(&tray->lock);
  clear_published(&tray->state);
  tray->state = next;
  tray->revision++;
  g_mutex_unlock(&tray->lock);
  g_main_context_invoke(tray->context, emit_changes, tray);
  return status(r, NULL, NULL);
}

static ZxValue drain(Tray *tray) {
  ZxRuntime *r = tray->runtime;
  char buffer[64];
  while (read(tray->pipe[0], buffer, sizeof buffer) > 0) {
  }
  g_mutex_lock(&tray->lock);
  int visible = tray->visible;
  guint count = tray->events->len;
  Activation *pending = g_memdup2(tray->events->data, count * sizeof(Activation));
  g_array_set_size(tray->events, 0);
  g_mutex_unlock(&tray->lock);
  ZxValue list = zx_array(r, NULL, 0);
  for (guint i = 0; i < count; i++) {
    ZxValue pair[] = {zx_number(pending[i].kind), zx_utf8(r, pending[i].id)};
    zx_set(r, list, zx_number(i), zx_array(r, pair, 2));
    g_free(pending[i].id);
  }
  g_free(pending);
  ZxValue reply[] = {zx_boolean(visible), list};
  return zx_array(r, reply, 2);
}

static Tray *create_tray(ZxRuntime *r);
static void dispose(void *data);

static ZxValue call(ZxRuntime *r, void *data, ZxValue request) {
  Tray *tray = data;
  if (request.type != ZX_ARRAY || request.heap->length != 3) {
    return zx_void();
  }
  const ZxValue *args = request.heap->items;
  if (args[0].type != ZX_NUMBER || args[0].number != TRAY_VERSION ||
      args[1].type != ZX_NUMBER) {
    return zx_void();
  }
  switch ((int)args[1].number) {
  case TRAY_CAPABILITIES: {
    char *address = session_address();
    int bits = TRAY_WINDOW | (address ? TRAY_ICON : 0);
    g_free(address);
    return zx_number(bits);
  }
  case TRAY_SECONDARY_SHOW:
    if (!tray->secondary) {
      tray->secondary = create_tray(r);
    }
    return show(tray->secondary, args[2]);
  case TRAY_SECONDARY_EVENTS:
    if (!tray->secondary) {
      return status(r, "unavailable", "No secondary indicator");
    }
    return drain(tray->secondary);
  case TRAY_SECONDARY_HIDE:
    if (tray->secondary) {
      dispose(tray->secondary);
    }
    tray->secondary = NULL;
    return status(r, NULL, NULL);
  case TRAY_SHOW:
    return show(tray, args[2]);
  case TRAY_HIDE:
    stop(tray);
    g_mutex_lock(&tray->lock);
    clear_published(&tray->state);
    g_mutex_unlock(&tray->lock);
    return status(r, NULL, NULL);
  case TRAY_EVENTS:
    return drain(tray);
  case TRAY_WINDOW_VISIBLE:
    if (args[2].type != ZX_BOOLEAN) {
      return status(r, "invalid", "Window visibility is a boolean");
    }
    if (!platform_window_visible(args[2].number != 0)) {
      return status(r, "unsupported", "This window cannot be hidden");
    }
    return status(r, NULL, NULL);
  default:
    return zx_void();
  }
}

static void dispose(void *data) {
  Tray *tray = data;
  if (tray->secondary) {
    dispose(tray->secondary);
  }
  stop(tray);
  clear_published(&tray->state);
  for (guint i = 0; i < tray->events->len; i++) {
    g_free(g_array_index(tray->events, Activation, i).id);
  }
  g_array_unref(tray->events);
  close(tray->pipe[0]);
  close(tray->pipe[1]);
  g_cond_clear(&tray->ready_signal);
  g_mutex_clear(&tray->lock);
  g_free(tray);
}

static Tray *create_tray(ZxRuntime *r) {
  Tray *tray = g_new0(Tray, 1);
  if (pipe2(tray->pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
    g_free(tray);
    zx_error("tray: could not create its wake pipe");
  }
  tray->runtime = r;
  tray->state.icon = -1;
  tray->events = g_array_new(FALSE, FALSE, sizeof(Activation));
  g_mutex_init(&tray->lock);
  g_cond_init(&tray->ready_signal);
  return tray;
}

void zx_tray_prepare(ZxRuntime *r, void *platform) {
  (void)platform;
  zx_register_value_service(r, "tray", call, create_tray(r), dispose);
}
