#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

constexpr wchar_t AppTitle[] = L"EasyKeyPatcher";
constexpr wchar_t TargetFileName[] = L"Minecraft.Windows.exe";

constexpr char OldRootPublicKey[] =
    "MHYwEAYHKoZIzj0CAQYFK4EEACIDYgAE8ELkixyLcwlZryUQcu1TvPOmI2B7vX83ndnWRUaXm74wFfa5f/lwQNTfrLVHa2PmenpGI6JhIMUJaWZrjmMj90NoKNFSNBuKdm8rYiXsfaz3K36x/1U26HpG0ZxK/V1V";

constexpr char NewRootPublicKey[] =
    "MHYwEAYHKoZIzj0CAQYFK4EEACIDYgAECRXueJeTDqNRRgJi/vlRufByu/2G0i2Ebt6YMar5QX/R0DIIyrJMcUpruK4QveTfJSTp3Shlq4Gk34cD/4GUWwkv0DVuzeuB+tXija7HBxii03NHDbPAD0AKnLr2wdAp";

enum class PatchStatus {
    NeedsPatch,
    AlreadyPatched,
    NotNeeded,
    Unsupported,
    StoreProtected,
    Missing,
    PatchFailed
};

struct VersionNumber {
    int major = INT_MAX;
    int minor = INT_MAX;
    int build = INT_MAX;
    int revision = INT_MAX;
};

struct MinecraftInstall {
    std::wstring path;
    std::wstring version;
    VersionNumber sortVersion;
    PatchStatus status = PatchStatus::Missing;
    std::wstring message;
};

struct PatchResult {
    bool success = false;
    MinecraftInstall install;
    std::wstring message;
};

struct SearchRoot {
    std::wstring path;
    int maxDepth = 0;
};

enum ControlId {
    IdList = 100,
    IdScan,
    IdPause,
    IdStop,
    IdChoose,
    IdPatch,
    IdPatchAll,
    IdTimer = 200
};

constexpr UINT WM_SCAN_FOUND = WM_APP + 1;
constexpr UINT WM_SCAN_DONE = WM_APP + 2;

HWND g_mainWindow = nullptr;
HWND g_detectedLabel = nullptr;
HWND g_stateLabel = nullptr;
HWND g_scanLabel = nullptr;
HWND g_progress = nullptr;
HWND g_list = nullptr;
HWND g_message = nullptr;
HWND g_scanButton = nullptr;
HWND g_pauseButton = nullptr;
HWND g_stopButton = nullptr;
HWND g_chooseButton = nullptr;
HWND g_patchButton = nullptr;
HWND g_patchAllButton = nullptr;
HWND g_creditLabel = nullptr;
HFONT g_font = nullptr;
HFONT g_smallFont = nullptr;

std::vector<MinecraftInstall> g_installs;
std::mutex g_installsMutex;
std::thread g_scanThread;
std::atomic_bool g_isScanning{false};
std::atomic_bool g_isBusy{false};
std::atomic_bool g_cancelScan{false};
std::atomic_bool g_pauseScan{false};
std::atomic_bool g_stoppingScan{false};
std::chrono::steady_clock::time_point g_scanStartedAt;
int g_progressPosition = 0;
int g_progressDirection = 1;
int g_lastStatusSecond = -1;

std::wstring ToLower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(towlower(ch));
    });
    return value;
}

bool IEquals(const std::wstring& a, const std::wstring& b) {
    return ToLower(a) == ToLower(b);
}

std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) {
        return b;
    }

    if (a.back() == L'\\' || a.back() == L'/') {
        return a + b;
    }

    return a + L"\\" + b;
}

std::wstring FileNameOf(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

bool FileExists(const std::wstring& path) {
    DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirectoryExists(const std::wstring& path) {
    DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring GetKnownFolderPath(REFKNOWNFOLDERID folderId) {
    PWSTR rawPath = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, 0, nullptr, &rawPath)) || rawPath == nullptr) {
        return L"";
    }

    std::wstring path(rawPath);
    CoTaskMemFree(rawPath);
    return path;
}

std::wstring GetEnvPath(const wchar_t* name) {
    DWORD length = GetEnvironmentVariableW(name, nullptr, 0);
    if (length == 0) {
        return L"";
    }

    std::wstring value(length, L'\0');
    GetEnvironmentVariableW(name, value.data(), length);
    while (!value.empty() && value.back() == L'\0') {
        value.pop_back();
    }

    return value;
}

std::wstring FormatVersion(const VS_FIXEDFILEINFO& info) {
    std::wstringstream ss;
    ss << HIWORD(info.dwFileVersionMS) << L"."
       << LOWORD(info.dwFileVersionMS) << L"."
       << HIWORD(info.dwFileVersionLS) << L"."
       << LOWORD(info.dwFileVersionLS);
    return ss.str();
}

VersionNumber ParseVersion(const std::wstring& text) {
    VersionNumber unknown;
    size_t i = 0;
    while (i < text.size()) {
        if (!iswdigit(text[i])) {
            ++i;
            continue;
        }

        size_t start = i;
        while (i < text.size() && iswdigit(text[i])) {
            ++i;
        }

        if (i >= text.size() || text[i] != L'.') {
            continue;
        }

        int parts[4] = {0, 0, 0, 0};
        int partCount = 0;
        i = start;
        while (partCount < 4 && i < text.size() && iswdigit(text[i])) {
            int value = 0;
            while (i < text.size() && iswdigit(text[i])) {
                value = value * 10 + (text[i] - L'0');
                ++i;
            }

            parts[partCount++] = value;
            if (i >= text.size() || text[i] != L'.') {
                break;
            }
            ++i;
        }

        if (partCount >= 2) {
            return VersionNumber{parts[0], parts[1], parts[2], parts[3]};
        }
    }

    return unknown;
}

bool IsVersionAtLeast(const VersionNumber& version, int major, int minor) {
    if (version.major == INT_MAX) {
        return false;
    }

    return version.major > major || (version.major == major && version.minor >= minor);
}

std::wstring GetDisplayVersion(const std::wstring& path) {
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) {
        return L"Unknown version";
    }

    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), handle, size, data.data())) {
        return L"Unknown version";
    }

    VS_FIXEDFILEINFO* fixedInfo = nullptr;
    UINT fixedInfoSize = 0;
    if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixedInfo), &fixedInfoSize) && fixedInfo != nullptr) {
        return FormatVersion(*fixedInfo);
    }

    return L"Unknown version";
}

std::wstring DisplayName(const MinecraftInstall& install) {
    return install.version.empty() || install.version == L"Unknown version"
        ? L"Minecraft.Windows.exe"
        : L"Minecraft " + install.version;
}

std::wstring StatusText(PatchStatus status) {
    switch (status) {
        case PatchStatus::NeedsPatch: return L"Needs patch";
        case PatchStatus::AlreadyPatched: return L"Already patched";
        case PatchStatus::NotNeeded: return L"Not needed";
        case PatchStatus::Unsupported: return L"Unsupported";
        case PatchStatus::StoreProtected: return L"Microsoft Store version";
        case PatchStatus::Missing: return L"Minecraft not found";
        case PatchStatus::PatchFailed: return L"Patch failed";
    }

    return L"Unknown";
}

int StatusSort(PatchStatus status) {
    switch (status) {
        case PatchStatus::NeedsPatch: return 0;
        case PatchStatus::AlreadyPatched: return 1;
        case PatchStatus::NotNeeded: return 2;
        case PatchStatus::Unsupported: return 3;
        case PatchStatus::StoreProtected: return 4;
        case PatchStatus::Missing: return 5;
        case PatchStatus::PatchFailed: return 6;
    }

    return 9;
}

bool VersionLess(const VersionNumber& a, const VersionNumber& b) {
    if (a.major != b.major) return a.major < b.major;
    if (a.minor != b.minor) return a.minor < b.minor;
    if (a.build != b.build) return a.build < b.build;
    return a.revision < b.revision;
}

bool InstallLess(const MinecraftInstall& a, const MinecraftInstall& b) {
    if (VersionLess(a.sortVersion, b.sortVersion)) return true;
    if (VersionLess(b.sortVersion, a.sortVersion)) return false;
    if (StatusSort(a.status) != StatusSort(b.status)) return StatusSort(a.status) < StatusSort(b.status);
    return ToLower(a.path) < ToLower(b.path);
}

bool IsWindowsAppsPath(const std::wstring& path) {
    std::wstring programFiles = GetEnvPath(L"ProgramFiles");
    if (programFiles.empty()) {
        return false;
    }

    std::wstring windowsApps = ToLower(JoinPath(programFiles, L"WindowsApps"));
    std::wstring loweredPath = ToLower(path);
    return loweredPath.rfind(windowsApps, 0) == 0;
}

std::vector<int> ComputeLps(const std::string& pattern) {
    std::vector<int> lps(pattern.size(), 0);
    int length = 0;
    for (size_t i = 1; i < pattern.size();) {
        if (pattern[i] == pattern[length]) {
            lps[i++] = ++length;
        } else if (length != 0) {
            length = lps[length - 1];
        } else {
            lps[i++] = 0;
        }
    }
    return lps;
}

bool FindPatternInFile(HANDLE file, const std::string& pattern, uint64_t* offset) {
    LARGE_INTEGER zero{};
    SetFilePointerEx(file, zero, nullptr, FILE_BEGIN);

    std::vector<int> lps = ComputeLps(pattern);
    std::vector<char> buffer(64 * 1024);
    DWORD bytesRead = 0;
    size_t patternIndex = 0;
    uint64_t streamIndex = 0;

    while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead, nullptr) && bytesRead > 0) {
        for (DWORD i = 0; i < bytesRead; ++i) {
            char current = buffer[i];
            while (patternIndex > 0 && current != pattern[patternIndex]) {
                patternIndex = static_cast<size_t>(lps[patternIndex - 1]);
            }

            if (current == pattern[patternIndex]) {
                ++patternIndex;
            }

            if (patternIndex == pattern.size()) {
                if (offset != nullptr) {
                    *offset = streamIndex - patternIndex + 1;
                }
                return true;
            }

            ++streamIndex;
        }
    }

    return false;
}

bool VerifyKeyAt(const std::wstring& path, uint64_t offset, const std::string& expected) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    bool ok = SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != 0;
    std::vector<char> buffer(expected.size());
    DWORD bytesRead = 0;
    if (ok) {
        ok = ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead, nullptr) != 0 &&
            bytesRead == expected.size() &&
            std::equal(buffer.begin(), buffer.end(), expected.begin());
    }

    CloseHandle(file);
    return ok;
}

MinecraftInstall Analyze(const std::wstring& path) {
    if (path.empty() || !FileExists(path)) {
        return MinecraftInstall{path, L"", {}, PatchStatus::Missing, L"Minecraft was not found."};
    }

    std::wstring version = GetDisplayVersion(path);
    VersionNumber parsedVersion = ParseVersion(version);

    if (!IEquals(FileNameOf(path), TargetFileName)) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::Unsupported,
            L"Only the Minecraft for Windows client executable is supported. Choose Minecraft.Windows.exe."};
    }

    if (IsVersionAtLeast(parsedVersion, 1, 20)) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::NotNeeded,
            L"Minecraft 1.20 or newer does not need KeyPatcher, so this installation is hidden from scan results."};
    }

    if (IsWindowsAppsPath(path)) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::StoreProtected,
            L"Microsoft Store version detected. This version is protected by Windows AppX and cannot be safely modified directly."};
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::Unsupported,
            L"The file could not be read. Administrator permission may be required."};
    }

    uint64_t ignored = 0;
    bool containsOld = FindPatternInFile(file, OldRootPublicKey, &ignored);
    bool containsNew = false;
    if (!containsOld) {
        containsNew = FindPatternInFile(file, NewRootPublicKey, &ignored);
    }
    CloseHandle(file);

    if (containsOld) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::NeedsPatch, L"Patch needed."};
    }

    if (containsNew) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::AlreadyPatched,
            L"This Minecraft installation is already patched. No action is needed."};
    }

    return MinecraftInstall{path, version, parsedVersion, PatchStatus::Unsupported,
        L"Unsupported: the Xbox Live authentication public-key pattern used by KeyPatcher was not found."};
}

PatchResult PatchFile(const std::wstring& path) {
    MinecraftInstall before = Analyze(path);
    if (before.status != PatchStatus::NeedsPatch) {
        return PatchResult{false, before, before.message};
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        before.status = PatchStatus::PatchFailed;
        return PatchResult{false, before, L"Patch failed: write permission was denied or the file is in use."};
    }

    uint64_t offset = 0;
    bool found = FindPatternInFile(file, OldRootPublicKey, &offset);
    if (!found) {
        CloseHandle(file);
        MinecraftInstall current = Analyze(path);
        return PatchResult{false, current, current.message};
    }

    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    bool ok = SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != 0;
    DWORD written = 0;
    if (ok) {
        ok = WriteFile(file, NewRootPublicKey, static_cast<DWORD>(strlen(NewRootPublicKey)), &written, nullptr) != 0 &&
            written == strlen(NewRootPublicKey);
    }
    FlushFileBuffers(file);
    CloseHandle(file);

    MinecraftInstall after = Analyze(path);
    if (ok && VerifyKeyAt(path, offset, NewRootPublicKey) && after.status == PatchStatus::AlreadyPatched) {
        return PatchResult{true, after, DisplayName(after) + L" now uses the updated Xbox Live authentication public key."};
    }

    after.status = PatchStatus::PatchFailed;
    return PatchResult{false, after, L"Post-patch verification failed: the new public key was not written correctly."};
}

std::vector<DWORD> GetMinecraftProcessIds() {
    std::vector<DWORD> pids;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return pids;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (IEquals(entry.szExeFile, L"Minecraft.Windows.exe")) {
                pids.push_back(entry.th32ProcessID);
            }
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return pids;
}

bool IsMinecraftRunning() {
    return !GetMinecraftProcessIds().empty();
}

BOOL CALLBACK CloseWindowForProcess(HWND hwnd, LPARAM lParam) {
    DWORD targetPid = static_cast<DWORD>(lParam);
    DWORD windowPid = 0;
    GetWindowThreadProcessId(hwnd, &windowPid);
    if (windowPid == targetPid) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

bool CloseMinecraft() {
    std::vector<DWORD> pids = GetMinecraftProcessIds();
    if (pids.empty()) {
        return true;
    }

    for (DWORD pid : pids) {
        EnumWindows(CloseWindowForProcess, static_cast<LPARAM>(pid));
    }

    Sleep(1500);
    pids = GetMinecraftProcessIds();
    bool allClosed = true;
    for (DWORD pid : pids) {
        HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (process == nullptr) {
            allClosed = false;
            continue;
        }

        if (!TerminateProcess(process, 0)) {
            allClosed = false;
        }
        CloseHandle(process);
    }

    Sleep(500);
    return allClosed && !IsMinecraftRunning();
}

void AddSearchRoot(std::vector<SearchRoot>& roots, std::set<std::wstring>& seen, const std::wstring& path, int depth) {
    if (path.empty() || !DirectoryExists(path) || IsWindowsAppsPath(path)) {
        return;
    }

    std::wstring lowered = ToLower(path);
    if (seen.insert(lowered).second) {
        roots.push_back(SearchRoot{path, depth});
    }
}

bool ShouldSkipDirectory(const std::wstring& path) {
    std::wstring name = ToLower(FileNameOf(path));
    static const wchar_t* skipNames[] = {
        L".git", L"node_modules", L"temp", L"cache", L"code cache", L"gpucache", L"crashdumps", L"windowsapps"
    };

    for (const wchar_t* skip : skipNames) {
        if (name == skip) {
            return true;
        }
    }

    DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return true;
    }

    return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::vector<SearchRoot> BuildSearchRoots() {
    std::vector<SearchRoot> roots;
    std::set<std::wstring> seen;

    std::wstring profile = GetKnownFolderPath(FOLDERID_Profile);
    std::wstring downloads = GetKnownFolderPath(FOLDERID_Downloads);
    std::wstring desktop = GetKnownFolderPath(FOLDERID_Desktop);
    std::wstring documents = GetKnownFolderPath(FOLDERID_Documents);
    std::wstring localAppData = GetKnownFolderPath(FOLDERID_LocalAppData);
    std::wstring appData = GetKnownFolderPath(FOLDERID_RoamingAppData);

    AddSearchRoot(roots, seen, downloads.empty() ? JoinPath(profile, L"Downloads") : downloads, 6);
    AddSearchRoot(roots, seen, desktop, 5);
    AddSearchRoot(roots, seen, documents, 5);
    AddSearchRoot(roots, seen, JoinPath(localAppData, L"Packages"), 5);
    AddSearchRoot(roots, seen, JoinPath(localAppData, L"MCMrARM"), 7);
    AddSearchRoot(roots, seen, JoinPath(localAppData, L"mc-w10-version-launcher"), 7);
    AddSearchRoot(roots, seen, JoinPath(localAppData, L"Minecraft"), 7);
    AddSearchRoot(roots, seen, JoinPath(localAppData, L"Minecraft Bedrock Launcher"), 7);
    AddSearchRoot(roots, seen, JoinPath(appData, L".minecraft"), 5);
    AddSearchRoot(roots, seen, JoinPath(appData, L"Minecraft"), 7);

    std::wstring pattern = JoinPath(localAppData, L"*");
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                continue;
            }

            std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") {
                continue;
            }

            std::wstring lowered = ToLower(name);
            if (lowered.find(L"minecraft") != std::wstring::npos ||
                lowered.find(L"bedrock") != std::wstring::npos ||
                lowered.find(L"mcmrarm") != std::wstring::npos) {
                AddSearchRoot(roots, seen, JoinPath(localAppData, name), 5);
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }

    return roots;
}

void WaitIfPaused() {
    while (g_pauseScan && !g_cancelScan) {
        Sleep(100);
    }
}

void EnumerateRoot(const SearchRoot& root, std::set<std::wstring>& foundPaths) {
    std::vector<std::pair<std::wstring, int>> pending;
    pending.push_back({root.path, 0});

    while (!pending.empty() && !g_cancelScan) {
        WaitIfPaused();
        if (g_cancelScan) {
            return;
        }

        auto [current, depth] = pending.back();
        pending.pop_back();

        std::wstring exactFile = JoinPath(current, TargetFileName);
        if (FileExists(exactFile)) {
            std::wstring lowered = ToLower(exactFile);
            if (foundPaths.insert(lowered).second) {
                MinecraftInstall install = Analyze(exactFile);
                if (install.status != PatchStatus::NotNeeded) {
                    PostMessageW(g_mainWindow, WM_SCAN_FOUND, 0, reinterpret_cast<LPARAM>(new MinecraftInstall(std::move(install))));
                }
            }
        }

        if (depth >= root.maxDepth) {
            continue;
        }

        std::wstring pattern = JoinPath(current, L"*");
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) {
            continue;
        }

        do {
            if (g_cancelScan) {
                break;
            }

            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                continue;
            }

            std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") {
                continue;
            }

            std::wstring directory = JoinPath(current, name);
            if (!ShouldSkipDirectory(directory)) {
                pending.push_back({directory, depth + 1});
            }
        } while (FindNextFileW(find, &data));

        FindClose(find);
    }
}

void ScanWorker() {
    std::set<std::wstring> foundPaths;
    for (const SearchRoot& root : BuildSearchRoots()) {
        if (g_cancelScan) {
            break;
        }
        WaitIfPaused();
        EnumerateRoot(root, foundPaths);
    }

    PostMessageW(g_mainWindow, WM_SCAN_DONE, g_cancelScan ? 1 : 0, 0);
}

void SetText(HWND hwnd, const std::wstring& text) {
    SetWindowTextW(hwnd, text.c_str());
}

void UpdateButtonStates();

MinecraftInstall* SelectedInstall() {
    int selected = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    if (selected < 0) {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        auto best = std::find_if(g_installs.begin(), g_installs.end(), [](const MinecraftInstall& install) {
            return install.status == PatchStatus::NeedsPatch;
        });
        if (best == g_installs.end()) {
            best = std::find_if(g_installs.begin(), g_installs.end(), [](const MinecraftInstall& install) {
                return install.status == PatchStatus::AlreadyPatched;
            });
        }
        if (best == g_installs.end()) {
            return nullptr;
        }
        return &(*best);
    }

    std::lock_guard<std::mutex> lock(g_installsMutex);
    if (selected < 0 || selected >= static_cast<int>(g_installs.size())) {
        return nullptr;
    }
    return &g_installs[selected];
}

void RefreshList() {
    ListView_DeleteAllItems(g_list);
    std::lock_guard<std::mutex> lock(g_installsMutex);
    std::sort(g_installs.begin(), g_installs.end(), InstallLess);

    for (int i = 0; i < static_cast<int>(g_installs.size()); ++i) {
        const MinecraftInstall& install = g_installs[i];
        std::wstring name = DisplayName(install);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = const_cast<wchar_t*>(name.c_str());
        ListView_InsertItem(g_list, &item);
        ListView_SetItemText(g_list, i, 1, const_cast<wchar_t*>(StatusText(install.status).c_str()));
        ListView_SetItemText(g_list, i, 2, const_cast<wchar_t*>(install.path.c_str()));
    }
}

void SelectBestInstall() {
    int bestIndex = -1;
    {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        for (int i = 0; i < static_cast<int>(g_installs.size()); ++i) {
            if (g_installs[i].status == PatchStatus::NeedsPatch) {
                bestIndex = i;
                break;
            }
        }
        if (bestIndex < 0 && !g_installs.empty()) {
            bestIndex = 0;
        }
    }

    if (bestIndex >= 0) {
        ListView_SetItemState(g_list, bestIndex, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
}

void UpdateSelectedSummary() {
    MinecraftInstall* install = SelectedInstall();
    if (install == nullptr) {
        SetText(g_detectedLabel, g_installs.empty() ? L"Not scanned" : L"None selected");
        SetText(g_stateLabel, g_installs.empty() ? L"Click Scan to search for Minecraft.Windows.exe." : L"Choose an installation");
        UpdateButtonStates();
        return;
    }

    SetText(g_detectedLabel, DisplayName(*install));
    SetText(g_stateLabel, StatusText(install->status));
    SetText(g_message, install->message);
    UpdateButtonStates();
}

void ReplaceInstall(const MinecraftInstall& install) {
    std::lock_guard<std::mutex> lock(g_installsMutex);
    auto existing = std::find_if(g_installs.begin(), g_installs.end(), [&](const MinecraftInstall& item) {
        return IEquals(item.path, install.path);
    });
    if (existing == g_installs.end()) {
        g_installs.push_back(install);
    } else {
        *existing = install;
    }
    std::sort(g_installs.begin(), g_installs.end(), InstallLess);
}

bool HasInstallWithStatus(PatchStatus status) {
    std::lock_guard<std::mutex> lock(g_installsMutex);
    return std::any_of(g_installs.begin(), g_installs.end(), [&](const MinecraftInstall& install) {
        return install.status == status;
    });
}

void UpdateButtonStates() {
    MinecraftInstall* selected = SelectedInstall();
    bool canUseControls = !g_isBusy;
    bool canModify = canUseControls && !g_isScanning;
    EnableWindow(g_scanButton, canUseControls && !g_isScanning);
    EnableWindow(g_pauseButton, canUseControls && g_isScanning);
    EnableWindow(g_stopButton, canUseControls && g_isScanning);
    EnableWindow(g_chooseButton, canModify);
    EnableWindow(g_patchButton, canModify && selected != nullptr && selected->status == PatchStatus::NeedsPatch);
    EnableWindow(g_patchAllButton, canModify && HasInstallWithStatus(PatchStatus::NeedsPatch));
}

std::wstring FormatElapsed() {
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - g_scanStartedAt).count();
    int hours = static_cast<int>(elapsed / 3600);
    int minutes = static_cast<int>((elapsed % 3600) / 60);
    int seconds = static_cast<int>(elapsed % 60);
    wchar_t buffer[32];
    if (hours > 0) {
        swprintf_s(buffer, L"%02d:%02d:%02d", hours, minutes, seconds);
    } else {
        swprintf_s(buffer, L"%02d:%02d", minutes, seconds);
    }
    return buffer;
}

void UpdateScanStatusText() {
    if (!g_isScanning) {
        return;
    }

    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        count = g_installs.size();
    }

    std::wstring elapsed = FormatElapsed();
    std::wstring found = std::to_wstring(count);
    if (g_stoppingScan) {
        SetText(g_stateLabel, L"Stopping scan... " + elapsed);
        SetText(g_message, L"Stopping scan...\r\nElapsed: " + elapsed + L"\r\nFound: " + found + L" installation(s).");
    } else if (g_pauseScan) {
        SetText(g_stateLabel, L"Scan paused at " + elapsed);
        SetText(g_message, L"Scan paused.\r\nElapsed: " + elapsed + L"\r\nFound: " + found + L" installation(s).\r\nClick Resume to continue or Stop to cancel.");
    } else {
        SetText(g_stateLabel, L"Scanning... " + elapsed);
        SetText(g_message, L"Scanning for Minecraft.Windows.exe...\r\nElapsed: " + elapsed + L"\r\nFound: " + found + L" installation(s).\r\nYou can Pause or Stop the scan at any time.");
    }
}

void AdvanceScanProgress() {
    if (!g_isScanning || g_pauseScan || g_stoppingScan) {
        return;
    }

    g_progressPosition += g_progressDirection * 4;
    if (g_progressPosition >= 100) {
        g_progressPosition = 100;
        g_progressDirection = -1;
    } else if (g_progressPosition <= 0) {
        g_progressPosition = 0;
        g_progressDirection = 1;
    }

    SendMessageW(g_progress, PBM_SETPOS, static_cast<WPARAM>(g_progressPosition), 0);
}

void UpdateTimedScanUi() {
    if (!g_isScanning) {
        return;
    }

    AdvanceScanProgress();

    int elapsedSecond = static_cast<int>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - g_scanStartedAt).count());
    if (elapsedSecond != g_lastStatusSecond) {
        g_lastStatusSecond = elapsedSecond;
        UpdateScanStatusText();
    }
}

void StartScan() {
    if (g_isScanning) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        g_installs.clear();
    }
    RefreshList();
    SetText(g_detectedLabel, L"Scanning");
    SetText(g_stateLabel, L"Scanning for Minecraft.Windows.exe...");
    SetText(g_message, L"Scanning common Minecraft and launcher folders...");

    g_cancelScan = false;
    g_pauseScan = false;
    g_stoppingScan = false;
    g_isScanning = true;
    g_scanStartedAt = std::chrono::steady_clock::now();
    g_progressPosition = 0;
    g_progressDirection = 1;
    g_lastStatusSecond = -1;
    ShowWindow(g_scanLabel, SW_SHOW);
    ShowWindow(g_progress, SW_SHOW);
    SendMessageW(g_progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    SendMessageW(g_progress, PBM_SETPOS, 0, 0);
    SetTimer(g_mainWindow, IdTimer, 100, nullptr);
    UpdateButtonStates();
    UpdateScanStatusText();

    if (g_scanThread.joinable()) {
        g_scanThread.join();
    }
    g_scanThread = std::thread(ScanWorker);
}

void TogglePause() {
    if (!g_isScanning) {
        return;
    }

    g_pauseScan = !g_pauseScan;
    SetText(g_pauseButton, g_pauseScan ? L"Resume" : L"Pause");
    UpdateScanStatusText();
}

void StopScan() {
    if (!g_isScanning) {
        return;
    }

    g_stoppingScan = true;
    g_pauseScan = false;
    g_cancelScan = true;
    SetText(g_stateLabel, L"Stopping scan...");
    SetText(g_message, L"Stopping scan...");
}

void FinishScan(bool cancelled) {
    if (g_scanThread.joinable()) {
        g_scanThread.join();
    }

    g_isScanning = false;
    KillTimer(g_mainWindow, IdTimer);
    SendMessageW(g_progress, PBM_SETPOS, 0, 0);
    ShowWindow(g_scanLabel, SW_HIDE);
    ShowWindow(g_progress, SW_HIDE);
    SetText(g_pauseButton, L"Pause");
    RefreshList();

    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        count = g_installs.size();
    }

    if (cancelled) {
        SetText(g_stateLabel, L"Scan stopped");
        SetText(g_message, count == 0
            ? L"Scan stopped."
            : L"Scan stopped. Found " + std::to_wstring(count) + L" installation(s) before stopping.");
    } else if (count == 0) {
        SetText(g_detectedLabel, L"Minecraft not found");
        SetText(g_stateLabel, L"Minecraft not found");
        SetText(g_message, L"Minecraft was not found.\r\n\r\nMake sure you have a sideloaded copy installed, or choose Minecraft.Windows.exe manually.");
    } else {
        SelectBestInstall();
        SetText(g_message, L"Scan complete. Found " + std::to_wstring(count) + L" installation(s).");
    }

    UpdateButtonStates();
}

bool EnsureMinecraftClosed() {
    if (!IsMinecraftRunning()) {
        return true;
    }

    int result = MessageBoxW(g_mainWindow,
        L"Minecraft is currently running and must be closed before patching.\r\n\r\nClose Minecraft and continue?",
        AppTitle,
        MB_OKCANCEL | MB_ICONWARNING);
    if (result != IDOK) {
        SetText(g_message, L"Operation cancelled.");
        return false;
    }

    g_isBusy = true;
    SetText(g_stateLabel, L"Closing Minecraft...");
    SetText(g_message, L"Closing Minecraft...");
    UpdateButtonStates();
    bool closed = CloseMinecraft();
    g_isBusy = false;
    if (!closed) {
        SetText(g_message, L"Minecraft could not be closed. Close it manually, then try again.");
    }
    UpdateButtonStates();
    return closed;
}

void PatchOne(const MinecraftInstall& install) {
    if (install.status == PatchStatus::AlreadyPatched) {
        SetText(g_message, L"This Minecraft installation is already patched. No action is needed.");
        return;
    }

    if (install.status == PatchStatus::StoreProtected) {
        SetText(g_message,
            L"Microsoft Store version detected.\r\n\r\n"
            L"This version is protected by Windows AppX and cannot be safely modified directly.\r\n"
            L"Please use a sideloaded version or one installed by Minecraft Version Launcher.");
        return;
    }

    if (install.status != PatchStatus::NeedsPatch) {
        SetText(g_message, install.message);
        return;
    }

    if (!EnsureMinecraftClosed()) {
        return;
    }

    g_isBusy = true;
    SetText(g_stateLabel, L"Applying the KeyPatcher fix...");
    SetText(g_message, L"Applying the KeyPatcher fix...");
    UpdateButtonStates();
    PatchResult result = PatchFile(install.path);
    ReplaceInstall(result.install);
    RefreshList();
    SelectBestInstall();
    SetText(g_message, result.success ? L"Patch complete\r\n\r\n" + result.message : result.message);
    g_isBusy = false;
    UpdateButtonStates();
}

void PatchSelected() {
    MinecraftInstall* selected = SelectedInstall();
    if (selected == nullptr) {
        MessageBoxW(g_mainWindow, L"Choose Minecraft.Windows.exe first.", AppTitle, MB_OK | MB_ICONINFORMATION);
        return;
    }
    PatchOne(*selected);
}

void PatchAll() {
    std::vector<MinecraftInstall> targets;
    {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        for (const MinecraftInstall& install : g_installs) {
            if (install.status == PatchStatus::NeedsPatch) {
                targets.push_back(install);
            }
        }
    }

    if (targets.empty()) {
        MessageBoxW(g_mainWindow, L"No Minecraft installation needs patching.", AppTitle, MB_OK | MB_ICONINFORMATION);
        return;
    }

    if (!EnsureMinecraftClosed()) {
        return;
    }

    g_isBusy = true;
    SetText(g_stateLabel, L"Patching all needed installations...");
    SetText(g_message, L"Patching all needed installations...");
    UpdateButtonStates();

    std::wstring results;
    for (const MinecraftInstall& target : targets) {
        PatchResult result = PatchFile(target.path);
        ReplaceInstall(result.install);
        results += DisplayName(result.install) + L": " + (result.success ? L"patched" : result.message) + L"\r\n";
    }

    RefreshList();
    SelectBestInstall();
    SetText(g_message, results);
    g_isBusy = false;
    UpdateButtonStates();
}

void ChooseFile() {
    wchar_t fileName[MAX_PATH] = {};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = g_mainWindow;
    dialog.lpstrFilter = L"Minecraft.Windows.exe\0Minecraft.Windows.exe\0";
    dialog.lpstrFile = fileName;
    dialog.nMaxFile = MAX_PATH;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    dialog.lpstrTitle = L"Choose Minecraft.Windows.exe";

    if (!GetOpenFileNameW(&dialog)) {
        return;
    }

    MinecraftInstall install = Analyze(fileName);
    if (install.status == PatchStatus::NotNeeded) {
        MessageBoxW(g_mainWindow, install.message.c_str(), AppTitle, MB_OK | MB_ICONINFORMATION);
        return;
    }

    ReplaceInstall(install);
    RefreshList();
    SelectBestInstall();
    UpdateSelectedSummary();
}

void ResizeControls(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    int margin = 18;
    int contentWidth = width - margin * 2;
    int y = margin;

    MoveWindow(g_detectedLabel, margin + 86, y + 32, contentWidth - 86, 22, TRUE);
    MoveWindow(g_stateLabel, margin + 86, y + 58, contentWidth - 86, 22, TRUE);
    MoveWindow(g_scanLabel, margin, y + 84, 80, 22, TRUE);
    MoveWindow(g_progress, margin + 86, y + 84, contentWidth - 86, 18, TRUE);
    int listHeight = height - 292;
    if (listHeight < 120) {
        listHeight = 120;
    }
    MoveWindow(g_list, margin, y + 112, contentWidth, listHeight, TRUE);
    int actionsY = height - 156;
    MoveWindow(g_scanButton, margin, actionsY, 76, 28, TRUE);
    MoveWindow(g_pauseButton, margin + 84, actionsY, 76, 28, TRUE);
    MoveWindow(g_stopButton, margin + 168, actionsY, 76, 28, TRUE);
    MoveWindow(g_chooseButton, margin + 252, actionsY, 94, 28, TRUE);
    MoveWindow(g_patchButton, margin + 354, actionsY, 76, 28, TRUE);
    MoveWindow(g_patchAllButton, margin + 438, actionsY, 126, 28, TRUE);
    MoveWindow(g_message, margin, height - 118, contentWidth, 82, TRUE);
    MoveWindow(g_creditLabel, width - 250, height - 26, 230, 20, TRUE);
}

HWND CreateLabel(HWND parent, const wchar_t* text, int x, int y, int w, int h) {
    HWND control = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE, x, y, w, h, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    return control;
}

HWND CreateButton(HWND parent, const wchar_t* text, int id) {
    HWND control = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 80, 28, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    return control;
}

void InitializeUi(HWND hwnd) {
    g_font = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_smallFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    CreateLabel(hwnd, L"EasyKeyPatcher", 18, 18, 300, 24);
    CreateLabel(hwnd, L"Detected:", 18, 50, 80, 22);
    g_detectedLabel = CreateLabel(hwnd, L"Not scanned", 104, 50, 600, 22);
    CreateLabel(hwnd, L"Status:", 18, 76, 80, 22);
    g_stateLabel = CreateLabel(hwnd, L"Click Scan to search for Minecraft.Windows.exe.", 104, 76, 600, 22);
    g_scanLabel = CreateLabel(hwnd, L"Scan:", 18, 102, 80, 22);
    ShowWindow(g_scanLabel, SW_HIDE);

    g_progress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_CHILD, 104, 102, 600, 18, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    ShowWindow(g_progress, SW_HIDE);

    g_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, nullptr, WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL, 18, 130, 780, 250, hwnd, reinterpret_cast<HMENU>(IdList), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_list, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.cx = 160;
    column.pszText = const_cast<wchar_t*>(L"Version");
    ListView_InsertColumn(g_list, 0, &column);
    column.cx = 150;
    column.pszText = const_cast<wchar_t*>(L"Status");
    ListView_InsertColumn(g_list, 1, &column);
    column.cx = 500;
    column.pszText = const_cast<wchar_t*>(L"Path");
    ListView_InsertColumn(g_list, 2, &column);

    g_scanButton = CreateButton(hwnd, L"Scan", IdScan);
    g_pauseButton = CreateButton(hwnd, L"Pause", IdPause);
    g_stopButton = CreateButton(hwnd, L"Stop", IdStop);
    g_chooseButton = CreateButton(hwnd, L"Choose file", IdChoose);
    g_patchButton = CreateButton(hwnd, L"Patch", IdPatch);
    g_patchAllButton = CreateButton(hwnd, L"Patch all needed", IdPatchAll);

    g_message = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"Click Scan to search for Minecraft.Windows.exe, or choose the file manually.",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL, 18, 400, 780, 82, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_message, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);

    g_creditLabel = CreateLabel(hwnd, L"Made with love by AshhTW \u2665", 0, 0, 230, 20);
    SendMessageW(g_creditLabel, WM_SETFONT, reinterpret_cast<WPARAM>(g_smallFont), TRUE);

    UpdateButtonStates();
    ResizeControls(hwnd);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_CREATE:
            InitializeUi(hwnd);
            return 0;

        case WM_SIZE:
            ResizeControls(hwnd);
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IdScan: StartScan(); return 0;
                case IdPause: TogglePause(); return 0;
                case IdStop: StopScan(); return 0;
                case IdChoose: ChooseFile(); return 0;
                case IdPatch: PatchSelected(); return 0;
                case IdPatchAll: PatchAll(); return 0;
            }
            return 0;

        case WM_NOTIFY:
            if (reinterpret_cast<NMHDR*>(lParam)->hwndFrom == g_list &&
                reinterpret_cast<NMHDR*>(lParam)->code == LVN_ITEMCHANGED) {
                UpdateSelectedSummary();
            }
            return 0;

        case WM_CTLCOLORSTATIC:
            if (reinterpret_cast<HWND>(lParam) == g_creditLabel) {
                SetTextColor(reinterpret_cast<HDC>(wParam), GetSysColor(COLOR_GRAYTEXT));
                SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
            }
            break;

        case WM_TIMER:
            if (wParam == IdTimer) {
                UpdateTimedScanUi();
            }
            return 0;

        case WM_SCAN_FOUND: {
            MinecraftInstall* install = reinterpret_cast<MinecraftInstall*>(lParam);
            ReplaceInstall(*install);
            delete install;
            RefreshList();
            SelectBestInstall();
            UpdateScanStatusText();
            return 0;
        }

        case WM_SCAN_DONE:
            FinishScan(wParam != 0);
            return 0;

        case WM_DESTROY:
            g_cancelScan = true;
            g_pauseScan = false;
            if (g_scanThread.joinable()) {
                g_scanThread.join();
            }
            if (g_font) DeleteObject(g_font);
            if (g_smallFont) DeleteObject(g_smallFont);
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    INITCOMMONCONTROLSEX controls{};
    controls.dwSize = sizeof(controls);
    controls.dwICC = ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&controls);

    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"EasyKeyPatcherWindow";
    windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);

    RegisterClassW(&windowClass);

    g_mainWindow = CreateWindowExW(
        0,
        windowClass.lpszClassName,
        AppTitle,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        900,
        580,
        nullptr,
        nullptr,
        instance,
        nullptr);

    if (g_mainWindow == nullptr) {
        return 1;
    }

    ShowWindow(g_mainWindow, showCommand);
    UpdateWindow(g_mainWindow);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return static_cast<int>(msg.wParam);
}
