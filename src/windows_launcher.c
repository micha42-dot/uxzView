// SPDX-License-Identifier: GPL-3.0-or-later
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>

static int launch_error(void) {
    static const char message[] = "uxzView could not start bin\\uxzView.exe. Extract the complete package.\r\n";
    DWORD written;
    HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    if (!error || error == INVALID_HANDLE_VALUE ||
        !WriteFile(error, message, sizeof(message) - 1, &written, NULL))
        MessageBoxW(NULL, L"bin\\uxzView.exe konnte nicht gestartet werden. Bitte das vollständige Paket entpacken.",
                    L"uxzView", MB_OK | MB_ICONERROR);
    return 1;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR arguments, int show) {
    (void)instance;
    (void)previous;
    (void)arguments;
    wchar_t viewer[32768];
    static const wchar_t suffix[] = L"bin\\uxzView.exe";
    DWORD size = GetModuleFileNameW(NULL, viewer, ARRAYSIZE(viewer));
    if (!size || size >= ARRAYSIZE(viewer)) return launch_error();
    while (size && viewer[size - 1] != L'\\') --size;
    if (!size || size + ARRAYSIZE(suffix) > ARRAYSIZE(viewer)) return launch_error();
    CopyMemory(viewer + size, suffix, sizeof(suffix));

    // Let Windows forward the original quoting, paths and relative working directory.
    const wchar_t *original = GetCommandLineW();
    const SIZE_T bytes = (wcslen(original) + 1) * sizeof(wchar_t);
    wchar_t *command = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!command) return launch_error();
    CopyMemory(command, original, bytes);
    STARTUPINFOW startup = {0};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = (WORD)show;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    const BOOL redirected = startup.hStdOutput && startup.hStdOutput != INVALID_HANDLE_VALUE;
    if (redirected) startup.dwFlags |= STARTF_USESTDHANDLES;
    PROCESS_INFORMATION process;
    const BOOL started = CreateProcessW(viewer, command, NULL, NULL, redirected, 0, NULL, NULL, &startup, &process);
    HeapFree(GetProcessHeap(), 0, command);
    if (!started) return launch_error();
    CloseHandle(process.hThread);
    DWORD status = 0;
    // Shell redirections and subprocess callers receive the viewer's exit code.
    if (redirected && (WaitForSingleObject(process.hProcess, INFINITE) != WAIT_OBJECT_0 ||
                      !GetExitCodeProcess(process.hProcess, &status))) status = 1;
    CloseHandle(process.hProcess);
    return (int)status;
}
