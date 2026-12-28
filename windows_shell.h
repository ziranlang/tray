#ifndef ZIRAN_TRAY_WINDOWS_SHELL_H
#define ZIRAN_TRAY_WINDOWS_SHELL_H
#include "commands.h"
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The UI thread pumps messages for the receiver as well as the app window.
   Only native state is touched during the Shell's nested menu loop. */
enum { TRAY_NOTIFY = WM_APP + 71 };

typedef struct {
  char id[TRAY_MAX_ID + 1];
  int parent, flags, depth;
  HMENU submenu;
} Entry;

typedef struct {
  HMENU menu;
  HICON icon;
  WCHAR tip[128];
  int count;
  Entry entries[TRAY_MAX_ITEMS];
} Published;

typedef struct {
  HWND receiver;
  UINT restart;
  Published *state;
  int visible, count, first;
  char events[TRAY_MAX_EVENTS][TRAY_MAX_ID + 1];
} Tray;

static HICON png_icon(const unsigned char *bytes, size_t length) {
  if (length > UINT32_MAX || length < 8 || memcmp(bytes, "\x89PNG\r\n\x1a\n", 8)) {
    return 0;
  }
  return CreateIconFromResourceEx((PBYTE)bytes, (DWORD)length, TRUE, 0x30000,
                                  GetSystemMetrics(SM_CXSMICON),
                                  GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
}

static void release_state(Published *state) {
  if (state) {
    if (state->menu) {
      DestroyMenu(state->menu);
    }
    if (state->icon) {
      DestroyIcon(state->icon);
    }
    free(state);
  }
}

static int notify(Tray *tray, DWORD command, Published *state) {
  NOTIFYICONDATAW data = {0};
  data.cbSize = sizeof(data);
  data.hWnd = tray->receiver;
  data.uID = 1;
  data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  data.uCallbackMessage = TRAY_NOTIFY;
  data.hIcon = state->icon;
  memcpy(data.szTip, state->tip, sizeof(state->tip));
  return Shell_NotifyIconW(command, &data);
}

static void activate(Tray *tray, UINT command) {
  const char *id = "";
  if (!tray->visible || !tray->state || command > (UINT)tray->state->count) {
    return;
  }
  if (command) {
    Entry *entry = &tray->state->entries[command - 1];
    id = entry->id;
    if (entry->submenu || !*id) {
      return;
    }
    for (;;) {
      if (!(entry->flags & TRAY_ITEM_ENABLED)) {
        return;
      }
      if (entry->parent < 0) {
        break;
      }
      entry = &tray->state->entries[entry->parent];
    }
  }
  if (tray->count == TRAY_MAX_EVENTS) {
    tray->first = (tray->first + 1) % TRAY_MAX_EVENTS;
    tray->count--;
  }
  strcpy(tray->events[(tray->first + tray->count++) % TRAY_MAX_EVENTS], id);
}

static LRESULT CALLBACK receiver_proc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
  Tray *tray = (Tray *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  if (message == WM_NCCREATE) {
    tray = ((CREATESTRUCTW *)l)->lpCreateParams;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)tray);
  }
  if (tray && tray->state) {
    if (message == tray->restart) {
      tray->visible = notify(tray, NIM_ADD, tray->state);
      return 0;
    }
    if (message == TRAY_NOTIFY && w == 1 && tray->visible) {
      if (l == WM_LBUTTONUP || l == WM_MBUTTONUP) {
        activate(tray, 0);
      } else if (l == WM_RBUTTONUP && tray->state->count) {
        POINT pt;
        if (GetCursorPos(&pt)) {
          SetForegroundWindow(hwnd);
          UINT selected = TrackPopupMenu(tray->state->menu,
                                         TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                         pt.x, pt.y, 0, hwnd, NULL);
          if (selected) {
            activate(tray, selected);
          }
          PostMessageW(hwnd, WM_NULL, 0, 0);
        }
      }
      return 0;
    }
  }
  return DefWindowProcW(hwnd, message, w, l);
}

static int publish(Tray *tray, Published *state) {
  if (!tray->receiver) {
    WNDCLASSW cls = {0};
    cls.lpfnWndProc = receiver_proc;
    cls.hInstance = GetModuleHandleW(NULL);
    cls.lpszClassName = L"ZiranTrayReceiver";
    tray->restart = RegisterWindowMessageW(L"TaskbarCreated");
    if (!tray->restart ||
        (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)) {
      return 0;
    }
    tray->receiver = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"", WS_POPUP,
                                     0, 0, 0, 0, NULL, NULL, cls.hInstance, tray);
    if (!tray->receiver) {
      return 0;
    }
  }
  if (!notify(tray, tray->visible ? NIM_MODIFY : NIM_ADD, state)) {
    return 0;
  }
  release_state(tray->state);
  tray->state = state;
  tray->visible = 1;
  return 1;
}

static void withdraw(Tray *tray) {
  if (tray->state) {
    notify(tray, NIM_DELETE, tray->state);
    release_state(tray->state);
    tray->state = NULL;
  }
  tray->visible = tray->count = 0;
}

static int insert_entry(Published *state, int index, const WCHAR *label) {
  Entry *entry = &state->entries[index];
  HMENU menu = entry->parent < 0 ? state->menu : state->entries[entry->parent].submenu;
  MENUITEMINFOW item = {0};
  item.cbSize = sizeof(item);
  item.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE;
  item.wID = index + 1;
  if (entry->flags & TRAY_ITEM_SEPARATOR) {
    item.fType = MFT_SEPARATOR;
  } else {
    WCHAR escaped[4 * TRAY_MAX_LABEL + 1];
    size_t n = 0;
    while (*label) {
      if (*label == L'&') {
        escaped[n++] = L'&';
      }
      escaped[n++] = *label++;
    }
    escaped[n] = 0;
    item.fMask |= MIIM_STRING;
    item.dwTypeData = escaped;
    if (entry->flags & TRAY_ITEM_RADIO) {
      item.fType = MFT_RADIOCHECK;
    }
    if (entry->flags & TRAY_ITEM_CHECKED) {
      item.fState |= MFS_CHECKED;
    }
    if (!(entry->flags & TRAY_ITEM_ENABLED)) {
      item.fState |= MFS_DISABLED;
    }
    for (int j = index + 1; j < state->count; j++) {
      if (state->entries[j].parent == index) {
        item.fMask |= MIIM_SUBMENU;
        entry->submenu = item.hSubMenu = CreatePopupMenu();
        if (!entry->submenu) {
          return 0;
        }
        break;
      }
    }
    if (InsertMenuItemW(menu, (UINT)-1, TRUE, &item)) {
      return 1;
    }
    if (entry->submenu) {
      DestroyMenu(entry->submenu);
    }
    return 0;
  }
  return InsertMenuItemW(menu, (UINT)-1, TRUE, &item);
}
#endif
