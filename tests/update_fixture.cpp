// The helper and both versions in the upgrade test contain no application code.
#include "update.h"
#include <wx/init.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <windows.h>

int wmain(int argc, wchar_t** argv) {
    wxInitializer wx;
    if (!wx.IsOk())
        return 2;
    std::vector<std::wstring> args(argv, argv + argc);
    if (auto exitCode = quota::RunUpdateMode(args))
        return *exitCode;
    wchar_t name[32768]{};
    if (!GetModuleFileNameW(nullptr, name, 32768))
        return 3;
    auto folder = std::filesystem::path(name).parent_path();
    if (argc == 4 && args[1] == L"--quota-update-cleanup") {
        std::ofstream(folder / "restarted.txt") << FIXTURE_VERSION;
        return 0;
    }
    if (argc != 3 || args[1] != L"--install-fixture")
        return 4;
    quota::UpdateInfo candidate;
    candidate.repository = "Weegley/QuotaDesktop";
    candidate.version = "1.0.0.11";
    candidate.assetUrl =
        "https://github.com/Weegley/QuotaDesktop/releases/download/v1.0.0.11/QuotaDesktop-Windows-x64.zip";
    candidate.size = std::filesystem::file_size(folder / "fixture.zip");
    candidate.sha256 = std::string(args[2].begin(), args[2].end());
    try {
        std::uint64_t received = 0;
        auto install = std::async(std::launch::async, [&] {
            return quota::PrepareUpdate(candidate, [&](auto count) { received = count; });
        }).get();
        if (received != candidate.size)
            return 6;
        install();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 5;
    }
    return 0;
}
