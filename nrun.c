// nrun.c
// SPDX-License-Identifier: GPL-2.0-or-later

#define COBJMACROS

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include <windows.h>
#include <dwmapi.h>
#include <propkey.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellscalingapi.h>

#if DEBUG
#define ID_NR_HOTKEY     0xE801
#else
#define ID_NR_HOTKEY     0xF801
#endif

#define NR_ICON_W        16
#define NR_ITEM_H        36
#define NR_EDIT_H        42
#define NR_LIST_MAX_KEYS 1024
#define NR_MENU_RUNAS    1
#define NR_MENU_EXPLORE  2

#ifndef countof
#define countof(a) (sizeof(a) / sizeof(*a))
#endif

#ifndef thread_local
#define thread_local _Thread_local
#endif

typedef wchar_t char16;

struct nr_item {
    char16 *name;         // display name
    char16 *target;       // optional file path
    char16 *targetname;   // optional file name
    void   *pidl;         // Shell object
    HICON   icon;
    int     rank;
    int     history;      // number of times opened
};

struct nr_list {
    struct nr_item *items;
    int    count;
    int    capacity;
};

volatile int  nr_front_list_index;
volatile bool nr_back_list_ready;

struct        nr_list nr_lists[2];
struct        nr_list *nr_front_list;
int           nr_list_keys[NR_LIST_MAX_KEYS];

// ui
HANDLE        nr_index_thread_fence;
HWND          nr_edit_hwnd;
WNDPROC       nr_edit_super_proc;
HWND          nr_list_hwnd;
WNDPROC       nr_list_super_proc;
HWND          nr_host_hwnd;
HMENU         nr_context_menu;
int           nr_host_pad;
int           nr_dpi;
HMONITOR      nr_monitor;
HFONT         nr_font;
HICON         nr_default_icon;
HBRUSH        nr_brush_bg, nr_brush_fg, nr_brush_bg_sel, nr_brush_fg_sel, nr_brush_bg_border;
COLORREF      nr_color_bg, nr_color_fg, nr_color_bg_sel, nr_color_fg_sel, nr_color_bg_border;
TEXTMETRICA   nr_font_info;

int
nr_coord(int value)
{
    if (nr_dpi)
        return MulDiv(value, nr_dpi, 96);

    return value;
}

char *
nr_conf_string(char *key, char *def)
{
    static thread_local char buf[0x400];

    if (!GetPrivateProfileStringA("nrun", key, def, buf, sizeof buf, ".\\nshell.ini")) {
        // shared config
        GetPrivateProfileStringA("nshell", key, def, buf, sizeof buf, ".\\nshell.ini");
    }

    return buf;
}

int
nr_conf_int(char *key, int def)
{
    // GetProfileInt doesn't support signed integers
    char *str = nr_conf_string(key, "");

    if (*str)
        return strtol(str, 0, 0);

    return def;
}

char16 *
nr_history_path(void)
{
    static thread_local char16 path[0x400];

    if (!path[0]) {
        if (!GetEnvironmentVariableW(L"APPDATA", path, 0x380))
            return NULL;

        wcscat_s(path, countof(path), L"\\nshell");

        if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
            return NULL;

        wcscat_s(path, countof(path), L"\\history.ini");
    }

    return path;
}

int
nr_read_history(struct nr_item *item)
{
    char16 *filename = nr_history_path();

    if (filename)
        return GetPrivateProfileIntW(L"nrun\\history", item->name, 0, filename);

    return 0;
}

void
nr_write_history(struct nr_item *item)
{
    char16 buf[12];
    char16 *filename = nr_history_path();

    if (filename) {
        int value = nr_read_history(item) + 1;
        wsprintfW(buf, L"%d", value);

        WritePrivateProfileStringW(L"nrun\\history", item->name, buf, filename);
        item->history = value;
    }
}

void
nr_list_append(struct nr_list *list, struct nr_item *item)
{
    if (list->count == list->capacity) {
        if (!list->capacity) list->capacity = 256;
        list->capacity *= 2;
        list->items = realloc(list->items, sizeof *list->items * list->capacity);
    }

    list->items[list->count] = *item;
    list->count += 1;
}

void
nr_free_index(struct nr_list *list)
{
    int i;
    struct nr_item *item;

    for (i = 0; i < list->count; ++i) {
        item = &list->items[i];

        if (item->icon)
            DestroyIcon(item->icon);

        CoTaskMemFree(item->name);
        CoTaskMemFree(item->target);
        CoTaskMemFree(item->pidl);
        memset(item, 0, sizeof *item);
    }

    list->count = 0;
}

void
nr_resolve_icon(struct nr_item *item)
{
    SHFILEINFOW info = {0};

    SHGetFileInfoW(item->pidl, 0, &info, sizeof info, SHGFI_ICON | SHGFI_SMALLICON | SHGFI_PIDL);
    item->icon = nr_default_icon;

    if (info.hIcon)
        item->icon = info.hIcon;
}

bool
nr_validate_item(struct nr_item *item)
{
    static char16 *ignore[] = {L".txt", L".chm", L".html", L".htm", L".msi"};
    int i;
    char16 *ext;

    // some programs include a shortcut to their documentation in the start menu, these
    // often don't have helpful names since they are supposed to be in subdirectories in
    // Windows\Start Menu\.

    if (StrStrIW(item->name, L"uninstall") == item->name)
        return false;

    if (!item->target)
        return true;

    if (!wcsncmp(item->target, L"https://", 8) || !wcsncmp(item->target, L"http://", 7))
        return false;

    ext = wcsrchr(item->target, L'.');
    item->targetname = wcsrchr(item->target, L'\\');

    if (item->targetname)
        item->targetname += 1;
    else
        item->targetname = item->target;

    if (!ext)
        return true;

    for (i = 0; i < (int)countof(ignore); ++i) {
        if (!wcscmp(ext, ignore[i]))
            return false;
    }

    return true;
}

void
nr_build_index(struct nr_list *list)
{
    HRESULT          hr;
    IEnumShellItems *shell_enum  = 0;
    IShellItem      *apps_folder = 0;
    IShellItem      *shell_item  = 0;
    IShellItem2     *shell_item2 = 0;

    SHCreateItemInKnownFolder(
            &FOLDERID_AppsFolder, 0, 0,
            &IID_IShellItem, (void **)&apps_folder);

    hr = IShellItem_BindToHandler(
            apps_folder, 0, &BHID_EnumItems,
            &IID_IEnumShellItems, (void **)&shell_enum);

    if (hr != S_OK) {
        fprintf(stderr, "[nrun] error: failed to enumerate shell:AppsFolder\n");
        return;
    }

    nr_free_index(list);

    while (IEnumShellItems_Next(shell_enum, 1, &shell_item, 0) == S_OK) {
        struct nr_item item = {0};

        hr = IShellItem_GetDisplayName(shell_item, SIGDN_NORMALDISPLAY, &item.name);
        if (hr != S_OK) continue;

        hr = IShellItem_QueryInterface(shell_item, &IID_IShellItem2, (void **)&shell_item2);
        IShellItem_Release(shell_item);
        if (hr != S_OK) continue;

        // follow links to get the executable path for non-packaged items
        IShellItem2_GetString(shell_item2, &PKEY_Link_TargetParsingPath, &item.target);

        if (nr_validate_item(&item)) {
            SHGetIDListFromObject((IUnknown *)shell_item2, (LPITEMIDLIST *)&item.pidl);

            item.history = nr_read_history(&item);
            nr_resolve_icon(&item);
            nr_list_append(list, &item);
        }

        IShellItem2_Release(shell_item2);
    }

    IEnumShellItems_Release(shell_enum);
    IShellItem_Release(apps_folder);
}

DWORD WINAPI
nr_index_thread_proc(void *arg)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);

    for (;;) {
        if (WaitForSingleObject(nr_index_thread_fence, INFINITE) == WAIT_OBJECT_0) {
            if (nr_back_list_ready)
                continue;

            printf("[nrun thread] build index\n");
            nr_build_index(&nr_lists[nr_front_list_index ^ 1]);

            printf("[nrun thread] index list ready\n");
            nr_back_list_ready = true;
        }
    }

    return 0;
}

int
nr_rgb(int c)
{
    return RGB(c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF);
}

char *
nr_system_theme(void)
{
    HKEY hkey;
    int theme  = 1;
    DWORD size = sizeof theme;

    LRESULT result = RegOpenKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        0, KEY_READ, &hkey);

    if (result == ERROR_SUCCESS) {
        RegQueryValueExW(hkey, L"AppsUseLightTheme", 0, 0, (LPBYTE)&theme, &size);
        RegCloseKey(hkey);
    }

    if (theme == 1)
        return "light";

    return "dark";
}

void
nr_create_resources(void)
{
    int   iconw;
    int   fontsize;
    char *fontfamily;
    HDC   hdc;
    POINT cursor;
    UINT  dpi_x, dpi_y;
    char *theme;

    if (nr_monitor)
        CloseHandle(nr_monitor);

    GetCursorPos(&cursor);

    if (nr_conf_int("use_primary_monitor", 0))
        nr_monitor = MonitorFromPoint((POINT){0}, MONITOR_DEFAULTTOPRIMARY);
    else
        nr_monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);

    if (GetDpiForMonitor(nr_monitor, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y) == S_OK)
        nr_dpi = dpi_y;

    iconw = nr_coord(NR_ICON_W);
    nr_default_icon = (HICON)LoadImage(0, IDI_APPLICATION, IMAGE_ICON, iconw, iconw, LR_SHARED);

    // font
    if (nr_font)
        DeleteObject(nr_font);

    fontsize = nr_coord(nr_conf_int("font_size", 16));
    fontfamily = nr_conf_string("font", "Segoe UI");
    nr_font = CreateFontA(
            -fontsize, 0, 0, 0, FW_NORMAL,
            0, 0, 0, 0, 0, 0, CLEARTYPE_QUALITY, 0, fontfamily);

    hdc = GetDC(nr_edit_hwnd);
    SelectObject(hdc, nr_font);
    GetTextMetricsA(hdc, &nr_font_info);
    ReleaseDC(nr_edit_hwnd, hdc);

    SendMessageW(nr_edit_hwnd, WM_SETFONT, (WPARAM)nr_font, 1);
    SendMessageW(nr_list_hwnd, WM_SETFONT, (WPARAM)nr_font, 1);

    // colors
    if (nr_brush_bg) {
        DeleteObject(nr_brush_bg);
        DeleteObject(nr_brush_fg);
        DeleteObject(nr_brush_bg_sel);
        DeleteObject(nr_brush_fg_sel);
        DeleteObject(nr_brush_bg_border);
    }

    theme = nr_conf_string("theme", "system");

    if (!strcmp(theme, "system"))
        theme = nr_system_theme();

    if (!strcmp(theme, "dark")) {
        nr_color_bg        = nr_rgb(nr_conf_int("bg",        0x202020));
        nr_color_fg        = nr_rgb(nr_conf_int("fg",        0xF0F0F0));
        nr_color_bg_sel    = nr_rgb(nr_conf_int("bg_sel",    0x414141));
        nr_color_fg_sel    = nr_rgb(nr_conf_int("fg_sel",    0xF0F0F0));
        nr_color_bg_border = nr_rgb(nr_conf_int("bg_border", 0x414141));
    } else {
        nr_color_bg        = nr_rgb(nr_conf_int("bg",        0xEBEBEB));
        nr_color_fg        = nr_rgb(nr_conf_int("fg",        0x202020));
        nr_color_bg_sel    = nr_rgb(nr_conf_int("bg_sel",    0xC3C8CA));
        nr_color_fg_sel    = nr_rgb(nr_conf_int("fg_sel",    0x202020));
        nr_color_bg_border = nr_rgb(nr_conf_int("bg_border", 0xC3C3C3));
    }

    nr_brush_bg        = CreateSolidBrush(nr_color_bg);
    nr_brush_fg        = CreateSolidBrush(nr_color_fg);
    nr_brush_bg_sel    = CreateSolidBrush(nr_color_bg_sel);
    nr_brush_fg_sel    = CreateSolidBrush(nr_color_fg_sel);
    nr_brush_bg_border = CreateSolidBrush(nr_color_bg_border);
}

int
nr_rank_comp(const void *a, const void *b)
{
    const struct nr_item *l = &nr_front_list->items[*(int *)a];
    const struct nr_item *r = &nr_front_list->items[*(int *)b];

    int diff = l->rank - r->rank;

    if (!diff)
        return wcscmp(l->name, r->name);

    return diff;
}

int
nr_rank_index(char16 *filter, int len)
{
    char16 sfilter[0x101];
    int i;
    bool exact;
    int count = 0;

    if (!len) {
        if (!nr_conf_int("show_initial_list", 1))
            return 0;

        // show the unfiltered list initially

        for (i = 0; i < nr_front_list->count && count < NR_LIST_MAX_KEYS; ++i) {
            struct nr_item *item = &nr_front_list->items[i];
            if (item->history) {
                item->rank = -item->history;
                nr_list_keys[count] = i;
                count += 1;
            }
        }

        qsort(nr_list_keys, count, sizeof *nr_list_keys, nr_rank_comp);

        return count;
    }

    // the same filter with a leading space to catch matches in the middle of a multi-word
    // search string
    sfilter[0] = L' ';
    wcscpy_s(sfilter + 1, countof(sfilter) - 1, filter);

    // exact mode reduces clutter by only listing items that have been used before
    // (history is non-zero) OR the filter matches the item name exactly.
    // it can be temporarily disabled by appending '*' to the end of the filter.
    exact = nr_conf_int("exact", 0);

    if (filter[len - 1] == '*') {
        filter[len - 1] = L'\0';
        len -= 1;
        exact = false;
    }

    for (i = 0; i < nr_front_list->count && count < NR_LIST_MAX_KEYS; ++i) {
        struct nr_item *item = &nr_front_list->items[i];
        char16 *match = StrStrIW(item->name, filter);
        char16 *tmatch = 0;
        if (item->targetname) tmatch = StrStrIW(item->targetname, filter);

        if (!match && !tmatch)
            continue; // fast path

        if (match == item->name && len == (int)wcslen(match))
            item->rank = 0;    // exact match
        else if (match == item->name
                || (tmatch && tmatch == item->targetname)
                || StrStrIW(item->name, sfilter))
            item->rank = 100;  // starts with filter
        else if (match)
            item->rank = 200;  // contains filter
        else if (tmatch)
            item->rank = 300;  // target filename name contains filter

        if (item->rank && !item->history) {
            if (exact)
                continue;

            // rank items that have never been opened before lower
            item->rank += 10;
        }

        item->rank -= item->history;
        nr_list_keys[count] = i;
        count += 1;
    }

    qsort(nr_list_keys, count, sizeof *nr_list_keys, nr_rank_comp);

    return count;
}

void
nr_update_list(void)
{
    char16 filter[0x100];
    int i;
    int item_h, list_h, edit_h;
    RECT rc;
    int count;

    int count_max   = nr_conf_int("list_items", 32);
    int display_max = nr_conf_int("list_height", 8);
    int len = GetWindowTextW(nr_edit_hwnd, filter, 0x100);

    if (nr_back_list_ready) {
        nr_front_list_index ^= 1;
        nr_front_list = &nr_lists[nr_front_list_index];
        nr_back_list_ready = false;
    }

    SendMessage(nr_list_hwnd, LB_RESETCONTENT, 0, 0);
    count = nr_rank_index(filter, len);
    count = min(count, count_max);

    item_h = nr_coord(NR_ITEM_H);
    list_h = min(count, display_max) * item_h + 2;
    edit_h = nr_coord(NR_EDIT_H);

    GetWindowRect(nr_host_hwnd, &rc);
    SetWindowPos(nr_host_hwnd, HWND_TOP, rc.left, rc.top, rc.right - rc.left, edit_h + list_h, 0);

    if (!count) {
        ShowWindow(nr_list_hwnd, SW_HIDE);
        return;
    }

    for (i = 0; i < count; ++i) {
        struct nr_item *item = &nr_front_list->items[nr_list_keys[i]];
        SendMessageW(nr_list_hwnd, LB_ADDSTRING, 0, (LPARAM)item->name);
    }

    // position relative to edit box

    SendMessage(nr_list_hwnd, LB_SETITEMHEIGHT, 0, nr_coord(NR_ITEM_H));
    SetWindowPos(nr_list_hwnd, 0, 0, edit_h + nr_coord(1), rc.right - rc.left, list_h,
            SWP_SHOWWINDOW | SWP_NOACTIVATE);

    SendMessage(nr_list_hwnd, LB_SETCURSEL, 0, 0);
    InvalidateRect(nr_list_hwnd, 0, true);
}

void
nr_hide(void)
{
    ShowWindow(nr_host_hwnd, SW_HIDE);
    ShowWindow(nr_edit_hwnd, SW_HIDE);
    ShowWindow(nr_list_hwnd, SW_HIDE);
}

void
nr_show(void)
{
    int x, y, w, h;
    RECT rc;
    MONITORINFO monitor_info = {sizeof monitor_info};

    nr_create_resources();

    int list_height = nr_conf_int("list_height", 8) * nr_coord(NR_ITEM_H) + 2;
    int offset_y    = nr_conf_int("list_y", 0);
    int pad         = nr_coord(nr_host_pad);

    // start indexing on backgroung thread
    nr_front_list = &nr_lists[nr_front_list_index];
    nr_back_list_ready = false;
    SetEvent(nr_index_thread_fence);

    // host
    w = nr_coord(nr_conf_int("width", 520));
    h = nr_coord(NR_EDIT_H);

    GetMonitorInfoW(nr_monitor, &monitor_info);
    rc = monitor_info.rcMonitor;
    x = rc.left + (rc.right - rc.left - w) / 2;
    y = rc.top + (rc.bottom - rc.top - h - list_height) / 2 + offset_y;

    SetWindowPos(nr_host_hwnd, HWND_TOPMOST, x, y, w, h, 0);

    // edit box
    SetWindowTextW(nr_edit_hwnd, L"");
    SetWindowPos(nr_edit_hwnd, 0, pad, pad, w - 2 * pad, h - 2 * pad, 0);

    // text vcenter
    GetClientRect(nr_edit_hwnd, &rc);
    rc.left = nr_coord(NR_ICON_W / 2);
    rc.top  = (rc.bottom - nr_font_info.tmHeight) / 2 + pad;
    rc.right -= rc.left;

    SendMessageW(nr_edit_hwnd, EM_SETRECT, 0, (LPARAM)&rc);
    SetForegroundWindow(nr_host_hwnd);
    SetFocus(nr_edit_hwnd);

    // initial list with empty filter
    nr_update_list();
    ShowWindow(nr_edit_hwnd, SW_SHOW);
    ShowWindow(nr_host_hwnd, SW_SHOW);
}

void
nr_execute(struct nr_item *item, bool runas)
{
    SHELLEXECUTEINFOW sei = {sizeof sei};
    sei.fMask = SEE_MASK_IDLIST;
    sei.lpIDList = item->pidl;
    sei.nShow = SW_SHOWNORMAL;

    // need a target path for runas
    if (runas && item->target)
        sei.lpVerb = L"runas";

    ShellExecuteExW(&sei);
    nr_write_history(item);
    nr_hide();
}

void
nr_explore(struct nr_item *item)
{
    static char16 path[0x400];
    int len;

    if (!item->targetname)
        return;

    len = item->targetname - item->target;
    memcpy(path, item->target, len * sizeof *path);

    // open file location
    if ((UINT_PTR)ShellExecuteW(0, L"explore", path, 0, 0, SW_SHOW) >= 32)
        nr_hide();
}

void
nr_show_context_menu(struct nr_item *item, HWND hwnd)
{
    POINT pos;
    int action;

    // packaged apps don't have a context menu currently
    if (!item->target)
        return;

    GetCursorPos(&pos);
    action = TrackPopupMenu(
            nr_context_menu, TPM_LEFTALIGN | TPM_RETURNCMD,
            pos.x, pos.y, 0, hwnd, 0);

    switch (action) {
    case NR_MENU_RUNAS:
        nr_execute(item, true);
        break;

    case NR_MENU_EXPLORE:
        nr_explore(item);
        break;
    }
}

LRESULT CALLBACK
nr_edit_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE)
            nr_hide();

        if (!IsWindowVisible(nr_list_hwnd))
            break;

        if (wparam == VK_DOWN || wparam == VK_UP)
            return SendMessageW(nr_list_hwnd, msg, wparam, lparam);

        // run
        if (wparam == VK_RETURN) {
            int idx = (int)SendMessageW(nr_list_hwnd, LB_GETCURSEL, 0, 0);
            if (idx != LB_ERR)
                nr_execute(&nr_front_list->items[nr_list_keys[idx]], GetKeyState(VK_CONTROL) & 0x8000);

            return 0;
        }

        break;

    case WM_CHAR:
        // ignore error chime
        if (wparam == VK_RETURN || wparam == '\n')
            return 0;
        break;

    case WM_KILLFOCUS:
        if ((HWND)wparam != nr_list_hwnd)
            nr_hide();
        break;
    }

    return CallWindowProcW(nr_edit_super_proc, hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK
nr_list_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_LBUTTONDBLCLK: {
        int idx = (int)SendMessageW(nr_list_hwnd, LB_GETCURSEL, 0, 0);
        if (idx != LB_ERR)
            nr_execute(&nr_front_list->items[nr_list_keys[idx]], false);

        break;
    }

    case WM_RBUTTONDOWN: {
        int result = (int)SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, lparam);

        if (!HIWORD(result)) {
            int idx = LOWORD(result);
            SendMessage(hwnd, LB_SETCURSEL, idx, 0);
            nr_show_context_menu(&nr_front_list->items[nr_list_keys[idx]], hwnd);
        }

        return 0;
    }

    case WM_KEYDOWN:
        if (wparam == VK_DOWN || wparam == VK_UP) {
            SendMessage(hwnd, WM_SETREDRAW, false, 0);

            CallWindowProcW(nr_list_super_proc, hwnd, msg, wparam, lparam);

            SendMessage(hwnd, WM_SETREDRAW, true, 0);
            InvalidateRect(hwnd, 0, false);
            return 0;
        }

        if (wparam == VK_RETURN) {
            return SendMessageW(nr_edit_hwnd, msg, wparam, lparam);
        }

    case WM_KILLFOCUS:
        if ((HWND)wparam != nr_edit_hwnd)
            nr_hide();
        break;
    }

    return CallWindowProcW(nr_list_super_proc, hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK
nr_host_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_HOTKEY:
        if (wparam == ID_NR_HOTKEY) {
            if (IsWindowVisible(nr_edit_hwnd))
                nr_hide();
            else
                nr_show();
        }
        break;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC hdc = (HDC)wparam;
        SetTextColor(hdc, nr_color_fg);
        SetBkColor(hdc, nr_color_bg);
        return (LRESULT)nr_brush_bg;
    }

    case WM_ERASEBKGND: {
        RECT rc;
        HDC hdc = (HDC)wparam;
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, nr_brush_bg);

        rc.top = nr_coord(NR_EDIT_H);
        rc.bottom = rc.top + nr_coord(1);
        FillRect(hdc, &rc, nr_brush_bg_border);

        return true;
    }

    case WM_MEASUREITEM:
        ((LPMEASUREITEMSTRUCT)lparam)->itemHeight = nr_coord(NR_ITEM_H);
        return true;

    case WM_DRAWITEM: {
        struct nr_item *item;
        LPDRAWITEMSTRUCT di = (LPDRAWITEMSTRUCT)lparam;
        RECT rc = di->rcItem;
        int icon_w = nr_coord(NR_ICON_W);
        int icon_x = rc.left + icon_w / 2 + nr_coord(nr_host_pad);
        int icon_y = rc.top + (nr_coord(NR_ITEM_H) - icon_w) / 2;

        if (di->itemID == -1u) return true;

        item = &nr_front_list->items[nr_list_keys[di->itemID]];

        if (di->itemState & ODS_SELECTED) {
            FillRect(di->hDC, &rc, nr_brush_bg_sel);
            SetTextColor(di->hDC, nr_color_fg_sel);
        } else {
            FillRect(di->hDC, &rc, nr_brush_bg);
            SetTextColor(di->hDC, nr_color_fg);
        }

        DrawIconEx(di->hDC, icon_x, icon_y, item->icon, icon_w, icon_w, 0, 0, DI_NORMAL);

        SetBkMode(di->hDC, TRANSPARENT);
        rc.top -= 1;

#if DEBUG
        char buf[12];
        rc.left += icon_w * 2 + nr_coord(nr_host_pad);
        snprintf(buf, sizeof buf, "%d", item->rank);
        DrawTextA(di->hDC, buf, -1, &rc, DT_SINGLELINE | DT_VCENTER);
#endif

        rc.left += icon_w * 2 + nr_coord(nr_host_pad);
        DrawTextW(di->hDC, item->name, -1, &rc, DT_SINGLELINE | DT_END_ELLIPSIS | DT_VCENTER);

        return true;
    }

    case WM_COMMAND:
        if (HIWORD(wparam) == EN_CHANGE) {
            nr_update_list();
        }
        break;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void
nr_init(void)
{
    char     *hotkey;
    int       vk_hotkey;
    HANDLE    hinst;
    HANDLE    hthread;
    WNDCLASSW wclass = {0};

    printf("[nrun] init\n");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);

    nr_front_list = &nr_lists[nr_front_list_index];

    hinst = GetModuleHandle(0);
    wclass.lpfnWndProc = nr_host_proc;
    wclass.hInstance = hinst;
    wclass.lpszClassName = L"NR_HOST";
    wclass.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassW(&wclass);

    nr_host_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"NR_HOST", L"",
            WS_POPUP | WS_BORDER, 0, 0, 0, 0, 0, 0, hinst, 0);

    hotkey = nr_conf_string("keybind", "");
    vk_hotkey = strtol(hotkey, 0, 0);

    if (!vk_hotkey)
        vk_hotkey = hotkey[0];

    if (!vk_hotkey)
        vk_hotkey = VK_SPACE;

    if (!RegisterHotKey(nr_host_hwnd, ID_NR_HOTKEY, MOD_ALT | MOD_NOREPEAT, vk_hotkey)) {
        fprintf(stderr, "[nrun] error: Already running\n");
        PostQuitMessage(0);
        return;
    }

    if (nr_conf_int("border_radius", 2)) {
        DWM_WINDOW_CORNER_PREFERENCE pref;

        if (nr_conf_int("border_radius", 2) == 1)
            pref = DWMWCP_ROUNDSMALL;
        else
            pref = DWMWCP_ROUND;

        if (DwmSetWindowAttribute(
                    nr_host_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof pref) == S_OK) {
            SetWindowLong(nr_host_hwnd, GWL_STYLE, WS_POPUP); // remove border
            nr_host_pad = 1;
        }
    }

    nr_edit_hwnd = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | ES_AUTOHSCROLL | ES_MULTILINE,
            0, 0, 100, 100, nr_host_hwnd, 0, hinst, 0);

    nr_list_hwnd = CreateWindowExW(
            0, L"LISTBOX", L"",
            WS_CHILD | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
            0, 0, 100, 100, nr_host_hwnd, 0, hinst, 0);

    nr_context_menu = CreatePopupMenu();
    AppendMenuW(nr_context_menu, MF_STRING, NR_MENU_RUNAS, L"Run as administrator\tCtrl+Return");
    AppendMenuW(nr_context_menu, MF_STRING, NR_MENU_EXPLORE, L"Open file location");

    nr_edit_super_proc = (WNDPROC)SetWindowLongPtr(nr_edit_hwnd, GWLP_WNDPROC, (LONG_PTR)nr_edit_proc);
    nr_list_super_proc = (WNDPROC)SetWindowLongPtr(nr_list_hwnd, GWLP_WNDPROC, (LONG_PTR)nr_list_proc);

    printf("[nrun] build index\n");
    nr_build_index(nr_front_list);
    printf("[nrun] index list ready\n");

    nr_index_thread_fence = CreateEventA(0, false, false, 0);
    hthread = CreateThread(0, 0, nr_index_thread_proc, 0, 0, 0);
    SetThreadPriority(hthread, THREAD_PRIORITY_LOWEST);
}
