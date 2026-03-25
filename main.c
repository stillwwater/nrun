// main.c
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdio.h>
#include <objbase.h>
#include <windows.h>
#include "nrun.h"

#pragma comment(linker, "/manifestdependency:\"" \
    "type='win32' " \
    "name='Microsoft.Windows.Common-Controls' " \
    "version='6.0.0.0' " \
    "processorArchitecture='*' " \
    "publicKeyToken='6595b64144ccf1df' " \
    "language='*'\"")

int
wWinMain(HINSTANCE hinstance, HINSTANCE hprev, LPWSTR lpcmdline, int ncmdshow)
{
    MSG msg;
    wchar_t exe_path[MAX_PATH];
    wchar_t *exe_filename;

#if DEBUG
    AllocConsole();
    freopen("CONIN$", "r", stdin);
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
#endif

    CoInitialize(NULL);

    GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    exe_filename = wcsrchr(exe_path, L'\\');

    if (exe_filename)
        *exe_filename = L'\0';

    SetCurrentDirectoryW(exe_path);

    nr_init();

    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    return 0;
}
