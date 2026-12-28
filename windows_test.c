#include "windows_shell.h"
#include <assert.h>
#include <stdio.h>

static Published *indicator(void) {
  Published *p = calloc(1, sizeof(*p));
  assert(p);
  p->menu = CreatePopupMenu();
  p->icon = CopyIcon(LoadIconW(NULL, MAKEINTRESOURCEW(32512)));
  assert(p->menu && p->icon);
  wcscpy(p->tip, L"Tray test");
  p->count = 4;
  p->entries[0] = (Entry){"options", -1, TRAY_ITEM_ENABLED, 0, NULL};
  p->entries[1] = (Entry){"open", 0, TRAY_ITEM_ENABLED | TRAY_ITEM_CHECKED, 1, NULL};
  p->entries[2] = (Entry){"disabled", -1, 0, 0, NULL};
  p->entries[3] = (Entry){"", -1, TRAY_ITEM_SEPARATOR, 0, NULL};
  for (int i = 0; i < p->count; i++) {
    assert(insert_entry(p, i, L"A & B"));
  }
  assert(GetMenuItemCount(p->menu) == 3);
  HMENU child = GetSubMenu(p->menu, 0);
  WCHAR label[16];
  assert(GetMenuStringW(child, 0, label, 16, MF_BYPOSITION) == 6);
  assert(!wcscmp(label, L"A && B"));
  assert(GetMenuState(child, 0, MF_BYPOSITION) & MF_CHECKED);
  return p;
}

int main(int argc, char **argv) {
  Tray tray = {0};
  assert(publish(&tray, indicator()));
  Published *next = indicator();
  assert(!png_icon((const unsigned char *)"bad", 3));
  if (argc == 2) {
    FILE *file = fopen(argv[1], "rb");
    assert(file && !fseek(file, 0, SEEK_END));
    long size = ftell(file);
    assert(size > 0);
    rewind(file);
    unsigned char *bytes = malloc(size);
    assert(bytes && fread(bytes, 1, size, file) == (size_t)size);
    fclose(file);
    DestroyIcon(next->icon);
    next->icon = png_icon(bytes, size);
    free(bytes);
    assert(next->icon);
  }
  assert(publish(&tray, next));
  SendMessageW(tray.receiver, TRAY_NOTIFY, 1, WM_LBUTTONUP);
  activate(&tray, 1);
  activate(&tray, 2);
  activate(&tray, 3);
  activate(&tray, 4);
  assert(tray.count == 2 && !*tray.events[0] && !strcmp(tray.events[1], "open"));
  for (int i = 0; i < TRAY_MAX_EVENTS; i++) {
    activate(&tray, 2);
  }
  assert(tray.count == TRAY_MAX_EVENTS && tray.first == 2);
  assert(notify(&tray, NIM_DELETE, tray.state));
  SendMessageW(tray.receiver, tray.restart, 0, 0);
  assert(tray.visible);
  withdraw(&tray);
  assert(!tray.visible && !tray.state && !tray.count);
  assert(DestroyWindow(tray.receiver));
  puts("Windows tray passed");
  return 0;
}
