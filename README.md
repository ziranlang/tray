# Tray

Import `ziran/tray/tray` to show a status icon with a menu in the desktop
notification area. The same module can withdraw the application window while
the program keeps running, so closing the window can hide an app to its icon.

```ts
import icon from "./icon.png";
import { setWindowVisible, showTray, trayCapabilities, trayEvents } from "ziran/tray/tray";

if (trayCapabilities().icon) {
  showTray({
    id: "notes",
    title: "Notes",
    icon,
    menu: [
      { id: "new", label: "New note" },
      { separator: true },
      { id: "quit", label: "Quit" }
    ]
  });
}

// From an onFrame callback:
const drained = trayEvents();
if (drained.ok) {
  for (const event of drained.events) {
    if (event.type === "activate") {
      setWindowVisible(true);
    }
  }
}
```

`showTray` creates the indicator or replaces its title, tooltip, status, icon
and menu. `id` and menu item IDs are lowercase identifiers of up to 64
characters. Labels hold up to 256 characters and tooltips up to 1024. A menu
holds up to 256 items nested at most four levels. Items accept `enabled`,
`children`, `toggle` (`"check"` or `"radio"`) and `checked`; `{separator: true}`
draws a divider. `status` is `"passive"`, `"active"` (default) or `"attention"`.
The icon is a packaged image resource, scaled to 16–64 pixel sizes.

`trayEvents` drains activations since the last call: `{type: "activate"}` for
a primary or secondary click on the icon, and `{type: "menu", id}` for an
enabled entry without children. `visible` is true while a desktop host shows
the icon. Hide the window only while `visible` is true. The module wakes the
UI loop for each activation, so a frame callback can poll it cheaply.
`hideTray` removes the icon. `setWindowVisible(false)` withdraws the window and
`setWindowVisible(true)` maps and raises it again.

Errors have `{ok: false, error, message}`. `unsupported` means the host has
no notification area, `unavailable` that it has no session bus, and `invalid`
that a request broke the limits above.

## Hosts

Linux publishes a StatusNotifierItem with a `com.canonical.dbusmenu` menu on
its own session-bus connection, served from a provider thread. KDE Plasma,
Xfce, LXQt and GNOME with the AppIndicator extension show it. The icon
appears after a StatusNotifierWatcher accepts it and returns when the panel
restarts. Window visibility uses the X11 host. Android has no notification
area: capabilities report false and requests are unsupported. Browser builds
have no provider.

Windows reuses the shared C client for validation and event decoding. The UI
thread uses the [Win32 notification area](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area)
and native popup menus without a separate framework. Supply a packaged PNG.
The Shell limits tooltip text to 127 UTF-16 units. Passive status removes the
icon. Active and attention publish it. Explorer restart republishes it.

Run `sh test-windows.sh` with MinGW, Wine and Xvfb. An optional Windows path
to a PNG exercises image loading on replacement.
