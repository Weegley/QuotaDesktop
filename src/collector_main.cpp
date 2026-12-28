#include <windows.h>
#include <shellapi.h>
#include "app_trace.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32))
        return int(GetLastError());
    int count = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args)
        return int(GetLastError());
    int result = count == 2 ? quota::runScheduledCollector(args[1]) : ERROR_INVALID_PARAMETER;
    LocalFree(args);
    return result;
}
