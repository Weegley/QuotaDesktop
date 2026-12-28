#include "collector_task.h"
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <taskschd.h>
#include <wrl/client.h>
#include <memory>
#include <vector>
#include <array>
#include <algorithm>

namespace quota {
namespace {
using Microsoft::WRL::ComPtr;
struct Handle {
    HANDLE value{};
    ~Handle() {
        if (value && value != INVALID_HANDLE_VALUE)
            CloseHandle(value);
    }
};
using Local = std::unique_ptr<void, decltype(&LocalFree)>;
struct Text {
    BSTR value{};
    Text() = default;
    explicit Text(const std::wstring& text) : value(SysAllocString(text.c_str())) {
        if (!value)
            throw DWORD(ERROR_OUTOFMEMORY);
    }
    Text(const Text&) = delete;
    ~Text() { SysFreeString(value); }
    operator BSTR() const { return value; }
    std::wstring str() const { return value ? std::wstring(value, SysStringLen(value)) : std::wstring{}; }
    VARIANT variant() const {
        VARIANT v{};
        v.vt = VT_BSTR;
        v.bstrVal = value;
        return v;
    }
};
void require(bool ok, DWORD error = ERROR_ACCESS_DENIED) {
    if (!ok)
        throw error;
}
void checked(HRESULT hr) {
    if (FAILED(hr))
        throw DWORD(HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : hr);
}
void win(BOOL ok) {
    if (!ok)
        throw GetLastError();
}
std::wstring sidOf(HANDLE process) {
    Handle token;
    win(OpenProcessToken(process, TOKEN_QUERY, &token.value));
    DWORD size = 0;
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
    require(size > 0);
    std::vector<BYTE> buffer(size);
    win(GetTokenInformation(token.value, TokenUser, buffer.data(), size, &size));
    LPWSTR sid = nullptr;
    win(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid));
    Local guard(sid, LocalFree);
    return sid;
}
std::wstring user() {
    return sidOf(GetCurrentProcess());
}
std::wstring directory() {
    PWSTR path = nullptr;
    checked(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, KF_FLAG_DEFAULT_PATH, nullptr, &path));
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(path, CoTaskMemFree);
    std::wstring base(path);
    require(base.size() > 3 && base.substr(1, 2) == L":\\" && base.find_first_of(L"%\"") == base.npos);
    return base + L"\\Quota Desktop Collector-" + user();
}
std::wstring taskName() {
    return L"Quota Desktop Collector-" + user();
}
constexpr auto source = L"QuotaDesktop.AppTrace.1";
constexpr auto parameters = L"$(Arg0)";
std::wstring acl(bool task) {
    return std::wstring(L"O:BAG:BAD:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;") + (task ? L"GRGX" : L"FRFX") + L";;;" +
           user() + L")";
}
// The only writable principals must be SYSTEM and Administrators, including the owner.
// Check the opened object before touching an existing install. Do not follow links.
bool installedObject(const std::wstring& path, bool folder) {
    Handle file{CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) {
        auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return false;
        throw error;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    win(GetFileInformationByHandle(file.value, &info));
    require(!(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == folder &&
            (folder || info.nNumberOfLinks == 1));
    PSID owner = nullptr;
    PACL list = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD error =
        GetSecurityInfo(file.value, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
                        nullptr, &list, nullptr, &sd);
    if (error)
        throw error;
    Local guard(sd, LocalFree);
    auto trusted = [](PSID sid) {
        return IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || IsWellKnownSid(sid, WinLocalSystemSid);
    };
    require(owner && trusted(owner) && list);
    for (DWORD i = 0; i < list->AceCount; ++i) {
        void* raw = nullptr;
        win(GetAce(list, i, &raw));
        auto ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        require(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE);
        require(trusted(&ace->SidStart) || !(ace->Mask & ~(FILE_GENERIC_READ | FILE_GENERIC_EXECUTE)));
    }
    return true;
}
struct Scheduler {
    struct Apartment {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        Apartment() {
            if (hr != RPC_E_CHANGED_MODE)
                checked(hr);
        }
        ~Apartment() {
            if (SUCCEEDED(hr))
                CoUninitialize();
        }
    } apartment;
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> root;
    ComPtr<IRegisteredTask> task;
    Text name{taskName()};
    Scheduler() {
        checked(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service)));
        checked(service->Connect({}, {}, {}, {}));
        checked(service->GetFolder(Text(L"\\"), &root));
        auto hr = root->GetTask(name, &task);
        if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
            return;
        checked(hr);
        ComPtr<ITaskDefinition> def;
        checked(task->get_Definition(&def));
        verify(def.Get());
    }
    static void verify(ITaskDefinition* def) {
        ComPtr<IRegistrationInfo> reg;
        checked(def->get_RegistrationInfo(&reg));
        Text tag;
        checked(reg->get_Source(&tag.value));
        require(tag.str() == source, ERROR_ALREADY_EXISTS);
        ComPtr<IActionCollection> actions;
        checked(def->get_Actions(&actions));
        LONG count = 0;
        checked(actions->get_Count(&count));
        require(count == 1);
        ComPtr<IAction> item;
        checked(actions->get_Item(1, &item));
        ComPtr<IExecAction> exe;
        checked(item.As(&exe));
        Text path, args, dir;
        checked(exe->get_Path(&path.value));
        checked(exe->get_Arguments(&args.value));
        checked(exe->get_WorkingDirectory(&dir.value));
        require(path.str() == collectorPath() && args.str() == parameters && dir.str() == directory());
        ComPtr<ITriggerCollection> triggers;
        checked(def->get_Triggers(&triggers));
        checked(triggers->get_Count(&count));
        require(count == 0);
        ComPtr<IPrincipal> principal;
        checked(def->get_Principal(&principal));
        TASK_RUNLEVEL_TYPE level{};
        TASK_LOGON_TYPE login{};
        Text account;
        checked(principal->get_UserId(&account.value));
        if (account.str() != user()) {
            // Registered definitions may return DOMAIN\name instead of a SID.
            BYTE sid[SECURITY_MAX_SID_SIZE]{};
            wchar_t domain[256]{};
            DWORD size = sizeof(sid), length = DWORD(std::size(domain));
            SID_NAME_USE type{};
            require(account.value && LookupAccountNameW(nullptr, account, sid, &size, domain, &length, &type));
            LPWSTR resolved = nullptr;
            win(ConvertSidToStringSidW(sid, &resolved));
            Local guard(resolved, LocalFree);
            require(resolved == user());
        }
        ComPtr<ITaskSettings> settings;
        checked(def->get_Settings(&settings));
        TASK_INSTANCES_POLICY policy{};
        checked(settings->get_MultipleInstances(&policy));
        require(policy == TASK_INSTANCES_QUEUE);
        checked(principal->get_RunLevel(&level));
        checked(principal->get_LogonType(&login));
        require(level == TASK_RUNLEVEL_HIGHEST && login == TASK_LOGON_INTERACTIVE_TOKEN);
    }
    ComPtr<ITaskDefinition> definition() {
        ComPtr<ITaskDefinition> def;
        checked(service->NewTask(0, &def));
        ComPtr<IRegistrationInfo> reg;
        checked(def->get_RegistrationInfo(&reg));
        checked(reg->put_Source(Text(source)));
        checked(reg->put_Description(
            Text(L"Quota Desktop network usage collector. Runs on demand while monitoring applications.")));
        ComPtr<IPrincipal> principal;
        checked(def->get_Principal(&principal));
        checked(principal->put_UserId(Text(user())));
        checked(principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN));
        checked(principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST));
        ComPtr<ITaskSettings> settings;
        checked(def->get_Settings(&settings));
        checked(settings->put_AllowDemandStart(VARIANT_TRUE));
        checked(settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE));
        checked(settings->put_StopIfGoingOnBatteries(VARIANT_FALSE));
        checked(settings->put_ExecutionTimeLimit(Text(L"PT0S")));
        checked(settings->put_MultipleInstances(TASK_INSTANCES_QUEUE));
        checked(settings->put_Enabled(VARIANT_TRUE));
        ComPtr<IActionCollection> actions;
        checked(def->get_Actions(&actions));
        ComPtr<IAction> item;
        checked(actions->Create(TASK_ACTION_EXEC, &item));
        ComPtr<IExecAction> exe;
        checked(item.As(&exe));
        checked(exe->put_Path(Text(collectorPath())));
        checked(exe->put_WorkingDirectory(Text(directory())));
        checked(exe->put_Arguments(Text(parameters)));
        verify(def.Get());
        return def;
    }
    bool enabled() {
        if (!task)
            return false;
        VARIANT_BOOL enabled{};
        checked(task->get_Enabled(&enabled));
        return enabled == VARIANT_TRUE;
    }
    void create() {
        auto def = definition();
        Text id(user()), security(acl(true));
        checked(root->RegisterTaskDefinition(name, def.Get(), TASK_CREATE | TASK_DONT_ADD_PRINCIPAL_ACE,
                                             id.variant(), {}, TASK_LOGON_INTERACTIVE_TOKEN, security.variant(),
                                             &task));
    }
};
bool present() {
    return installedObject(directory(), true) && installedObject(collectorPath(), false);
}
struct Embedded {
    const BYTE* bytes;
    DWORD size;
};
Embedded embedded() {
    auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(103), RT_RCDATA);
    require(resource != nullptr, ERROR_RESOURCE_NAME_NOT_FOUND);
    auto bytes = LockResource(LoadResource(nullptr, resource));
    DWORD size = SizeofResource(nullptr, resource);
    require(bytes && size > 1024, ERROR_INVALID_DATA);
    return {static_cast<const BYTE*>(bytes), size};
}
bool matches(const std::wstring& path) {
    auto image = embedded();
    Handle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    win(file.value != INVALID_HANDLE_VALUE);
    LARGE_INTEGER size{};
    win(GetFileSizeEx(file.value, &size));
    if (size.QuadPart != image.size)
        return false;
    std::array<BYTE, 32768> buffer;
    for (DWORD offset = 0; offset < image.size;) {
        auto chunk = std::min(DWORD(buffer.size()), image.size - offset);
        DWORD count = 0;
        win(ReadFile(file.value, buffer.data(), chunk, &count, nullptr));
        if (count != chunk || memcmp(buffer.data(), image.bytes + offset, chunk) != 0)
            return false;
        offset += chunk;
    }
    return true;
}
void install(Scheduler& scheduler, bool update) {
    if (update) {
        require(scheduler.task && present(), ERROR_NOT_FOUND);
        if (matches(collectorPath()))
            return;
    } else
        require(!scheduler.task, ERROR_ALREADY_EXISTS);
    auto [bytes, size] = embedded();
    auto dir = directory(), path = collectorPath();
    if (update) {
        GUID nonce{};
        checked(CoCreateGuid(&nonce));
        wchar_t text[40]{};
        require(StringFromGUID2(nonce, text, 40) > 0);
        path += std::wstring(text) + L".new";
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    win(ConvertStringSecurityDescriptorToSecurityDescriptorW(acl(false).c_str(), SDDL_REVISION_1, &sd, nullptr));
    Local guard(sd, LocalFree);
    SECURITY_ATTRIBUTES security{sizeof(security), sd, FALSE};
    if (!update)
        win(CreateDirectoryW(dir.c_str(), &security));
    bool created = false;
    try {
        require(installedObject(dir, true));
        {
            Handle file{CreateFileW(path.c_str(), GENERIC_WRITE, 0, &security, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                                    nullptr)};
            win(file.value != INVALID_HANDLE_VALUE);
            created = true;
            DWORD written = 0;
            win(WriteFile(file.value, bytes, size, &written, nullptr));
            require(written == size, ERROR_WRITE_FAULT);
            win(FlushFileBuffers(file.value));
        }
        require(installedObject(path, false) && matches(path), ERROR_INVALID_DATA);
        if (update) {
            require(present());
            win(MoveFileExW(path.c_str(), collectorPath().c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        } else
            scheduler.create();
    } catch (...) {
        if (created)
            DeleteFileW(path.c_str());
        if (!update)
            RemoveDirectoryW(dir.c_str());
        throw;
    }
}
constexpr const wchar_t* actions[] = {L"install", L"disable", L"enable", L"remove", L"update"};
} // namespace
std::wstring collectorPath() {
    return directory() + L"\\QuotaCollector.exe";
}
bool sameCollectorUser(void* process) try {
    DWORD a = 0, b = 0;
    return ProcessIdToSessionId(GetCurrentProcessId(), &a) && ProcessIdToSessionId(GetProcessId(process), &b) &&
           a == b && sidOf(process) == user();
} catch (...) {
    return false;
}
#define TASK_RESULT                                                                                               \
    catch (DWORD error) {                                                                                         \
        return error;                                                                                             \
    }                                                                                                             \
    catch (...) {                                                                                                 \
        return ERROR_GEN_FAILURE;                                                                                 \
    }
unsigned long collectorTaskStatus(TaskStatus& status, bool* update) try {
    if (update)
        *update = false;
    Scheduler scheduler;
    if (!scheduler.task)
        status = installedObject(directory(), true) ? TaskStatus::Incomplete : TaskStatus::Missing;
    else if (!present())
        status = TaskStatus::Incomplete;
    else {
        status = scheduler.enabled() ? TaskStatus::Enabled : TaskStatus::Disabled;
        if (update)
            *update = !matches(collectorPath());
    }
    return 0;
}
TASK_RESULT
unsigned long runCollectorTask(const std::wstring& argument) try {
    Scheduler scheduler;
    require(scheduler.enabled() && present(), ERROR_NOT_READY);
    ComPtr<IRunningTask> running;
    Text arg(argument);
    checked(scheduler.task->Run(arg.variant(), &running));
    require(bool(running), ERROR_NOT_READY);
    return 0;
}
TASK_RESULT
int manageCollectorTask(std::wstring_view action, std::wstring_view expectedSid) try {
    require(expectedSid == user());
    Handle token;
    win(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value));
    DWORD size = 0;
    TOKEN_ELEVATION elevation{};
    win(GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &size));
    require(elevation.TokenIsElevated != 0, ERROR_ELEVATION_REQUIRED);
    Scheduler scheduler;
    if (action == L"install" || action == L"update")
        install(scheduler, action == L"update");
    else if (action == L"remove") {
        auto dir = directory(), path = collectorPath();
        const bool existing = installedObject(dir, true);
        const bool file = existing && installedObject(path, false);
        if (scheduler.task)
            checked(scheduler.root->DeleteTask(scheduler.name, 0));
        if (file)
            win(DeleteFileW(path.c_str()));
        if (existing)
            win(RemoveDirectoryW(dir.c_str()));
    } else if (action == L"disable" || action == L"enable") {
        require(scheduler.task && present(), ERROR_NOT_FOUND);
        checked(scheduler.task->put_Enabled(action == L"enable" ? VARIANT_TRUE : VARIANT_FALSE));
    } else
        return ERROR_INVALID_PARAMETER;
    return 0;
}
TASK_RESULT
unsigned long changeCollectorTask(TaskMode action, void* owner) try {
    std::wstring path(32768, L'\0');
    auto n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    require(n && n < path.size(), ERROR_FILE_NOT_FOUND);
    path.resize(n);
    auto args = std::wstring(L"--collector-task ") + actions[static_cast<int>(action)] + L" " + user();
    SHELLEXECUTEINFOW exec{sizeof(exec)};
    exec.hwnd = static_cast<HWND>(owner);
    exec.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    exec.lpVerb = L"runas";
    exec.lpFile = path.c_str();
    exec.lpParameters = args.c_str();
    exec.nShow = SW_HIDE;
    win(ShellExecuteExW(&exec));
    Handle child{exec.hProcess};
    require(WaitForSingleObject(child.value, 30000) == WAIT_OBJECT_0, ERROR_TIMEOUT);
    DWORD code = 0;
    win(GetExitCodeProcess(child.value, &code));
    return code;
}
TASK_RESULT
unsigned long checkCollectorDefinition() try {
    Scheduler scheduler;
    auto definition = scheduler.definition();
    Text xml;
    checked(definition->get_XmlText(&xml.value));
    ComPtr<ITaskDefinition> roundTrip;
    checked(scheduler.service->NewTask(0, &roundTrip));
    checked(roundTrip->put_XmlText(xml));
    Scheduler::verify(roundTrip.Get());
    Text id(user()), security(acl(true));
    ComPtr<IRegisteredTask> unused;
    checked(scheduler.root->RegisterTaskDefinition(scheduler.name, roundTrip.Get(), TASK_VALIDATE_ONLY,
                                                   id.variant(), {}, TASK_LOGON_INTERACTIVE_TOKEN,
                                                   security.variant(), &unused));
    for (bool task : {false, true}) {
        PSECURITY_DESCRIPTOR raw = nullptr;
        win(ConvertStringSecurityDescriptorToSecurityDescriptorW(acl(task).c_str(), SDDL_REVISION_1, &raw,
                                                                 nullptr));
        Local guard(raw, LocalFree);
        require(IsValidSecurityDescriptor(raw));
    }
    return 0;
}
TASK_RESULT
} // namespace quota
