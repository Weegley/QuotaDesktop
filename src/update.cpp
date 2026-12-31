#include "update.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <wx/wfstream.h>
#include <wx/zipstrm.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <utility>

namespace quota {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Version = std::array<unsigned short, 4>;
constexpr auto assetName = "QuotaDesktop-Windows-x64.zip";
constexpr auto executableName = L"Quota Desktop.exe";
constexpr auto directoryPrefix = L"QuotaDesktop-update-";
constexpr auto packageName = L"payload.zip";
constexpr auto candidateName = L"candidate.exe";
constexpr auto helperName = L"updater.exe";
constexpr std::size_t packageLimit = 64 * 1024 * 1024;
constexpr std::size_t executableLimit = 64 * 1024 * 1024;
constexpr std::size_t metadataLimit = 2 * 1024 * 1024;

struct UpdateFailure : std::runtime_error {
    enum class Kind { Windows, Http, Incomplete, Verification, Range, HelperStart, HelperExit };
    Kind kind;
    DWORD code;
    UpdateFailure(Kind type, DWORD number, std::string detail)
        : std::runtime_error(std::move(detail)), kind(type), code(number) {}
    bool transient() const {
        if (kind == Kind::Incomplete)
            return true;
        if (kind == Kind::Http)
            return code == 408 || code == 500 || code == 502 || code == 503 || code == 504;
        return kind == Kind::Windows &&
               (code == ERROR_WINHTTP_TIMEOUT || code == ERROR_WINHTTP_CANNOT_CONNECT ||
                code == ERROR_WINHTTP_CONNECTION_ERROR || code == ERROR_WINHTTP_RESEND_REQUEST ||
                code == ERROR_WINHTTP_NAME_NOT_RESOLVED);
    }
};

[[noreturn]] void WindowsError(const char* operation, DWORD code = GetLastError()) {
    throw UpdateFailure(UpdateFailure::Kind::Windows, code,
                        std::string(operation) + " (" + std::to_string(code) + ")");
}

int Remaining(ULONGLONG deadline) {
    const auto now = GetTickCount64();
    if (now >= deadline)
        WindowsError("GitHub request deadline", ERROR_WINHTTP_TIMEOUT);
    return static_cast<int>(std::min<ULONGLONG>(deadline - now, INT_MAX));
}

// Keep a prefix only for a known package. Metadata must be parsed as a single response.
template<class Attempt, class Delay>
std::string FetchWithRetry(Attempt attempt, Delay delay, bool allowRetry, ULONGLONG deadline,
                           const UpdateRetry& retry, const DownloadProgress& progress,
                           std::size_t packageSize, PartialUpdate* partial) {
    std::string body;
    if (partial)
        body.swap(partial->bytes);
    for (int pass = 0;; ++pass) {
        try {
            Remaining(deadline);
            attempt(body);
            return body;
        } catch (const UpdateFailure& e) {
            if (!e.transient())
                throw;
            if (!packageSize)
                body.clear();
            if (!allowRetry || pass || (packageSize && body.size() >= packageSize) ||
                GetTickCount64() + 2000 >= deadline) {
                if (partial && body.size() < packageSize)
                    partial->bytes.swap(body);
                throw;
            }
            if (progress)
                progress(body.size());
            if (retry)
                retry(e.what());
        }
        for (int i = 0; i < 10; ++i) {
            delay();
            if (progress)
                progress(body.size());
        }
    }
}

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const {
        if (handle)
            CloseHandle(handle);
    }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;

struct CloseInternet {
    void operator()(HINTERNET handle) const {
        if (handle)
            WinHttpCloseHandle(handle);
    }
};
using InternetHandle = std::unique_ptr<void, CloseInternet>;

std::wstring Widen(std::string_view value) {
    if (value.empty())
        return {};
    if (value.size() > INT_MAX)
        throw std::runtime_error("Text is too long");
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                                    nullptr, 0);
    if (!count)
        WindowsError("Invalid UTF-8");
    std::wstring result(count, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                             result.data(), count))
        WindowsError("Cannot convert UTF-8");
    return result;
}

bool SameText(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() && CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                                        static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::optional<Version> ParseVersion(std::string_view input) {
    if (input.starts_with('v'))
        input.remove_prefix(1);
    Version result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        auto sep = input.find('.');
        if ((i + 1 < result.size()) != (sep != std::string_view::npos))
            return std::nullopt;
        auto field = input.substr(0, sep);
        if (field.empty() || (field.size() > 1 && field.front() == '0'))
            return std::nullopt;
        const auto end = field.data() + field.size();
        auto parsed = std::from_chars(field.data(), end, result[i]);
        if (parsed.ptr != end || parsed.ec != std::errc{})
            return std::nullopt;
        if (sep != std::string_view::npos)
            input.remove_prefix(sep + 1);
    }
    return result;
}

std::string VersionText(const Version& v) {
    return std::to_string(v[0]) + '.' + std::to_string(v[1]) + '.' + std::to_string(v[2]) + '.' +
           std::to_string(v[3]);
}

bool ValidRepository(std::string_view repository) {
    const auto separator = repository.find('/');
    if (separator == std::string_view::npos || repository.size() > 150)
        return false;
    const auto component = [](std::string_view part) {
        return !part.empty() && part != "." && part != ".." && std::ranges::all_of(part, [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
                   ch == '_' || ch == '.';
        });
    };
    return component(repository.substr(0, separator)) && component(repository.substr(separator + 1));
}

std::string ExpectedAssetUrl(std::string_view repository, const Version& version) {
    return "https://github.com/" + std::string(repository) + "/releases/download/v" + VersionText(version) + '/' +
           assetName;
}

bool IsDigest(std::string_view s) {
    return s.size() == 64 &&
           std::ranges::all_of(s, [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); });
}

std::string Hex(const unsigned char* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        s.push_back(digits[data[i] >> 4]);
        s.push_back(digits[data[i] & 15]);
    }
    return s;
}

void VerifyAlgorithmResult(NTSTATUS status) {
    if (status < 0)
        throw std::runtime_error("Windows SHA-256 operation failed");
}

struct HashAlgorithm {
    BCRYPT_ALG_HANDLE value{};
    ~HashAlgorithm() {
        if (value)
            BCryptCloseAlgorithmProvider(value, 0);
    }
};
struct HashHandle {
    BCRYPT_HASH_HANDLE value{};
    ~HashHandle() {
        if (value)
            BCryptDestroyHash(value);
    }
};

} // namespace

std::string Sha256(std::string_view data) {
    if (data.size() > packageLimit)
        throw std::runtime_error("Hash input exceeds size limit");
    HashAlgorithm algorithm;
    VerifyAlgorithmResult(BCryptOpenAlgorithmProvider(&algorithm.value, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
    DWORD objectSize{}, returned{};
    VerifyAlgorithmResult(BCryptGetProperty(algorithm.value, BCRYPT_OBJECT_LENGTH,
                                            reinterpret_cast<PUCHAR>(&objectSize), sizeof(objectSize), &returned,
                                            0));
    std::vector<unsigned char> object(objectSize);
    HashHandle hash;
    VerifyAlgorithmResult(
        BCryptCreateHash(algorithm.value, &hash.value, object.data(), objectSize, nullptr, 0, 0));
    if (!data.empty())
        VerifyAlgorithmResult(BCryptHashData(hash.value, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                                             static_cast<ULONG>(data.size()), 0));
    std::array<unsigned char, 32> digest{};
    VerifyAlgorithmResult(BCryptFinishHash(hash.value, digest.data(), static_cast<ULONG>(digest.size()), 0));
    return Hex(digest.data(), digest.size());
}

namespace {
struct HttpUrl {
    std::wstring host, path;
};

HttpUrl ParseHttps(std::wstring_view url) {
    if (!url.starts_with(L"https://") || url.size() > 32000 ||
        url.find_first_of(L"\r\n\t#\\") != std::wstring_view::npos)
        throw std::runtime_error("Unexpected release URL");
    const auto slash = url.find(L'/', 8);
    if (slash == std::wstring_view::npos)
        throw std::runtime_error("Missing release URL path");
    return {std::wstring(url.substr(8, slash - 8)), std::wstring(url.substr(slash))};
}

std::wstring RedirectLocation(HINTERNET request) {
    DWORD bytes{};
    WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &bytes,
                        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes > 64000 || !bytes)
        throw std::runtime_error("Invalid release redirect");
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t));
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, buffer.data(), &bytes,
                             WINHTTP_NO_HEADER_INDEX))
        WindowsError("Cannot read release redirect");
    std::wstring result(buffer.data(), bytes / sizeof(wchar_t));
    if (!result.empty() && result.back() == L'\0')
        result.pop_back();
    return result;
}

std::wstring Header(HINTERNET request, DWORD field) {
    wchar_t value[128]{};
    DWORD length = sizeof(value);
    if (!WinHttpQueryHeaders(request, field, WINHTTP_HEADER_NAME_BY_INDEX, value, &length, WINHTTP_NO_HEADER_INDEX)) {
        if (GetLastError() == ERROR_WINHTTP_HEADER_NOT_FOUND)
            return {};
        WindowsError("Cannot read update header");
    }
    return std::wstring(value, length / sizeof(wchar_t));
}

void CheckPackageResponse(DWORD status, std::size_t offset, std::size_t total, const std::wstring& range,
                          const std::wstring& length, const std::wstring& encoding) {
    if (offset >= total || status != (offset ? 206u : 200u) ||
        (!length.empty() && length != std::to_wstring(total - offset)) ||
        (!encoding.empty() && _wcsicmp(encoding.c_str(), L"identity") != 0) ||
        (offset ? range != L"bytes " + std::to_wstring(offset) + L"-" + std::to_wstring(total - 1) +
                           L"/" + std::to_wstring(total) : !range.empty()))
        throw UpdateFailure(UpdateFailure::Kind::Range, status, "Unexpected package range or size");
}

void DownloadOnce(std::wstring url, std::size_t limit, bool api, const DownloadProgress& progress,
                         bool rawFile, ULONGLONG deadline, std::string& body) {
    Remaining(deadline);
    InternetHandle session(WinHttpOpen(L"QuotaDesktop", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session)
        WindowsError("Cannot open update connection");
    auto timeouts = [&](HINTERNET handle) {
        const int left = Remaining(deadline);
        if (!WinHttpSetTimeouts(handle, std::min(5000, left), std::min(5000, left),
                                std::min(10000, left), std::min(15000, left)))
            WindowsError("Cannot set update timeouts");
    };
    for (int redirects = 0; redirects < 5; ++redirects) {
        if (progress)
            progress(body.size());
        timeouts(session.get());
        const auto parsed = ParseHttps(url);
        const bool validHost = api ? parsed.host == L"api.github.com"
                                   : parsed.host == L"github.com" ||
                                         parsed.host == L"release-assets.githubusercontent.com" ||
                                         parsed.host == L"objects.githubusercontent.com";
        if (!validHost)
            throw std::runtime_error("Release source is outside GitHub");
        InternetHandle connection(
            WinHttpConnect(session.get(), parsed.host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connection)
            WindowsError("Cannot access GitHub");
        InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", parsed.path.c_str(), nullptr,
                                                  WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                  WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE));
        if (!request)
            WindowsError("Cannot prepare update request");
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)))
            WindowsError("Cannot restrict release redirection");
        DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
            WindowsError("Cannot isolate update request");
        const wchar_t* headers = rawFile ? L"Accept: application/vnd.github.raw+json\r\n"
                                 : api ? L"Accept: application/vnd.github+json\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS;
        timeouts(request.get());
        std::wstring packageHeaders;
        if (!api) {
            packageHeaders = L"Accept-Encoding: identity\r\n";
            if (!body.empty())
                packageHeaders += L"Range: bytes=" + std::to_wstring(body.size()) + L"-\r\n";
            headers = packageHeaders.c_str();
        }
        if (!WinHttpSendRequest(request.get(), headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA,
                                0, 0, 0))
            WindowsError("GitHub send");
        timeouts(request.get());
        if (!WinHttpReceiveResponse(request.get(), nullptr))
            WindowsError("GitHub receive");
        Remaining(deadline);
        DWORD status{}, size = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
            WindowsError("Cannot read GitHub status");
        if (!api && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            url = RedirectLocation(request.get());
            continue;
        }
        if (!api && (status == 200 || status == 206 || status == 416))
            CheckPackageResponse(status, body.size(), limit, Header(request.get(), WINHTTP_QUERY_CONTENT_RANGE),
                                 Header(request.get(), WINHTTP_QUERY_CONTENT_LENGTH),
                                 Header(request.get(), WINHTTP_QUERY_CONTENT_ENCODING));
        else if (status != 200)
            throw UpdateFailure(UpdateFailure::Kind::Http, status, "GitHub HTTP " + std::to_string(status));
        std::array<char, 32768> buffer{};
        for (;;) {
            timeouts(request.get());
            DWORD received{};
            if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &received))
                WindowsError("Cannot read update response");
            if (!received) {
                Remaining(deadline);
                if (!api && body.size() != limit)
                    throw UpdateFailure(UpdateFailure::Kind::Incomplete, 0, "Incomplete update package");
                return;
            }
            if (received > limit - body.size())
                throw std::runtime_error("Update response exceeds size limit");
            body.append(buffer.data(), received);
            if (progress)
                progress(body.size());
        }
    }
    throw std::runtime_error("Too many release redirects");
}

std::string Download(const std::wstring& url, std::size_t limit, bool api, ULONGLONG deadline,
                     const UpdateRetry& retry, const DownloadProgress& progress = {}, bool rawFile = false,
                     bool allowRetry = true, PartialUpdate* partial = nullptr) {
    return FetchWithRetry([&](std::string& bytes) {
        return DownloadOnce(url, limit, api, progress, rawFile, deadline, bytes);
    }, [] { Sleep(100); }, allowRetry, deadline, retry, progress, api ? 0 : limit, partial);
}

std::string JsonText(const Json& object, const char* key) {
    const auto item = object.find(key);
    return item != object.end() && item->is_string() ? item->get<std::string>() : std::string{};
}

bool JsonTrue(const Json& object, const char* key) {
    const auto item = object.find(key);
    return item != object.end() && item->is_boolean() && item->get<bool>();
}

Json GithubJson(std::string_view repo, std::string_view path, ULONGLONG deadline, const UpdateRetry& retry) {
#ifdef QUOTA_GUI_UPGRADE_TEST
    (void)repo;
    (void)deadline;
    (void)retry;
    auto value = Json::parse(std::ifstream(path == "/latest" ? "latest.json" : "history.json"), nullptr, false);
#else
    auto value = Json::parse(
        Download(Widen("https://api.github.com/repos/" + std::string(repo) + "/releases" + std::string(path)),
                 metadataLimit, true, deadline, retry, {}, false, path == "/latest"),
        nullptr, false);
#endif
    if (value.is_discarded())
        throw std::runtime_error("Invalid GitHub release metadata");
    return value;
}

std::string_view LocalizedNotes(std::string_view notes, bool russian) {
    const auto english = std::min(notes.find("### What's new"), notes.find("### What’s new"));
    const auto ru = notes.find("### Что нового");
    auto begin = russian ? ru : english;
    if (begin == std::string_view::npos)
        begin = russian ? english : ru;
    if (begin == std::string_view::npos)
        return notes; // An older, single-language release.
    begin = notes.find_first_of("\r\n", begin);
    if (begin == std::string_view::npos)
        return {};
    notes.remove_prefix(begin);
    const auto end = std::min({notes.find("\n### "), notes.find("\n## "), notes.find("\n# ")});
    return notes.substr(0, end);
}

std::string FormatNotes(std::string_view notes, std::set<std::string>& seen) {
    std::string body;
    bool blank = false;
    size_t skipLevel = 0;
    while (!notes.empty()) {
        const auto end = notes.find_first_of("\r\n");
        auto line = notes.substr(0, end);
        notes.remove_prefix(line.size());
        if (notes.starts_with('\r'))
            notes.remove_prefix(1);
        if (notes.starts_with('\n'))
            notes.remove_prefix(1);
        line = line.substr(0, line.find_last_not_of(" \t") + 1);
        if (line.empty()) {
            blank = !body.empty();
            continue;
        }
        if (line.starts_with('#')) {
            const auto level = line.find_first_not_of('#');
            if (level == std::string_view::npos || (skipLevel && level > skipLevel))
                continue;
            line.remove_prefix(level);
            line.remove_prefix(std::min(line.size(), line.find_first_not_of(" \t")));
            const auto heading = line.substr(0, line.find_first_of(" :"));
            const bool skip = heading == "Website" || heading == "Web" || heading == "Site" || heading == "SEO" ||
                              heading == "Сайт" || line.starts_with("GitHub Pages") ||
                              line.starts_with("What's Changed");
            skipLevel = skip ? level : 0;
            if (line.empty() || line == "Changes" ||
                (line.find('.') != std::string_view::npos &&
                 line.find_first_not_of("vV0123456789.") == std::string_view::npos))
                continue;
        }
        if (skipLevel || line.starts_with("**Full Changelog**"))
            continue;
        const bool bullet = line.starts_with("- ") || line.starts_with("* ");
        if (bullet) {
            line.remove_prefix(2);
            line.remove_prefix(std::min(line.size(), line.find_first_not_of(" \t")));
        }
        std::string text;
        while (!line.empty()) {
            if (line.starts_with("**")) {
                line.remove_prefix(2);
                continue;
            }
            if (line.front() != '`')
                text += line.front();
            line.remove_prefix(1);
        }
        if (text.empty() || (bullet && !seen.insert(text).second))
            continue;
        if (!body.empty())
            body += blank ? "\n\n" : "\n";
        blank = false;
        if (bullet)
            body += "• ";
        body += text;
    }
    return body;
}

using ReleaseHistory = std::map<Version, std::string>;

// Read the immutable file at the release tag, not a work-in-progress section on main.
// The tag precedes the bot commit, so the latest notes come from the release itself.
ReleaseHistory TaggedHistory(std::string_view text, const Version& installed, const Version& published) {
    ReleaseHistory history;
    bool numbered = false;
    while (text.starts_with("## v")) {
        const auto end = text.find_first_of("\r\n");
        if (end == text.npos)
            break;
        const auto next = text.find("\n## v", end);
        const auto heading = text.substr(3, end - 3);
        auto version = ParseVersion(heading);
        const auto section = text.substr(0, next);
        if (version) {
            numbered = true;
        } else if (section.find("\n> [v") != text.npos) {
            // Older tags grouped several build links under a single heading.
            // Leave those to the API, but retain the pre-GitHub history below.
            numbered = true;
        } else if (numbered) {
            // Early local versions predate release tags. Only include historical
            // sections below the numbered releases, never the pending header.
            auto legacy = ParseVersion(std::string(heading) + ".0");
            if (legacy && *legacy < Version{1, 0, 12, 0})
                version = legacy;
        }
        if (version && *version >= installed && *version < published) {
            if (section.find("### What's new") == text.npos || section.find("### Что нового") == text.npos ||
                !history.emplace(*version, section).second)
                return {};
        }
        if (next == text.npos)
            break;
        text.remove_prefix(next + 1);
    }
    return history;
}

std::string TaggedChangelog(std::string_view repository, const Version& published, ULONGLONG deadline) {
#ifdef QUOTA_GUI_UPGRADE_TEST
    (void)repository;
    (void)published;
    (void)deadline;
    std::ifstream input("history.md", std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
#else
    return Download(Widen("https://api.github.com/repos/" + std::string(repository) +
                          "/contents/CHANGELOG.md?ref=v" + VersionText(published)), metadataLimit, true, deadline, {}, {}, true, false);
#endif
}

std::string ChangesSince(const ReleaseHistory& history, const Version& installed, bool russian) {
    // Seed the set with already-installed bullets. A cumulative change belongs
    // to the first build that shipped it, including within one base version.
    std::set<std::string> seen;
    std::optional<Version> previous;
    std::vector<std::string> sections;
    for (const auto& [version, notes] : history) {
        if (previous && !std::equal(previous->begin(), previous->begin() + 3, version.begin()))
            seen.clear();
        previous = version;
        const auto localized = LocalizedNotes(notes, russian);
        auto body = FormatNotes(localized, seen);
        if (version <= installed)
            continue;
        if (body.empty()) {
            std::set<std::string> empty;
            if (FormatNotes(localized, empty).empty())
                body = russian ? "Описание выпуска отсутствует." : "No release notes provided.";
            else
                body = russian ? "Описание повторяет предыдущие сборки." : "Notes repeat earlier builds.";
        }
        auto number = VersionText(version);
        if (version < Version{1, 0, 12, 0} && version[3] == 0)
            number.resize(number.size() - 2); // Historical three-part version.
        sections.push_back("v" + number + "\n" + body);
    }
    std::string result;
    for (auto it = sections.rbegin(); it != sections.rend(); ++it) {
        if (!result.empty())
            result += "\n\n";
        result += *it;
    }
    if (result.empty())
        return russian ? "Для этой версии нет описания изменений."
                       : "No release notes available for this version.";
    return result;
}

template <class FetchPage>
std::string ReleaseNotes(const Json& latest, const Version& installed, const Version& published, bool russian,
                         FetchPage fetchPage, ReleaseHistory history = {}) {
    history[published] = JsonText(latest, "body");
    try {
        // Releases may be published out of version order and local builds
        // have no matching tag. Only a short page establishes the end.
        std::size_t bytes = 0;
        for (unsigned page = 1; ; ++page) {
            if (page > 50)
                throw std::runtime_error("Release history page limit");
            const auto list = fetchPage(page);
            if (!list.is_array())
                throw std::runtime_error("Invalid GitHub release list");
            for (const auto& item : list) {
                if (JsonTrue(item, "draft") || JsonTrue(item, "prerelease"))
                    continue;
                auto version = ParseVersion(JsonText(item, "tag_name"));
                if (!version || *version < installed || *version >= published || history.contains(*version))
                    continue;
                auto body = JsonText(item, "body");
                bytes += body.size();
                if (bytes > 8 * 1024 * 1024)
                    throw std::runtime_error("Release history size limit");
                history.emplace(*version, std::move(body));
            }
            if (list.size() < 25)
                break;
        }
    } catch (const std::runtime_error&) {
        // History is optional. Never replace the verified latest metadata with
        // fields from the release list or suppress an otherwise valid update.
        const auto partial = russian ? "Не удалось загрузить всю историю. Показаны доступные выпуски.\n\n"
                                     : "Incomplete release history. Showing available releases.\n\n";
        return partial + ChangesSince(history, installed, russian);
    }
    return ChangesSince(history, installed, russian);
}

UpdateInfo ReadReleaseAsset(const Json& release, std::string_view repository, const Version& version) {
    const auto assets = release.find("assets");
    if (assets == release.end() || !assets->is_array())
        throw std::runtime_error("Missing release assets");
    const std::string expected = ExpectedAssetUrl(repository, version);
    for (const auto& asset : *assets) {
        if (JsonText(asset, "name") != assetName)
            continue;
        auto url = JsonText(asset, "browser_download_url");
        auto digest = JsonText(asset, "digest");
        auto size = asset.find("size");
        if (url != expected || !digest.starts_with("sha256:") || !IsDigest(std::string_view(digest).substr(7)) ||
            size == asset.end() || !size->is_number_unsigned() || size->get<std::uint64_t>() == 0 ||
            size->get<std::uint64_t>() > packageLimit)
            throw std::runtime_error("Invalid portable release asset metadata");
        return {VersionText(version),      {},
                JsonText(release, "name"), std::move(url),
                digest.substr(7),          size->get<std::uint64_t>(),
                std::string(repository)};
    }
    throw std::runtime_error("Portable package missing from GitHub release");
}

std::wstring CurrentImage() {
    std::vector<wchar_t> path(32768);
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!size || size >= path.size())
        WindowsError("Cannot find Quota Desktop executable");
    return {path.data(), size};
}

std::wstring ImageFromProcess(HANDLE process) {
    std::vector<wchar_t> path(32768);
    DWORD size = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &size))
        WindowsError("Cannot identify update parent");
    return {path.data(), size};
}

Version ExecutableVersion(const fs::path& path) {
    DWORD reserved{};
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &reserved);
    if (!size || size > 1024 * 1024)
        throw std::runtime_error("No executable version resource");
    std::vector<unsigned char> bytes(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, bytes.data()))
        WindowsError("Cannot read executable version");
    void* value{};
    UINT length{};
    if (!VerQueryValueW(bytes.data(), L"\\", &value, &length) || length < sizeof(VS_FIXEDFILEINFO))
        throw std::runtime_error("Invalid executable version resource");
    const auto* info = static_cast<const VS_FIXEDFILEINFO*>(value);
    if (info->dwSignature != VS_FFI_SIGNATURE || info->dwFileType != VFT_APP ||
        info->dwProductVersionMS != info->dwFileVersionMS || info->dwProductVersionLS != info->dwFileVersionLS)
        throw std::runtime_error("Unexpected executable version resource");
    return {HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS),
            LOWORD(info->dwFileVersionLS)};
}

std::string LoadFile(const fs::path& path, std::size_t limit = executableLimit) {
    auto size = fs::file_size(path);
    if (size == 0 || size > limit)
        throw std::runtime_error("Invalid update file size");
    std::ifstream file(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) || file.peek() != EOF)
        throw std::runtime_error("Cannot read update file");
    return bytes;
}

void SaveFile(const fs::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file)
        throw std::runtime_error("Cannot write update file");
}

fs::path TempDirectory() {
    std::vector<wchar_t> path(32768);
    DWORD size = GetTempPathW(static_cast<DWORD>(path.size()), path.data());
    if (!size || size >= path.size())
        WindowsError("Cannot find temporary directory");
    // QueryFullProcessImageName resolves directory junctions. Use the same physical
    // temp root when creating and later validating the helper's workspace.
    std::error_code ec;
    auto root = fs::canonical(fs::path(std::wstring(path.data(), size)), ec);
    if (ec)
        throw std::runtime_error("Cannot resolve temporary directory (" + std::to_string(ec.value()) + ")");
    return root.has_filename() ? root : root.parent_path();
}

bool SafeWorkspace(const fs::path& path) {
    const std::wstring name = path.filename().native();
    const auto suffix =
        std::wstring_view(name).substr(std::min(name.size(), std::wstring_view(directoryPrefix).size()));
    const auto attributes = GetFileAttributesW(path.c_str());
    return SameText(path.parent_path().native(), TempDirectory().native()) && name.starts_with(directoryPrefix) &&
           suffix.size() == 32 &&
           std::ranges::all_of(
               suffix, [](wchar_t ch) { return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f'); }) &&
           attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

fs::path CreateWorkspace() {
    std::array<unsigned char, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) <
        0)
        throw std::runtime_error("Cannot allocate temporary update folder");
    auto folder = TempDirectory() / (directoryPrefix + Widen(Hex(bytes.data(), bytes.size())));
    if (!CreateDirectoryW(folder.c_str(), nullptr))
        WindowsError("Cannot create update folder");
    return folder;
}

void RemoveWorkspace(const fs::path& folder) noexcept {
    try {
        if (!SafeWorkspace(folder))
            return;
        std::error_code error;
        for (auto name : {packageName, candidateName, helperName}) {
            // Process exit can precede release of the executable image mapping.
            const auto file = folder / name;
            for (int attempt = 0; attempt < 12; ++attempt) {
                fs::remove(file, error);
                if (!error || (error.value() != ERROR_SHARING_VIOLATION && error.value() != ERROR_ACCESS_DENIED))
                    break;
                Sleep(100);
            }
        }
        fs::remove(folder, error);
    } catch (...) {
    }
}

struct Workspace {
    fs::path path;
    bool owned = true;
    ~Workspace() {
        if (owned)
            RemoveWorkspace(path);
    }
};

void ReadArchive(const fs::path& archive, const fs::path& target) {
    wxFFileInputStream input(wxString(archive.c_str()));
    if (!input.IsOk())
        throw std::runtime_error("Cannot open portable ZIP");
    wxZipInputStream zip(input);
    std::unique_ptr<wxZipEntry> entry(zip.GetNextEntry());
    if (!entry || entry->IsDir() || entry->GetName(wxPATH_UNIX) != executableName ||
        entry->GetSize() > static_cast<wxFileOffset>(executableLimit))
        throw std::runtime_error("Portable ZIP has an unexpected entry");
    std::string bytes;
    std::array<char, 32768> buffer{};
    do {
        zip.Read(buffer.data(), buffer.size());
        const auto count = zip.LastRead();
        if (count > executableLimit - bytes.size())
            throw std::runtime_error("Portable EXE exceeds size limit");
        bytes.append(buffer.data(), count);
    } while (zip.GetLastError() == wxSTREAM_NO_ERROR && zip.LastRead() != 0);
    if (zip.GetLastError() != wxSTREAM_EOF || bytes.empty() ||
        (entry->GetSize() >= 0 && static_cast<wxFileOffset>(bytes.size()) != entry->GetSize()) ||
        std::unique_ptr<wxZipEntry>(zip.GetNextEntry()) || zip.GetLastError() != wxSTREAM_EOF)
        throw std::runtime_error("Portable ZIP is incomplete or contains extra entries");
    SaveFile(target, bytes);
}

std::wstring QuoteArgument(std::wstring_view value) {
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (wchar_t ch : value) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        result.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        result.push_back(ch);
        slashes = 0;
    }
    result.append(2 * slashes, L'\\');
    result.push_back(L'"');
    return result;
}

struct ChildProcess {
    Handle process, event;
};

ChildProcess SpawnWithParentHandle(const fs::path& image, std::wstring_view operation,
                                   const std::vector<std::wstring>& arguments) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle ready(CreateEventW(&security, TRUE, FALSE, nullptr));
    if (!ready)
        WindowsError("Cannot prepare update startup event");
    HANDLE duplicated{};
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &duplicated,
                         SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0))
        WindowsError("Cannot transfer parent process handle");
    Handle parent(duplicated);
    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes)
        WindowsError("Cannot allocate update process attributes");
    // operator new supplies the alignment required by Windows for the attribute list.
    struct FreeAttributes {
        void operator()(void* p) const { ::operator delete(p); }
    };
    std::unique_ptr<void, FreeAttributes> store(::operator new(bytes));
    struct Attributes {
        LPPROC_THREAD_ATTRIBUTE_LIST value{};
        ~Attributes() {
            if (value)
                DeleteProcThreadAttributeList(value);
        }
    } attributes;
    auto list = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(store.get());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes))
        WindowsError("Cannot initialize update process attributes");
    attributes.value = list;
    HANDLE inherited[] = {duplicated, ready.get()};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited),
                                   nullptr, nullptr))
        WindowsError("Cannot isolate update process handles");

    std::wstring command = QuoteArgument(image.native()) + L' ' + QuoteArgument(operation) + L' ' +
                           std::to_wstring(reinterpret_cast<std::uintptr_t>(duplicated));
    command += L' ' + std::to_wstring(reinterpret_cast<std::uintptr_t>(ready.get()));
    for (const auto& arg : arguments)
        command += L' ' + QuoteArgument(arg);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = list;
    PROCESS_INFORMATION process{};
    const auto workingDirectory = image.parent_path();
    if (!CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                        nullptr, workingDirectory.c_str(), &startup.StartupInfo, &process))
        WindowsError("Cannot start update process");
    CloseHandle(process.hThread);
    return {Handle(process.hProcess), std::move(ready)};
}

void StartWithParentHandle(const fs::path& image, std::wstring_view operation,
                           const std::vector<std::wstring>& arguments) {
    auto [child, ready] = SpawnWithParentHandle(image, operation, arguments);
    HANDLE startupEvents[] = {ready.get(), child.get()};
    if (WaitForMultipleObjects(2, startupEvents, FALSE, 20000) != WAIT_OBJECT_0) {
        // A helper that never announced readiness cannot safely take over later.
        TerminateProcess(child.get(), 1);
        WaitForSingleObject(child.get(), 5000);
        throw UpdateFailure(UpdateFailure::Kind::HelperStart, 0, "Update helper did not start");
    }
}

Handle ParseInheritedHandle(std::wstring_view value) {
    if (value.empty() || value.find_first_not_of(L"0123456789") != std::wstring_view::npos)
        throw std::runtime_error("Invalid update process handle");
    auto address = std::stoull(std::wstring(value));
    if (address == 0 || address == std::numeric_limits<std::uintptr_t>::max())
        throw std::runtime_error("Invalid update process handle");
    return Handle(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(address)));
}

void WaitForParent(HANDLE parent, DWORD timeout) {
    if (WaitForSingleObject(parent, timeout) != WAIT_OBJECT_0)
        throw UpdateFailure(UpdateFailure::Kind::HelperExit, 0, "The running Quota Desktop instance could not exit for the update");
}

void RestartAndCleanup(const fs::path& destination, bool cleanupOnly) {
    StartWithParentHandle(destination, cleanupOnly ? L"--quota-update-cleanup-only" : L"--quota-update-cleanup",
                          {});
}

void ApplyUpdate(HANDLE parent, HANDLE ready, const std::wstring& expectedPath, std::string_view newVersion,
                 std::string_view candidateHash) {
    const fs::path current(CurrentImage());
    const auto folder = current.parent_path();
    if (!SameText(current.filename().native(), helperName) || !SafeWorkspace(folder) ||
        !SameText(ImageFromProcess(parent), expectedPath))
        throw std::runtime_error("Unexpected Quota Desktop update path");
    const fs::path destination(expectedPath);
    if (!destination.is_absolute() || destination == current)
        throw std::runtime_error("Invalid update destination");
    const fs::path candidate = folder / candidateName;
    const auto expected = ParseVersion(newVersion);
    if (!expected || !IsDigest(candidateHash) || ExecutableVersion(candidate) != *expected ||
        Sha256(LoadFile(candidate)) != candidateHash)
        throw std::runtime_error("Update candidate failed verification");
    const auto oldHash = Sha256(LoadFile(current));
    const auto oldVersion = ExecutableVersion(current);
    if (*expected <= oldVersion)
        throw std::runtime_error("This update is no longer newer");

    if (!SetEvent(ready))
        WindowsError("Cannot initialize update helper");
    WaitForParent(parent, 60000);
    if (ExecutableVersion(destination) != oldVersion || Sha256(LoadFile(destination)) != oldHash)
        throw std::runtime_error("The executable changed while waiting to install the update");

    // Place the replacement on the destination volume before the atomic replacement.
    // The unique names are removed before restarting, including on rollback.
    const auto stem = folder.filename().native();
    const fs::path stage = destination.parent_path() / (L'.' + stem + L".new");
    const fs::path backup = destination.parent_path() / (L'.' + stem + L".old");
    bool stageCreated = false;
    bool newInstalled = false;
    try {
        if (!CopyFileW(candidate.c_str(), stage.c_str(), TRUE))
            WindowsError("Cannot prepare replacing the executable");
        stageCreated = true;
        if (Sha256(LoadFile(stage)) != candidateHash)
            throw std::runtime_error("Staged executable failed verification");
        for (int attempt = 0; attempt < 12; ++attempt) {
            if (ReplaceFileW(destination.c_str(), stage.c_str(), backup.c_str(), 0, nullptr, nullptr)) {
                newInstalled = true;
                stageCreated = false;
                break;
            }
            const DWORD code = GetLastError();
            if (attempt == 11 || (code != ERROR_SHARING_VIOLATION && code != ERROR_ACCESS_DENIED))
                WindowsError("Cannot replace the executable");
            Sleep(125);
        }
        RestartAndCleanup(destination, false);
    } catch (...) {
        if (stageCreated)
            DeleteFileW(stage.c_str());
        if (newInstalled || GetFileAttributesW(backup.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!MoveFileExW(backup.c_str(), destination.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                // Keep the old EXE intact if Windows prevents the rollback.
                throw std::runtime_error(
                    "Automatic rollback failed. The previous executable remains in the adjacent .old file");
            }
        }
        throw;
    }
    // The replacement removes the backup after this helper exits.
}

void ShowUpdateError(const std::exception& exception) noexcept {
#ifdef QUOTA_UPDATE_FIXTURE
    std::fprintf(stderr, "%s\n", exception.what());
    return;
#endif
    try {
        const bool ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
        const auto message = Widen(UpdateErrorMessage(exception, ru));
        MessageBoxW(nullptr, message.c_str(), ru ? L"Обновление Quota Desktop" : L"Quota Desktop update",
                    MB_OK | MB_ICONERROR);
    } catch (...) {
        MessageBoxW(nullptr, L"The update could not be completed.", L"Quota Desktop update", MB_OK | MB_ICONERROR);
    }
}

} // namespace

bool ClientWatch::ensure(std::uint64_t tick) noexcept {
    if (child && WaitForSingleObject(child, 0) == WAIT_TIMEOUT)
        return true;
    if (tick < nextStart)
        return true;
    stop();
    nextStart = tick + 60000;
#ifndef QUOTA_UPDATE_FIXTURE
    // Never extend an explicit "Run as administrator" launch past a crash.
    TOKEN_ELEVATION_TYPE type{};
    DWORD size{};
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenElevationType, &type, sizeof(type), &size) ||
        type == TokenElevationTypeFull) {
        nextStart = UINT64_MAX;
        return false;
    }
#endif
    try {
        auto pair = SpawnWithParentHandle(CurrentImage(), L"--watch-client", {});
        child = pair.process.release();
        cancel = pair.event.release();
        return true;
    } catch (...) {
        return false;
    }
}

void ClientWatch::stop() noexcept {
    nextStart = 0;
    if (child) {
        SetEvent(cancel);
        WaitForSingleObject(child, 3000);
        CloseHandle(child);
        CloseHandle(cancel);
        child = cancel = nullptr;
    }
}

static bool crashExit(DWORD code) {
    // Do not resurrect normal exits, Task Manager termination or logoff.
    if (code == 0xe06d7363u || code == 0x40000015u) // Unhandled MSVC exception or fatal application exit.
        return true;
    return (code & 0xf0000000u) == 0xc0000000u && code != 0xc000013au &&
           code != 0xc000010au && code != 0xc0000142u;
}

int WatchClient(const std::vector<std::wstring>& args) noexcept {
    try {
        auto parent = ParseInheritedHandle(args.at(2));
        if (!GetProcessId(parent.get()) || GetProcessId(parent.get()) == GetCurrentProcessId())
            return ERROR_INVALID_HANDLE;
        auto cancel = ParseInheritedHandle(args.at(3));
        const auto image = CurrentImage();
        if (ImageFromProcess(parent.get()) != image)
            return ERROR_INVALID_HANDLE;
        HANDLE events[]{cancel.get(), parent.get()};
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
            return 0;
        DWORD code{};
        if (!GetExitCodeProcess(parent.get(), &code) || !crashExit(code) ||
            WaitForSingleObject(cancel.get(), 2000) != WAIT_TIMEOUT || GetSystemMetrics(SM_SHUTTINGDOWN))
            return 0;
        auto command = QuoteArgument(image) + L" --recover-client";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                            &startup, &info))
            return int(GetLastError());
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        return 0;
    } catch (...) {
        return ERROR_INVALID_PARAMETER;
    }
}

std::string UpdateErrorMessage(const std::exception& error, bool ru) {
    const auto* failure = dynamic_cast<const UpdateFailure*>(&error);
    if (!failure)
        return error.what();
    const auto code = failure->code;
    if (failure->kind == UpdateFailure::Kind::HelperStart)
        return ru ? "Не удалось запустить помощник обновления." : error.what();
    if (failure->kind == UpdateFailure::Kind::HelperExit)
        return ru ? "Программа не закрылась вовремя для установки обновления." : error.what();
    if (failure->kind == UpdateFailure::Kind::Range)
        return ru ? "Сервер вернул неверный диапазон или размер файла. Загрузка остановлена."
                  : "Unexpected file range or size. Download stopped.";
    if (failure->kind == UpdateFailure::Kind::Verification)
        return ru ? "Проверка пакета не пройдена. Установка отменена."
                  : "Package verification failed. Installation cancelled.";
    if (failure->kind == UpdateFailure::Kind::Incomplete)
        return ru ? "Архив получен не полностью. Повторите загрузку."
                  : "Incomplete package. Try downloading again.";
    if (failure->kind == UpdateFailure::Kind::Http) {
        const auto prefix = "GitHub HTTP " + std::to_string(code) + ". ";
        if (code == 429)
            return prefix + (ru ? "Слишком много запросов. Повторите позже." : "Too many requests. Try later.");
        if (code == 403)
            return prefix + (ru ? "Доступ ограничен." : "Access restricted.");
        if (code == 404)
            return prefix + (ru ? "Выпуск или файл не найден." : "Release or file not found.");
        return prefix + (ru ? "Повторите позже." : "Try again later.");
    }
    std::string message;
    switch (code) {
    case ERROR_WINHTTP_TIMEOUT:
        message = ru ? "Истекло время ожидания ответа GitHub." : "GitHub request timed out.";
        break;
    case ERROR_WINHTTP_CANNOT_CONNECT:
    case ERROR_WINHTTP_CONNECTION_ERROR:
    case ERROR_WINHTTP_RESEND_REQUEST:
        message = ru ? "Нет связи с GitHub. Проверьте подключение." : "Cannot reach GitHub. Check your connection.";
        break;
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        message = ru ? "DNS не смог определить адрес сервера." : "Could not resolve the server address.";
        break;
    case ERROR_WINHTTP_SECURE_FAILURE:
        message = ru ? "Не удалось проверить защищённое соединение с GitHub." : "GitHub TLS verification failed.";
        break;
    case ERROR_ACCESS_DENIED:
        message = ru ? "Windows отказала в доступе к файлу обновления." : "Windows denied access to the update file.";
        break;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        message = ru ? "Файл занят другой программой." : "Another application is using the file.";
        break;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        message = ru ? "Недостаточно места на диске." : "Not enough disk space.";
        break;
    default:
        return error.what();
    }
    return message + " (" + std::to_string(code) + ")";
}

bool IsNewerVersion(std::string_view candidate, std::string_view installed) {
    auto a = ParseVersion(candidate), b = ParseVersion(installed);
    return a && b && *a > *b;
}

std::optional<UpdateInfo> CheckForUpdate(std::string_view currentVersion, std::string_view repository,
                                         bool russian, const UpdateRetry& retry) {
    const auto deadline = GetTickCount64() + 30000;
    const auto installed = ParseVersion(currentVersion);
    if (!installed || !ValidRepository(repository))
        throw std::runtime_error("Invalid update configuration");
    auto latest = GithubJson(repository, "/latest", deadline, retry);
    const auto tag = JsonText(latest, "tag_name");
    const auto published = ParseVersion(tag);
    if (!published || !tag.starts_with('v') || JsonTrue(latest, "draft") || JsonTrue(latest, "prerelease"))
        throw std::runtime_error("Unexpected stable release version");
    if (*published <= *installed)
        return std::nullopt;
    auto result = ReadReleaseAsset(latest, repository, *published);

    ReleaseHistory history;
    try {
        history = TaggedHistory(TaggedChangelog(repository, *published, deadline), *installed, *published);
    } catch (const std::runtime_error&) {
        // Tags created before the numbered changelog may not contain the file.
    }
    // A tag can precede the previous workflow's changelog commit. Supplement
    // its snapshot with stable releases, without replacing authored sections.
    result.notes = ReleaseNotes(latest, *installed, *published, russian, [&](unsigned page) {
        return GithubJson(repository, "?per_page=25&page=" + std::to_string(page), deadline, {});
    }, std::move(history));
    return result;
}

std::function<void()> PrepareUpdate(const UpdateInfo& update, const DownloadProgress& progress,
                                    const UpdateRetry& retry, PartialUpdate* partial) {
    const auto version = ParseVersion(update.version);
    // The worker checks this path through QueryFullProcessImageName too.
    const fs::path current(ImageFromProcess(GetCurrentProcess()));
    if (!version || *version <= ExecutableVersion(current) || !ValidRepository(update.repository) ||
        update.assetUrl != ExpectedAssetUrl(update.repository, *version) || update.size == 0 ||
        update.size > packageLimit || !IsDigest(update.sha256))
        throw std::runtime_error("Invalid update selection");

    auto workspace = std::shared_ptr<Workspace>(new Workspace{CreateWorkspace()});
    const auto archive = workspace->path / packageName;
    const auto candidate = workspace->path / candidateName;
    const auto helper = workspace->path / helperName;
#ifdef QUOTA_UPDATE_FIXTURE
    (void)partial;
    (void)retry;
    auto bytes = LoadFile(current.parent_path() / L"fixture.zip");
    if (progress)
        progress(bytes.size());
#else
    if (partial && (partial->sha256 != update.sha256 || partial->bytes.size() >= update.size))
        *partial = {update.sha256, {}};
    auto bytes = Download(Widen(update.assetUrl), static_cast<std::size_t>(update.size), false,
                          GetTickCount64() + 300000, retry, progress, false, true, partial);
#endif
    if (bytes.size() != update.size || Sha256(bytes) != update.sha256)
        throw UpdateFailure(UpdateFailure::Kind::Verification, 0, "Portable ZIP checksum verification failed");
    SaveFile(archive, bytes);
    ReadArchive(archive, candidate);
    if (ExecutableVersion(candidate) != *version)
        throw UpdateFailure(UpdateFailure::Kind::Verification, 0, "Portable EXE version mismatch");
    auto candidateHash = Sha256(LoadFile(candidate));
    if (!CopyFileW(current.c_str(), helper.c_str(), TRUE))
        WindowsError("Cannot copy the temporary update executable");
    return [workspace, helper, current, versionText = update.version, candidateHash] {
        StartWithParentHandle(helper, L"--quota-update-worker",
                              {current.native(), Widen(versionText), Widen(candidateHash)});
        workspace->owned = false;
    };
}

std::optional<int> RunUpdateMode(const std::vector<std::wstring>& argv) {
    if (argv.size() < 2)
        return std::nullopt;
    const bool worker = argv[1] == L"--quota-update-worker";
    const bool cleanupOnly = argv[1] == L"--quota-update-cleanup-only";
    const bool cleanup = cleanupOnly || argv[1] == L"--quota-update-cleanup";
    if (!worker && !cleanup)
        return std::nullopt;
    Handle parent;
    fs::path original;
    try {
        if (argv.size() != (worker ? 7U : 4U))
            throw std::runtime_error("Invalid internal update arguments");
        parent = ParseInheritedHandle(argv[2]);
        if (!GetProcessId(parent.get()) || GetProcessId(parent.get()) == GetCurrentProcessId())
            throw std::runtime_error("Unexpected update parent process");
        auto ready = ParseInheritedHandle(argv[3]);
        original = ImageFromProcess(parent.get());
        if (cleanup) {
            const auto helper = original;
            if (!SameText(helper.filename().native(), helperName) || !SafeWorkspace(helper.parent_path()))
                throw std::runtime_error("Unexpected update cleanup location");
            if (!SetEvent(ready.get()))
                WindowsError("Cannot initialize update cleanup");
            WaitForParent(parent.get(), 10000);
            const auto folder = helper.parent_path();
            if (!cleanupOnly) {
                const auto backup =
                    fs::path(CurrentImage()).parent_path() / (L'.' + folder.filename().native() + L".old");
                for (int attempt = 0; attempt < 12; ++attempt) {
                    if (DeleteFileW(backup.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND)
                        break;
                    if (attempt == 11)
                        WindowsError("Cannot remove the previous executable backup");
                    Sleep(125);
                }
            }
            RemoveWorkspace(folder);
            return cleanupOnly ? std::optional<int>(0) : std::nullopt;
        }
        // Internal version and digest parameters are ASCII and come from the verified package.
        if (argv[5].find_first_not_of(L"0123456789.") != std::wstring::npos ||
            argv[6].find_first_not_of(L"0123456789abcdef") != std::wstring::npos)
            throw std::runtime_error("Invalid internal update data");
        const std::string version(argv[5].begin(), argv[5].end());
        const std::string hash(argv[6].begin(), argv[6].end());
        ApplyUpdate(parent.get(), ready.get(), argv[4], version, hash);
        return 0;
    } catch (const std::exception& error) {
        ShowUpdateError(error);
        if (worker) {
            try {
                const fs::path helper(CurrentImage());
                const fs::path folder = helper.parent_path();
                if (SameText(helper.filename().native(), helperName) && SafeWorkspace(folder)) {
                    const bool valid = argv.size() == 7 && !original.empty() &&
                                       SameText(original.native(), argv[4]) && fs::is_regular_file(original);
                    // Keep the running original if it has not exited. Otherwise
                    // start the rolled-back executable and let it clean up.
                    if (valid) {
                        const auto backup = original.parent_path() / (L'.' + folder.filename().native() + L".old");
                        const bool rollbackPending = GetFileAttributesW(backup.c_str()) != INVALID_FILE_ATTRIBUTES;
                        RestartAndCleanup(original, rollbackPending ||
                                                        WaitForSingleObject(parent.get(), 0) != WAIT_OBJECT_0);
                    } else
                        RemoveWorkspace(folder);
                }
            } catch (...) {
            }
            return 1;
        }
        // A cleanup failure must not block startup of the replacement.
        return cleanupOnly ? std::optional<int>(1) : std::nullopt;
    }
}

void RunUpdateSelfTests() {
    const auto require = [](bool condition) {
        if (!condition)
            throw std::runtime_error("Offline update verification failed");
    };
    require(crashExit(0xc0000005u) && crashExit(0xc0000409u) && crashExit(0xe06d7363u));
    require(!crashExit(0) && !crashExit(1) && !crashExit(ERROR_CANCELLED) && !crashExit(0xc000013au));
    const auto expectReject = [&](auto check) {
        try {
            check();
        } catch (const std::exception&) {
            return;
        }
        require(false);
    };
    {
        using Kind = UpdateFailure::Kind;
        const UpdateFailure timeout(Kind::Windows, ERROR_WINHTTP_TIMEOUT, "receive");
        require(UpdateErrorMessage(timeout, true).find("12002") != std::string::npos);
        expectReject([] { Remaining(GetTickCount64()); });
        const auto deadline = GetTickCount64() + 30000;
        PartialUpdate prefix;
        int calls = 0, waits = 0, retries = 0;
        auto fetch = [&](auto attempt, bool allow = true, std::size_t size = 6,
                         const DownloadProgress& progress = {}) {
            return FetchWithRetry([&](std::string& data) { ++calls; attempt(data); },
                                  [&] { ++waits; }, allow, deadline,
                                  [&](std::string_view) { ++retries; }, progress, size, size ? &prefix : nullptr);
        };
        require(fetch([&](std::string& data) {
            if (calls == 1) {
                data = "abc";
                throw timeout;
            }
            require(data == "abc");
            CheckPackageResponse(206, data.size(), 6, L"bytes 3-5/6", L"3", L"");
            data += "def";
        }, true, 6, [&](auto n) { require(n == 3); }) == "abcdef");
        require(calls == 2 && waits == 10 && retries == 1);
        calls = 0;
        expectReject([&] { fetch([&](std::string& data) {
            data += "a";
            throw UpdateFailure(Kind::Incomplete, 0, "short");
        }); });
        require(calls == 2 && prefix.bytes == "aa");
        require(fetch([](std::string& data) { data += "bcde"; }) == "aabcde" && prefix.bytes.empty());
        calls = 0;
        require(fetch([&](std::string& data) {
            if (calls == 1) {
                data = "broken";
                throw UpdateFailure(Kind::Http, 503, "unavailable");
            }
            require(data.empty());
            data = "ok";
        }, true, 0) == "ok");
        for (const auto& failure : {UpdateFailure(Kind::Http, 429, "rate limit"),
                                    UpdateFailure(Kind::Http, 403, "denied"),
                                    UpdateFailure(Kind::Windows, ERROR_WINHTTP_SECURE_FAILURE, "TLS"),
                                    UpdateFailure(Kind::Verification, 0, "checksum")}) {
            calls = 0;
            expectReject([&] { fetch([&](auto&) { throw failure; }); });
            require(calls == 1);
        }
        calls = 0;
        expectReject([&] { fetch([&](auto&) { throw timeout; }, false); });
        require(calls == 1);
        waits = 0;
        expectReject([&] { fetch([&](auto&) { throw timeout; }, true, 6, [&](auto) {
            if (waits) throw std::runtime_error("cancelled");
        }); });
        require(calls == 2 && waits == 1);
        CheckPackageResponse(200, 0, 6, L"", L"6", L"identity");
        expectReject([] { CheckPackageResponse(200, 3, 6, L"", L"6", L""); });
        expectReject([] { CheckPackageResponse(206, 0, 6, L"bytes 0-5/6", L"6", L""); });
        expectReject([] { CheckPackageResponse(206, 3, 6, L"bytes 2-5/6", L"4", L""); });
        expectReject([] { CheckPackageResponse(206, 3, 6, L"bytes 3-5/7", L"3", L""); });
        expectReject([] { CheckPackageResponse(206, 3, 6, L"bytes 3-5/6", L"4", L""); });
        expectReject([] { CheckPackageResponse(206, 3, 6, L"bytes 3-5/6", L"3", L"gzip"); });
        expectReject([] { CheckPackageResponse(416, 3, 6, L"", L"", L""); });
    }
    require(ParseVersion("v1.2.3.10") > ParseVersion("1.2.3.9"));
    for (auto value : {"1.2.3", "1.2.3.4.5", "1.02.3.4", "1.2.3.-1", "1.2.3.65536", "1.2.3.4-rc"})
        require(!ParseVersion(value));
    require(ValidRepository("Weegley/QuotaDesktop"));
    require(!ValidRepository("../QuotaDesktop"));
    require(!ValidRepository("thirdparty/folder/QuotaDesktop"));
    require(Sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const Version v{1, 0, 0, 99};
    const std::string repository = "Weegley/QuotaDesktop";
    Json release = {{"assets", Json::array({{{"name", assetName},
                                             {"browser_download_url", ExpectedAssetUrl(repository, v)},
                                             {"digest", "sha256:" + Sha256("abc")},
                                             {"size", std::uint64_t{3}}}})}};
    require(ReadReleaseAsset(release, repository, v).version == "1.0.0.99");
    release["assets"][0]["browser_download_url"] = "https://example.com/package.zip";
    expectReject([&] { ReadReleaseAsset(release, repository, v); });
    release["assets"][0]["browser_download_url"] = ExpectedAssetUrl(repository, v);
    release["assets"][0]["digest"] = "";
    expectReject([&] { ReadReleaseAsset(release, repository, v); });

    const Version installed{1, 2, 2, 8}, published{1, 2, 2, 10};
    Json latest = {{"body", "## v1.2.2\r\n\r\n### What's new\r\n\r\n- Previous\r\n- First\r\n"
                            "* **Second** with `code`\r\n**Full Changelog**: url\r\n"
                            "### Что нового\r\n- Было\r\n- Первое\r\n- Второе"}};
    auto history = [](unsigned) {
        return Json::array({
            {{"tag_name", "v1.2.2.10"}, {"body", "- Ignore listed latest"}},
            {{"tag_name", "v1.2.2.8"}, {"body", "### What's new\n- Previous\n### Что нового\n- Было"}},
            {{"tag_name", "v1.2.2.9"}, {"body", "### What's new\n- First\n### Что нового\n- Первое"}},
            {{"tag_name", "v1.2.3.11"}, {"body", "- Future"}},
            {{"tag_name", "v1.2.2.7"}, {"prerelease", true}, {"body", "- First"}},
            {{"tag_name", "v1.2.2.6"}, {"draft", true}, {"body", "- Second with code"}},
            {{"tag_name", "bogus"}, {"body", "- Invalid"}},
        });
    };
    require(ReleaseNotes(latest, installed, published, false, history) ==
            "v1.2.2.10\n• Second with code\n\nv1.2.2.9\n• First");
    require(ReleaseNotes(latest, installed, published, true, history) ==
            "v1.2.2.10\n• Второе\n\nv1.2.2.9\n• Первое");
    require(ReleaseNotes(latest, {1, 2, 1, 5}, published, false, history).ends_with("v1.2.2.8\n• Previous"));
    require(ReleaseNotes({{"body", "- First"}}, installed, published, false, [](unsigned) {
                return Json::array({{{"tag_name", "v1.2.2.8"}, {"body", "* **First**"}}});
            }) == "v1.2.2.10\nNotes repeat earlier builds.");
    require(ChangesSince({{installed, "- First"},
                          {{1, 2, 3, 11},
                           "## Website\n- Web only\n## v1.2.3\n"
                           "### Changes\n- First\n## What's Changed\n- Generated"}},
                         installed, false) == "v1.2.3.11\n• First");
    require(
        ReleaseNotes(latest, installed, published, true,
                     [](unsigned) -> Json { throw std::runtime_error("History unavailable"); }) ==
        "Не удалось загрузить всю историю. Показаны доступные выпуски.\n\nv1.2.2.10\n• Было\n• Первое\n• Второе");
    require(ReleaseNotes(latest, installed, published, false, [](unsigned) { return Json::object(); }) ==
            "Incomplete release history. Showing available releases.\n\nv1.2.2.10\n• Previous\n• First\n• Second "
            "with code");

    const std::string tagged = "## v1.0.13\n### What's new\n- Pending\n### Что нового\n- Черновик\n"
        "## v1.0.13.6\n> [v1.0.13.6](url)\n### What's new\n- Six\n### Что нового\n- Шесть\n"
        "## v1.0.13.5\n### What's new\n- Five\n### Что нового\n- Пять\n";
    auto numbered = TaggedHistory(tagged, {1, 0, 13, 5}, {1, 0, 13, 7});
    require(ChangesSince(numbered, {1, 0, 13, 5}, true) == "v1.0.13.6\n• Шесть");
    require(ChangesSince(numbered, {1, 0, 13, 5}, false) == "v1.0.13.6\n• Six");
    require(TaggedHistory("## v1.0.13\n> [v1.0.13.5](url)\n", installed, published).empty());
    require(ReleaseNotes(latest, installed, published, false, history, {{installed, "- Previous"}}) ==
            "v1.2.2.10\n• Second with code\n\nv1.2.2.9\n• First");
    auto legacy = TaggedHistory("## v1.0.12\n> [v1.0.12.2](url)\n## v1.0.11\n"
                                "### What's new\n- Old\n### Что нового\n- Старое\n",
                                {1, 0, 10, 0}, {1, 0, 13, 3});
    require(ChangesSince(legacy, {1, 0, 10, 0}, false) == "v1.0.11\n• Old");
    auto manyPages = [&](unsigned page) {
        if (page == 8)
            return Json::array({{{"tag_name", "v1.2.2.9"}, {"body", "- First"}}});
        auto list = Json::array();
        list.push_back({{"tag_name", "v1.2.2.8"}, {"body", "- Previous"}});
        while (list.size() < 25)
            list.push_back({{"tag_name", "v1.0.0.1"}});
        return list;
    };
    require(ReleaseNotes(latest, installed, published, false, manyPages) ==
            "v1.2.2.10\n• Second with code\n\nv1.2.2.9\n• First");
    auto partial = ReleaseNotes(latest, {1, 2, 2, 0}, published, false, [&](unsigned page) {
        if (page > 1)
            throw std::runtime_error("Offline");
        return manyPages(page);
    });
    require(partial.starts_with("Incomplete release history") && partial.ends_with("v1.2.2.8\n• Previous"));
    require(ChangesSince({{published, ""}}, installed, true) == "v1.2.2.10\nОписание выпуска отсутствует.");

    Workspace workspace{CreateWorkspace()};
    auto archive = workspace.path / packageName;
    auto candidate = workspace.path / candidateName;
    const auto writeZip = [&](bool extraEntry) {
        wxFFileOutputStream output(wxString(archive.c_str()));
        wxZipOutputStream zip(output);
        require(zip.PutNextEntry(executableName));
        zip.Write("abc", 3);
        if (extraEntry) {
            require(zip.PutNextEntry(L"additional.exe"));
            zip.Write("extra", 5);
        }
        require(zip.Close());
    };
    writeZip(false);
    ReadArchive(archive, candidate);
    require(LoadFile(candidate) == "abc");
    writeZip(true);
    expectReject([&] { ReadArchive(archive, candidate); });
    require(LoadFile(candidate) == "abc");
    require(ParseVersion(QUOTA_VERSION).has_value());
    require(ExecutableVersion(CurrentImage()) == ParseVersion(QUOTA_VERSION).value());
}

} // namespace quota
