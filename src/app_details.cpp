#include "app_details.h"
#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <memory>
#include <set>

namespace quota {
namespace {
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

bool localImage(const std::wstring& path) {
    if (path.size() < 7 || path[1] != L':' || path[2] != L'\\' ||
        _wcsicmp(path.c_str() + path.size() - 4, L".exe") != 0)
        return false;
    const auto drive = GetDriveTypeW(path.substr(0, 3).c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE)
        return false;
    const auto attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE));
}

void describe(AppImage& image) {
    DWORD ignored{};
    const DWORD size = GetFileVersionInfoSizeW(image.path.c_str(), &ignored);
    if (!size || size > 4 * 1024 * 1024)
        return;
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(image.path.c_str(), 0, size, data.data()))
        return;
    struct Translation { WORD language, page; };
    void* value{};
    UINT length{};
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", &value, &length))
        return;
    const auto translations = static_cast<const Translation*>(value);
    auto read = [&](const Translation& language, const wchar_t* field) {
        wchar_t key[100]{};
        swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\%s", language.language, language.page, field);
        void* text{};
        UINT count{};
        if (!VerQueryValueW(data.data(), key, &text, &count) || !count)
            return std::wstring{};
        std::wstring result(static_cast<const wchar_t*>(text), std::min(count - 1, 180u));
        for (auto& ch : result)
            if (ch < 32 || (ch >= 0x202a && ch <= 0x202e))
                ch = L' ';
        return result;
    };
    for (UINT i = 0; i < length / sizeof(Translation); ++i) {
        const auto lang = translations[i];
        if (!image.title.empty() && lang.language != GetUserDefaultUILanguage())
            continue;
        auto title = read(lang, L"FileDescription");
        if (title.empty())
            title = read(lang, L"ProductName");
        if (!title.empty() || image.title.empty()) {
            image.title = std::move(title);
            image.company = read(lang, L"CompanyName");
            image.version = read(lang, L"FileVersion");
            if (!image.title.empty() && lang.language == GetUserDefaultUILanguage())
                break;
        }
    }
}

std::string imageKey(const wchar_t* name) {
    std::wstring lower(wcslen(name), L'\0');
    if (lower.empty() || !LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, name, int(lower.size()),
                                        lower.data(), int(lower.size()), nullptr, nullptr, 0))
        return {};
    std::string result(lower.size() * 4, '\0');
    const auto n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, lower.data(), int(lower.size()),
                                       result.data(), int(result.size()), nullptr, nullptr);
    result.resize(n);
    return result;
}
} // namespace

AppImages runningImages(const AppReport& report, std::stop_token stop) {
    AppImages result;
    if (report.totals.empty() || stop.stop_requested())
        return result;
    const bool services = std::any_of(report.totals.begin(), report.totals.end(),
                                      [](auto& entry) { return entry.first.starts_with("svchost.exe:"); });
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0), CloseHandle);
    if (snapshot.get() == INVALID_HANDLE_VALUE) {
        snapshot.release();
        return result;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot.get(), &entry))
        return result;
    std::set<std::wstring> seen;
    std::wstring path(32768, L'\0');
    do {
        if (stop.stop_requested())
            break;
        const auto key = imageKey(entry.szExeFile);
        if (key.empty() || (!report.totals.contains(key) && !(services && key == "svchost.exe")))
            continue;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID), CloseHandle);
        DWORD length = DWORD(path.size());
        if (!process || !QueryFullProcessImageNameW(process.get(), 0, path.data(), &length))
            continue;
        auto file = path.substr(0, length);
        auto slash = file.find_last_of(L'\\');
        if (slash == file.npos || imageKey(file.c_str() + (slash + 1)) != key ||
            !seen.insert(file).second || !localImage(file))
            continue;
        AppImage image;
        image.path = std::move(file);
        describe(image);
        result[key].push_back(std::move(image));
    } while (Process32NextW(snapshot.get(), &entry));
    return result;
}

bool revealImage(const std::wstring& path) {
    if (!localImage(path))
        return false;
    auto item = ILCreateFromPathW(path.c_str());
    if (!item)
        return false;
    const auto hr = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
    ILFree(item);
    return SUCCEEDED(hr);
}
} // namespace quota
