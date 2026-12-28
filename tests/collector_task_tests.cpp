#include "collector_task.h"
#include <windows.h>
#include <cassert>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <vector>
using namespace quota;
int wmain(int argc, wchar_t** argv) {
    using M = TaskMode;
    using S = TaskStatus;
    for (auto state : {S::Missing, S::Enabled, S::Disabled, S::Incomplete}) {
        for (auto action : {M::Install, M::Enable, M::Update})
            assert(!allowCollectorAction(action, state, false, true));
        assert(allowCollectorAction(M::Remove, state, false, false) == (state != S::Missing));
        assert(allowCollectorAction(M::Disable, state, false, false) == (state == S::Enabled));
        assert(allowCollectorAction(M::Install, state, true, false) == (state == S::Missing));
        assert(allowCollectorAction(M::Enable, state, true, false) == (state == S::Disabled));
        assert(!allowCollectorAction(M::Update, state, true, false));
        assert(allowCollectorAction(M::Update, state, true, true) ==
               (state == S::Enabled || state == S::Disabled));
    }
    assert(argc == 3);
    // A portable release must carry the exact helper built alongside it.
    auto exe = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    assert(exe);
    auto resource = FindResourceW(exe, MAKEINTRESOURCEW(103), RT_RCDATA);
    assert(resource);
    auto image = LockResource(LoadResource(exe, resource));
    auto size = SizeofResource(exe, resource);
    assert(image && size > 1024 && std::filesystem::file_size(argv[2]) == size);
    std::vector<char> buffer(size);
    std::ifstream input(std::filesystem::path(argv[2]), std::ios::binary);
    assert(input.read(buffer.data(), size) && std::memcmp(image, buffer.data(), size) == 0);
    FreeLibrary(exe);
    assert(sameCollectorUser(GetCurrentProcess()));
    assert(!sameCollectorUser(nullptr));
    assert(manageCollectorTask(L"install", L"invalid") == ERROR_ACCESS_DENIED);
    auto path = collectorPath();
    assert(path.ends_with(L"\\QuotaCollector.exe") && path.find(L"Collector-S-1-") != path.npos);
    // Build an unregistered definition and parse it back using the local scheduler.
    auto result = checkCollectorDefinition();
    if (result)
        std::cerr << "Definition error: " << result << '\n';
    return result ? 1 : 0;
}
