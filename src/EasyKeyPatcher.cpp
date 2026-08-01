#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <appmodel.h>
#include <shellapi.h>
#include <urlmon.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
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
#pragma comment(lib, "urlmon.lib")

namespace {

constexpr wchar_t AppTitle[] = L"EasyKeyPatcher";
constexpr wchar_t TargetFileName[] = L"Minecraft.Windows.exe";
constexpr wchar_t MCLauncherZipUrl[] = L"https://github.com/MCMrARM/mc-w10-version-launcher/releases/latest/download/MCLauncher.zip";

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

struct StorePackageInfo {
    const wchar_t* folderPrefix;
    const wchar_t* packageFamilyName;
};

enum ControlId {
    IdList = 100,
    IdScan,
    IdPause,
    IdStop,
    IdChoose,
    IdPatch,
    IdPatchAll,
    IdInstallLauncher,
    IdOpenInstalledLauncher,
    IdInstallPathEdit,
    IdInstallPathBrowse,
    IdInstallPathOk,
    IdInstallPathCancel,
    IdToggleLanguage,
    IdTimer = 200
};

constexpr UINT WM_SCAN_FOUND = WM_APP + 1;
constexpr UINT WM_SCAN_DONE = WM_APP + 2;
constexpr UINT WM_LAUNCHER_PROGRESS = WM_APP + 3;
constexpr UINT WM_LAUNCHER_DONE = WM_APP + 4;

enum class AppPage {
    KeyPatcher,
    Versions
};

enum class UiLanguage {
    English,
    Chinese
};

HWND g_mainWindow = nullptr;
HWND g_tab = nullptr;
HWND g_languageButton = nullptr;
HWND g_appTitleLabel = nullptr;
HWND g_detectedTitleLabel = nullptr;
HWND g_detectedLabel = nullptr;
HWND g_statusTitleLabel = nullptr;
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
HWND g_versionsTitleLabel = nullptr;
HWND g_versionsInfo = nullptr;
HWND g_launcherProgress = nullptr;
HWND g_installLauncherButton = nullptr;
HWND g_openInstalledLauncherButton = nullptr;
HWND g_creditLabel = nullptr;
HFONT g_font = nullptr;
HFONT g_smallFont = nullptr;

AppPage g_currentPage = AppPage::KeyPatcher;
UiLanguage g_language = UiLanguage::English;
std::vector<MinecraftInstall> g_installs;
std::mutex g_installsMutex;
std::thread g_scanThread;
std::thread g_launcherThread;
std::atomic_bool g_isScanning{false};
std::atomic_bool g_isBusy{false};
std::atomic_bool g_isLauncherInstalling{false};
std::atomic_bool g_cancelScan{false};
std::atomic_bool g_pauseScan{false};
std::atomic_bool g_stoppingScan{false};
std::atomic_bool g_detectedStorePackageAnyVersion{false};
std::chrono::steady_clock::time_point g_scanStartedAt;
int g_progressPosition = 0;
int g_progressDirection = 1;
int g_lastStatusSecond = -1;
bool g_isRefreshingList = false;
std::wstring g_launcherInstallDir;

std::wstring ToLower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(towlower(ch));
    });
    return value;
}

bool IsChinese() {
    return g_language == UiLanguage::Chinese;
}

std::wstring T(const wchar_t* english, const wchar_t* chinese) {
    return IsChinese() ? std::wstring(chinese) : std::wstring(english);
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

std::wstring QuoteArg(const std::wstring& value) {
    std::wstring quoted = L"\"";
    for (wchar_t ch : value) {
        if (ch == L'"') {
            quoted += L'\\';
        }
        quoted += ch;
    }
    quoted += L"\"";
    return quoted;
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

bool EnsureDirectoryExists(const std::wstring& path) {
    if (path.empty()) {
        return false;
    }

    if (DirectoryExists(path)) {
        return true;
    }

    int result = SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
    return result == ERROR_SUCCESS || result == ERROR_ALREADY_EXISTS || DirectoryExists(path);
}

bool IsDirectoryEmpty(const std::wstring& path) {
    if (!DirectoryExists(path)) {
        return true;
    }

    std::wstring pattern = JoinPath(path, L"*");
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return true;
    }

    bool empty = true;
    do {
        std::wstring name = data.cFileName;
        if (name != L"." && name != L"..") {
            empty = false;
            break;
        }
    } while (FindNextFileW(find, &data));

    FindClose(find);
    return empty;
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

std::wstring GetDefaultLauncherDir() {
    std::wstring localAppData = GetKnownFolderPath(FOLDERID_LocalAppData);
    if (localAppData.empty()) {
        localAppData = GetEnvPath(L"LOCALAPPDATA");
    }
    if (localAppData.empty()) {
        localAppData = GetEnvPath(L"USERPROFILE");
    }
    return JoinPath(JoinPath(localAppData, L"EasyKeyPatcher"), L"MCLauncher");
}

std::wstring LauncherExePath() {
    return JoinPath(g_launcherInstallDir, L"MCLauncher.exe");
}

bool IsValidMCLauncherFolder(const std::wstring& folder) {
    static const wchar_t* requiredFiles[] = {
        L"MCLauncher.exe",
        L"Newtonsoft.Json.dll",
        L"WUTokenHelper.dll",
        L"GDKLaunchShim.exe",
        L"GDKDecryptHelper.exe"
    };

    if (!DirectoryExists(folder)) {
        return false;
    }

    for (const wchar_t* file : requiredFiles) {
        if (!FileExists(JoinPath(folder, file))) {
            return false;
        }
    }

    return true;
}

std::wstring SelectFolder(const std::wstring& title, const std::wstring& initialPath) {
    BROWSEINFOW browse{};
    browse.hwndOwner = g_mainWindow;
    browse.lpszTitle = title.c_str();
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    browse.lpfn = [](HWND hwnd, UINT message, LPARAM, LPARAM data) -> int {
        if (message == BFFM_INITIALIZED && data != 0) {
            SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, data);
        }
        return 0;
    };
    browse.lParam = reinterpret_cast<LPARAM>(initialPath.c_str());

    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&browse);
    if (pidl == nullptr) {
        return L"";
    }

    wchar_t selectedPath[MAX_PATH] = {};
    bool ok = SHGetPathFromIDListW(pidl, selectedPath) != FALSE;
    CoTaskMemFree(pidl);
    return ok ? std::wstring(selectedPath) : L"";
}

struct InstallPathDialogState {
    std::wstring path;
    bool accepted = false;
};

LRESULT CALLBACK InstallPathDialogProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    InstallPathDialogState* state = reinterpret_cast<InstallPathDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (message) {
        case WM_CREATE: {
            CREATESTRUCTW* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            state = reinterpret_cast<InstallPathDialogState*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);

            HWND label = CreateWindowExW(0, L"STATIC", T(L"Install MCLauncher to:", L"将 MCLauncher 安装到：").c_str(), WS_CHILD | WS_VISIBLE, 12, 14, 360, 20, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);

            HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", state->path.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 12, 42, 372, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdInstallPathEdit)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);

            HWND browse = CreateWindowExW(0, L"BUTTON", T(L"Browse...", L"浏览...").c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP, 392, 41, 86, 26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdInstallPathBrowse)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(browse, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);

            HWND note = CreateWindowExW(0, L"STATIC", T(L"If the folder already contains MCLauncher, EasyKeyPatcher will ask before reinstalling or updating.", L"如果文件夹已包含 MCLauncher，EasyKeyPatcher 会先询问是否重新安装或更新。").c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT, 12, 78, 466, 36, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(note, WM_SETFONT, reinterpret_cast<WPARAM>(g_smallFont), TRUE);

            HWND ok = CreateWindowExW(0, L"BUTTON", T(L"Install", L"安装").c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 304, 120, 82, 28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdInstallPathOk)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(ok, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
            HWND cancel = CreateWindowExW(0, L"BUTTON", T(L"Cancel", L"取消").c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP, 396, 120, 82, 28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdInstallPathCancel)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(cancel, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
            return 0;
        }

        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IdInstallPathBrowse: {
                    if (state == nullptr) {
                        return 0;
                    }
                    wchar_t current[MAX_PATH * 2] = {};
                    GetDlgItemTextW(hwnd, IdInstallPathEdit, current, static_cast<int>(sizeof(current) / sizeof(current[0])));
                    std::wstring chosen = SelectFolder(T(L"Choose where to install MCLauncher", L"选择 MCLauncher 安装位置"), current[0] ? current : state->path);
                    if (!chosen.empty()) {
                        SetDlgItemTextW(hwnd, IdInstallPathEdit, chosen.c_str());
                    }
                    return 0;
                }
                case IdInstallPathOk: {
                    if (state != nullptr) {
                        wchar_t path[MAX_PATH * 2] = {};
                        GetDlgItemTextW(hwnd, IdInstallPathEdit, path, static_cast<int>(sizeof(path) / sizeof(path[0])));
                        state->path = path;
                        state->accepted = !state->path.empty();
                    }
                    DestroyWindow(hwnd);
                    return 0;
                }
                case IdInstallPathCancel:
                    DestroyWindow(hwnd);
                    return 0;
            }
            return 0;

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

std::wstring PromptInstallPath(const std::wstring& defaultPath) {
    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSW dialogClass{};
        dialogClass.lpfnWndProc = InstallPathDialogProc;
        dialogClass.hInstance = GetModuleHandleW(nullptr);
        dialogClass.lpszClassName = L"EasyKeyPatcherInstallPathDialog";
        dialogClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        dialogClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        RegisterClassW(&dialogClass);
        classRegistered = true;
    }

    InstallPathDialogState state{defaultPath, false};

    RECT parent{};
    GetWindowRect(g_mainWindow, &parent);
    int width = 500;
    int height = 190;
    int x = parent.left + ((parent.right - parent.left) - width) / 2;
    int y = parent.top + ((parent.bottom - parent.top) - height) / 2;

    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"EasyKeyPatcherInstallPathDialog",
        T(L"Install MCLauncher", L"安装 MCLauncher").c_str(),
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE,
        x,
        y,
        width,
        height,
        g_mainWindow,
        nullptr,
        GetModuleHandleW(nullptr),
        &state);

    if (dialog == nullptr) {
        return L"";
    }

    EnableWindow(g_mainWindow, FALSE);
    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(g_mainWindow, TRUE);
    SetForegroundWindow(g_mainWindow);

    return state.accepted ? state.path : L"";
}

std::wstring GetTempZipPath() {
    wchar_t tempPath[MAX_PATH] = {};
    DWORD length = GetTempPathW(MAX_PATH, tempPath);
    std::wstring base = length == 0 ? GetEnvPath(L"TEMP") : std::wstring(tempPath);
    return JoinPath(base, L"EasyKeyPatcher-MCLauncher-" + std::to_wstring(GetCurrentProcessId()) + L".zip");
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
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
        return L"Unknown version";
    }

    VS_FIXEDFILEINFO* fixedInfo = nullptr;
    UINT fixedInfoSize = 0;
    if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixedInfo), &fixedInfoSize) && fixedInfo != nullptr) {
        return FormatVersion(*fixedInfo);
    }

    return L"Unknown version";
}

std::wstring VersionFromPackageFullName(const std::wstring& packageFullName) {
    size_t firstUnderscore = packageFullName.find(L'_');
    if (firstUnderscore == std::wstring::npos) {
        return L"Unknown version";
    }

    size_t secondUnderscore = packageFullName.find(L'_', firstUnderscore + 1);
    if (secondUnderscore == std::wstring::npos || secondUnderscore <= firstUnderscore + 1) {
        return L"Unknown version";
    }

    std::wstring version = packageFullName.substr(firstUnderscore + 1, secondUnderscore - firstUnderscore - 1);
    return ParseVersion(version).major == INT_MAX ? L"Unknown version" : version;
}

std::wstring DisplayName(const MinecraftInstall& install) {
    if (install.status == PatchStatus::StoreProtected) {
        return install.version.empty() || install.version == L"Unknown version"
            ? L"Microsoft Store Minecraft"
            : L"Minecraft " + install.version;
    }

    return install.version.empty() || install.version == L"Unknown version"
        ? L"Minecraft.Windows.exe"
        : L"Minecraft " + install.version;
}

std::wstring VersionColumnText(const MinecraftInstall& install) {
    if (install.version.empty() || install.version == L"Unknown version") {
        return install.status == PatchStatus::StoreProtected ? L"Store" : L"Unknown";
    }

    return install.version;
}

std::wstring StatusText(PatchStatus status) {
    switch (status) {
        case PatchStatus::NeedsPatch: return T(L"Needs patch", L"需要修补");
        case PatchStatus::AlreadyPatched: return T(L"Already patched", L"已修补");
        case PatchStatus::NotNeeded: return T(L"Not needed", L"不需要");
        case PatchStatus::Unsupported: return T(L"Unsupported", L"不支持");
        case PatchStatus::StoreProtected: return T(L"Microsoft Store version", L"Microsoft Store 版本");
        case PatchStatus::Missing: return T(L"Minecraft not found", L"找不到 Minecraft");
        case PatchStatus::PatchFailed: return T(L"Patch failed", L"修补失败");
    }

    return T(L"Unknown", L"未知");
}

std::wstring InstallMessage(const MinecraftInstall& install) {
    switch (install.status) {
        case PatchStatus::NeedsPatch:
            return T(L"Patch needed.", L"需要修补。");
        case PatchStatus::AlreadyPatched:
            return T(L"This Minecraft installation is already patched. No action is needed.",
                     L"这个 Minecraft 已经修补，不需要再次操作。");
        case PatchStatus::NotNeeded:
            return T(L"Minecraft 1.20 or newer does not need KeyPatcher, so this installation is hidden from scan results.",
                     L"Minecraft 1.20 或更新版本不需要 KeyPatcher，因此扫描结果会隐藏。");
        case PatchStatus::StoreProtected:
            return T(L"Microsoft Store version detected.\r\n\r\nThis version is protected by Windows AppX and cannot be safely modified directly.",
                     L"检测到 Microsoft Store 版本。\r\n\r\n此版本受到 Windows AppX 保护，无法安全地直接修改。");
        case PatchStatus::Missing:
            return T(L"Minecraft was not found.", L"找不到 Minecraft。");
        case PatchStatus::PatchFailed:
            return T(L"Patch failed.", L"修补失败。");
        case PatchStatus::Unsupported:
            if (!install.path.empty() && !IEquals(FileNameOf(install.path), TargetFileName)) {
                return T(L"Only the Minecraft for Windows client executable is supported. Choose Minecraft.Windows.exe.",
                         L"只支持 Minecraft for Windows 客户端执行文件。请选择 Minecraft.Windows.exe。");
            }
            if (install.message.find(L"could not be read") != std::wstring::npos) {
                return T(L"The file could not be read. Administrator permission may be required.",
                         L"无法读取文件。可能需要管理员权限。");
            }
            return T(L"Unsupported: the Xbox Live authentication public-key pattern used by KeyPatcher was not found.",
                     L"不支持：找不到 KeyPatcher 使用的 Xbox Live 验证公钥 pattern。");
    }

    return install.message;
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
    if (loweredPath.rfind(windowsApps, 0) != 0) {
        return false;
    }

    return loweredPath.size() == windowsApps.size() ||
        loweredPath[windowsApps.size()] == L'\\' ||
        loweredPath[windowsApps.size()] == L'/';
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

    if (IsWindowsAppsPath(path)) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::StoreProtected,
            L"Microsoft Store version detected. This version is protected by Windows AppX and cannot be safely modified directly."};
    }

    if (IsVersionAtLeast(parsedVersion, 1, 20)) {
        return MinecraftInstall{path, version, parsedVersion, PatchStatus::NotNeeded,
            L"Minecraft 1.20 or newer does not need KeyPatcher, so this installation is hidden from scan results."};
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
        return PatchResult{false, before, InstallMessage(before)};
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        before.status = PatchStatus::PatchFailed;
        return PatchResult{false, before, T(L"Patch failed: write permission was denied or the file is in use.",
                                            L"修补失败：没有写入权限，或文件正在使用中。")};
    }

    uint64_t offset = 0;
    bool found = FindPatternInFile(file, OldRootPublicKey, &offset);
    if (!found) {
        CloseHandle(file);
        MinecraftInstall current = Analyze(path);
        return PatchResult{false, current, InstallMessage(current)};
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
        return PatchResult{true, after, DisplayName(after) + T(L" now uses the updated Xbox Live authentication public key.",
                                                               L" 现在已使用新的 Xbox Live 验证公钥。")};
    }

    after.status = PatchStatus::PatchFailed;
    return PatchResult{false, after, T(L"Post-patch verification failed: the new public key was not written correctly.",
                                       L"修补后验证失败：新的公钥未正确写入。")};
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

void PostLauncherProgress(int percent, const std::wstring& message) {
    PostMessageW(g_mainWindow, WM_LAUNCHER_PROGRESS, static_cast<WPARAM>(percent), reinterpret_cast<LPARAM>(new std::wstring(message)));
}

struct DownloadCallback : public IBindStatusCallback {
    LONG refs = 1;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }

        if (riid == IID_IUnknown || riid == IID_IBindStatusCallback) {
            *ppvObject = static_cast<IBindStatusCallback*>(this);
            AddRef();
            return S_OK;
        }

        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return InterlockedIncrement(&refs);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG value = InterlockedDecrement(&refs);
        if (value == 0) {
            delete this;
        }
        return value;
    }

    HRESULT STDMETHODCALLTYPE OnStartBinding(DWORD, IBinding*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPriority(LONG*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OnLowResource(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnStopBinding(HRESULT, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBindInfo(DWORD* grfBINDF, BINDINFO* bindInfo) override {
        if (grfBINDF != nullptr) {
            *grfBINDF = BINDF_GETNEWESTVERSION | BINDF_NOWRITECACHE;
        }
        if (bindInfo != nullptr) {
            bindInfo->cbSize = sizeof(BINDINFO);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDataAvailable(DWORD, DWORD, FORMATETC*, STGMEDIUM*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnObjectAvailable(REFIID, IUnknown*) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE OnProgress(ULONG progress, ULONG progressMax, ULONG statusCode, LPCWSTR) override {
        if (progressMax > 0 &&
            (statusCode == BINDSTATUS_DOWNLOADINGDATA || statusCode == BINDSTATUS_ENDDOWNLOADDATA)) {
            int percent = static_cast<int>((static_cast<unsigned long long>(progress) * 70ULL) / progressMax);
            if (percent < 0) percent = 0;
            if (percent > 70) percent = 70;
            PostLauncherProgress(percent, T(L"Downloading MCLauncher from GitHub...", L"正在从 GitHub 下载 MCLauncher..."));
        }
        return S_OK;
    }
};

bool RunProcessAndWait(const std::wstring& commandLine, DWORD* exitCode) {
    std::wstring mutableCommand = commandLine;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION process{};
    BOOL ok = CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (!ok) {
        return false;
    }

    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    if (exitCode != nullptr) {
        *exitCode = code;
    }
    return true;
}

void PostLauncherDone(bool success, const std::wstring& message) {
    PostMessageW(g_mainWindow, WM_LAUNCHER_DONE, static_cast<WPARAM>(success ? 1 : 0), reinterpret_cast<LPARAM>(new std::wstring(message)));
}

void InstallLauncherWorker() {
    std::wstring targetDir = g_launcherInstallDir;
    std::wstring zipPath = GetTempZipPath();

    PostLauncherProgress(5, T(L"Preparing MCLauncher install folder...", L"正在准备 MCLauncher 安装文件夹..."));
    if (!EnsureDirectoryExists(targetDir)) {
        PostLauncherDone(false, T(L"Failed to create the selected MCLauncher folder.", L"无法创建选择的 MCLauncher 文件夹。"));
        return;
    }

    bool wasExistingLauncher = IsValidMCLauncherFolder(targetDir);
    if (!IsDirectoryEmpty(targetDir) && !wasExistingLauncher) {
        PostLauncherDone(false,
            T(L"The selected folder is not empty and does not look like a complete MCLauncher folder.\r\n\r\n"
              L"Choose an empty folder, or choose an existing folder that contains MCLauncher.exe and the required helper files.",
              L"选择的文件夹不是空的，而且看起来不是完整的 MCLauncher 文件夹。\r\n\r\n"
              L"请选择空文件夹，或选择包含 MCLauncher.exe 与必要 helper 文件的现有文件夹。"));
        return;
    }

    DeleteFileW(zipPath.c_str());
    PostLauncherProgress(10, T(L"Downloading MCLauncher from GitHub...", L"正在从 GitHub 下载 MCLauncher..."));
    DownloadCallback* callback = new DownloadCallback();
    HRESULT downloadResult = URLDownloadToFileW(nullptr, MCLauncherZipUrl, zipPath.c_str(), 0, callback);
    callback->Release();
    if (FAILED(downloadResult) || !FileExists(zipPath)) {
        PostLauncherDone(false,
            T(L"Failed to download MCLauncher.zip from GitHub.\r\n\r\n"
              L"Check your internet connection, or download MCLauncher manually from the official GitHub releases page.",
              L"无法从 GitHub 下载 MCLauncher.zip。\r\n\r\n"
              L"请检查网络连接，或从官方 GitHub Releases 页面手动下载 MCLauncher。"));
        return;
    }

    PostLauncherProgress(75, T(L"Extracting MCLauncher...", L"正在解压缩 MCLauncher..."));
    std::wstring tarPath = JoinPath(GetEnvPath(L"WINDIR"), L"System32\\tar.exe");
    if (!FileExists(tarPath)) {
        tarPath = L"tar.exe";
    }

    DWORD exitCode = 1;
    std::wstring command = QuoteArg(tarPath) + L" -xf " + QuoteArg(zipPath) + L" -C " + QuoteArg(targetDir);
    bool extracted = RunProcessAndWait(command, &exitCode) && exitCode == 0;
    DeleteFileW(zipPath.c_str());
    if (!extracted) {
        PostLauncherDone(false, T(L"Failed to extract MCLauncher.zip. The built-in Windows tar.exe tool did not complete successfully.",
                                  L"无法解压缩 MCLauncher.zip。Windows 内置 tar.exe 未成功完成。"));
        return;
    }

    PostLauncherProgress(95, T(L"Checking MCLauncher files...", L"正在检查 MCLauncher 文件..."));
    if (!IsValidMCLauncherFolder(targetDir)) {
        PostLauncherDone(false,
            T(L"MCLauncher was extracted, but required files were missing.\r\n\r\n"
              L"Expected: MCLauncher.exe, Newtonsoft.Json.dll, WUTokenHelper.dll, GDKLaunchShim.exe, and GDKDecryptHelper.exe.",
              L"MCLauncher 已解压缩，但缺少必要文件。\r\n\r\n"
              L"需要：MCLauncher.exe、Newtonsoft.Json.dll、WUTokenHelper.dll、GDKLaunchShim.exe、GDKDecryptHelper.exe。"));
        return;
    }

    PostLauncherDone(true,
        wasExistingLauncher
            ? T(L"MCLauncher was reinstalled or updated successfully.\r\n\r\nClick Open MCLauncher, install the Minecraft version you need, then return to EasyKeyPatcher and click Scan.",
                L"MCLauncher 已成功重新安装或更新。\r\n\r\n点击打开 MCLauncher，安装需要的 Minecraft 版本，然后回到 EasyKeyPatcher 点击扫描。")
            : T(L"MCLauncher is ready.\r\n\r\nClick Open MCLauncher, install the Minecraft version you need, then return to EasyKeyPatcher and click Scan.",
                L"MCLauncher 已准备完成。\r\n\r\n点击打开 MCLauncher，安装需要的 Minecraft 版本，然后回到 EasyKeyPatcher 点击扫描。"));
}

std::vector<std::wstring> GetInstalledPackageFullNames(const wchar_t* packageFamilyName) {
    UINT32 count = 0;
    UINT32 bufferLength = 0;
    LONG result = GetPackagesByPackageFamily(packageFamilyName, &count, nullptr, &bufferLength, nullptr);
    if (result != ERROR_INSUFFICIENT_BUFFER || count == 0 || bufferLength == 0) {
        return {};
    }

    std::vector<PWSTR> rawNames(count);
    std::vector<wchar_t> buffer(bufferLength);
    result = GetPackagesByPackageFamily(packageFamilyName, &count, rawNames.data(), &bufferLength, buffer.data());
    if (result != ERROR_SUCCESS) {
        return {};
    }

    std::vector<std::wstring> names;
    for (UINT32 i = 0; i < count; ++i) {
        if (rawNames[i] != nullptr && rawNames[i][0] != L'\0') {
            names.push_back(rawNames[i]);
        }
    }

    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
        VersionNumber av = ParseVersion(VersionFromPackageFullName(a));
        VersionNumber bv = ParseVersion(VersionFromPackageFullName(b));
        if (VersionLess(av, bv)) return false;
        if (VersionLess(bv, av)) return true;
        return ToLower(a) < ToLower(b);
    });
    return names;
}

std::wstring GetPackageInstallPath(const std::wstring& packageFullName) {
    UINT32 pathLength = 0;
    LONG result = GetPackagePathByFullName(packageFullName.c_str(), &pathLength, nullptr);
    if (result != ERROR_INSUFFICIENT_BUFFER || pathLength == 0) {
        return L"";
    }

    std::wstring path(pathLength, L'\0');
    result = GetPackagePathByFullName(packageFullName.c_str(), &pathLength, path.data());
    if (result != ERROR_SUCCESS) {
        return L"";
    }

    while (!path.empty() && path.back() == L'\0') {
        path.pop_back();
    }
    return path;
}

std::wstring FindWindowsAppsPackageExe(const std::wstring& folderPrefix) {
    std::wstring programFiles = GetEnvPath(L"ProgramFiles");
    if (programFiles.empty()) {
        return L"";
    }

    std::wstring windowsApps = JoinPath(programFiles, L"WindowsApps");
    std::wstring pattern = JoinPath(windowsApps, folderPrefix + L"*");
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return L"";
    }

    std::vector<std::wstring> candidates;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            continue;
        }

        std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") {
            continue;
        }

        std::wstring exePath = JoinPath(JoinPath(windowsApps, name), TargetFileName);
        if (FileExists(exePath)) {
            candidates.push_back(exePath);
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);

    if (candidates.empty()) {
        return L"";
    }

    std::sort(candidates.begin(), candidates.end(), [](const std::wstring& a, const std::wstring& b) {
        return ToLower(a) > ToLower(b);
    });
    return candidates.front();
}

std::vector<MinecraftInstall> DetectStoreProtectedInstalls() {
    static const StorePackageInfo packages[] = {
        {L"Microsoft.MinecraftUWP_", L"Microsoft.MinecraftUWP_8wekyb3d8bbwe"},
        {L"Microsoft.MinecraftWindowsBeta_", L"Microsoft.MinecraftWindowsBeta_8wekyb3d8bbwe"}
    };

    std::vector<MinecraftInstall> installs;

    for (const StorePackageInfo& package : packages) {
        bool packageFound = false;
        for (const std::wstring& packageFullName : GetInstalledPackageFullNames(package.packageFamilyName)) {
            packageFound = true;
            std::wstring version = VersionFromPackageFullName(packageFullName);
            VersionNumber parsedVersion = ParseVersion(version);
            std::wstring installPath = GetPackageInstallPath(packageFullName);
            if (installPath.empty() || !IsWindowsAppsPath(installPath)) {
                continue;
            }

            g_detectedStorePackageAnyVersion = true;
            if (IsVersionAtLeast(parsedVersion, 1, 20)) {
                continue;
            }

            std::wstring exePath = installPath.empty() ? L"" : JoinPath(installPath, TargetFileName);
            std::wstring displayPath = FileExists(exePath)
                ? exePath
                : L"Microsoft Store package: " + packageFullName;
            std::wstring message = std::wstring(L"Microsoft Store version detected.\r\n\r\n")
                + L"Version: " + version + L"\r\n"
                + L"This version is protected by Windows AppX and cannot be safely modified directly.\r\n"
                + L"EasyKeyPatcher will not change WindowsApps permissions. Please use MCLauncher, a sideloaded build, extracted build, or a custom folder version instead.";

            installs.push_back(MinecraftInstall{
                displayPath,
                version,
                parsedVersion,
                PatchStatus::StoreProtected,
                message
            });
        }

        if (packageFound) {
            continue;
        }

        std::wstring exePath = FindWindowsAppsPackageExe(package.folderPrefix);

        if (exePath.empty() || !IsWindowsAppsPath(exePath)) {
            continue;
        }

        std::wstring version = exePath.empty() ? L"Unknown version" : GetDisplayVersion(exePath);
        VersionNumber parsedVersion = ParseVersion(version);
        g_detectedStorePackageAnyVersion = true;
        if (IsVersionAtLeast(parsedVersion, 1, 20)) {
            continue;
        }

        std::wstring displayPath = exePath.empty()
            ? L"Microsoft Store package: " + std::wstring(package.packageFamilyName)
            : exePath;
        std::wstring message = std::wstring(L"Microsoft Store version detected.\r\n\r\n")
            + L"Version: " + version + L"\r\n"
            + L"This version is protected by Windows AppX and cannot be safely modified directly.\r\n"
            + L"EasyKeyPatcher will not change WindowsApps permissions. Please use MCLauncher, a sideloaded build, extracted build, or a custom folder version instead.";

        installs.push_back(MinecraftInstall{
            displayPath,
            version,
            parsedVersion,
            PatchStatus::StoreProtected,
            message
        });
    }

    return installs;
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
    for (MinecraftInstall& install : DetectStoreProtectedInstalls()) {
        if (g_cancelScan) {
            break;
        }

        std::wstring lowered = ToLower(install.path);
        if (foundPaths.insert(lowered).second) {
            PostMessageW(g_mainWindow, WM_SCAN_FOUND, 0, reinterpret_cast<LPARAM>(new MinecraftInstall(std::move(install))));
        }
    }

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
void UpdateLauncherUi();
void UpdateScanStatusText();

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
    std::vector<MinecraftInstall> installsSnapshot;
    {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        std::sort(g_installs.begin(), g_installs.end(), InstallLess);
        installsSnapshot = g_installs;
    }

    g_isRefreshingList = true;
    ListView_DeleteAllItems(g_list);

    for (int i = 0; i < static_cast<int>(installsSnapshot.size()); ++i) {
        const MinecraftInstall& install = installsSnapshot[i];
        std::wstring versionText = VersionColumnText(install);
        std::wstring statusText = StatusText(install.status);
        std::wstring pathText = install.path;
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = const_cast<wchar_t*>(versionText.c_str());
        int rowIndex = ListView_InsertItem(g_list, &item);
        if (rowIndex >= 0) {
            ListView_SetItemText(g_list, rowIndex, 1, const_cast<wchar_t*>(statusText.c_str()));
            ListView_SetItemText(g_list, rowIndex, 2, const_cast<wchar_t*>(pathText.c_str()));
        }
    }

    g_isRefreshingList = false;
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
        SetText(g_detectedLabel, g_installs.empty() ? T(L"Not scanned", L"尚未扫描") : T(L"None selected", L"未选择"));
        SetText(g_stateLabel, g_installs.empty() ? T(L"Click Scan to search for Minecraft.Windows.exe.", L"点击扫描搜索 Minecraft.Windows.exe。") : T(L"Choose an installation", L"选择一个安装版本"));
        SetText(g_message, g_installs.empty()
            ? T(L"Click Scan to search for Minecraft.Windows.exe, or choose the file manually.",
                L"点击扫描搜索 Minecraft.Windows.exe，或手动选择文件。")
            : T(L"Choose an installation from the list.",
                L"请从列表中选择一个安装版本。"));
        UpdateButtonStates();
        return;
    }

    SetText(g_detectedLabel, DisplayName(*install));
    SetText(g_stateLabel, StatusText(install->status));
    SetText(g_message, InstallMessage(*install));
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

bool HasNonStoreInstall() {
    std::lock_guard<std::mutex> lock(g_installsMutex);
    return std::any_of(g_installs.begin(), g_installs.end(), [](const MinecraftInstall& install) {
        return install.status != PatchStatus::StoreProtected;
    });
}

void UpdateButtonStates() {
    MinecraftInstall* selected = SelectedInstall();
    bool canUseControls = !g_isBusy && !g_isLauncherInstalling;
    bool canModify = canUseControls && !g_isScanning;
    EnableWindow(g_scanButton, canUseControls && !g_isScanning);
    EnableWindow(g_pauseButton, canUseControls && g_isScanning);
    EnableWindow(g_stopButton, canUseControls && g_isScanning);
    EnableWindow(g_chooseButton, canModify);
    EnableWindow(g_patchButton, canModify && selected != nullptr && selected->status == PatchStatus::NeedsPatch);
    EnableWindow(g_patchAllButton, canModify && HasInstallWithStatus(PatchStatus::NeedsPatch));
    EnableWindow(g_installLauncherButton, canUseControls && !g_isScanning);
    EnableWindow(g_openInstalledLauncherButton, canUseControls && IsValidMCLauncherFolder(g_launcherInstallDir));
    EnableWindow(g_languageButton, canUseControls);
}

void SetTabText(int index, const std::wstring& text) {
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = const_cast<wchar_t*>(text.c_str());
    TabCtrl_SetItem(g_tab, index, &item);
}

void SetColumnText(int index, const std::wstring& text) {
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT;
    column.pszText = const_cast<wchar_t*>(text.c_str());
    ListView_SetColumn(g_list, index, &column);
}

void ApplyLanguage() {
    SetText(g_languageButton, IsChinese() ? L"English" : L"中文");
    SetTabText(0, T(L"KeyPatcher", L"修补"));
    SetTabText(1, T(L"Versions", L"版本"));

    SetText(g_detectedTitleLabel, T(L"Detected:", L"检测到："));
    SetText(g_statusTitleLabel, T(L"Status:", L"状态："));
    SetText(g_scanLabel, T(L"Scan:", L"扫描："));

    SetColumnText(0, T(L"Version", L"版本"));
    SetColumnText(1, T(L"Status", L"状态"));
    SetColumnText(2, T(L"Path", L"路径"));

    SetText(g_scanButton, T(L"Scan", L"扫描"));
    SetText(g_pauseButton, g_pauseScan ? T(L"Resume", L"继续") : T(L"Pause", L"暂停"));
    SetText(g_stopButton, T(L"Stop", L"停止"));
    SetText(g_chooseButton, T(L"Choose file", L"选择文件"));
    SetText(g_patchButton, T(L"Patch", L"修补"));
    SetText(g_patchAllButton, T(L"Patch all needed", L"修补全部"));

    SetText(g_versionsTitleLabel, T(L"Versions", L"版本"));
    SetText(g_installLauncherButton, T(L"Install MCLauncher", L"安装 MCLauncher"));
    SetText(g_openInstalledLauncherButton, T(L"Open MCLauncher", L"打开 MCLauncher"));

    RefreshList();
    if (g_currentPage == AppPage::Versions) {
        UpdateLauncherUi();
    } else if (g_isScanning) {
        UpdateScanStatusText();
    } else {
        UpdateSelectedSummary();
    }
}

void ToggleLanguage() {
    g_language = IsChinese() ? UiLanguage::English : UiLanguage::Chinese;
    ApplyLanguage();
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
        SetText(g_stateLabel, T(L"Stopping scan... ", L"正在停止扫描... ") + elapsed);
        SetText(g_message, T(L"Stopping scan...\r\nElapsed: ", L"正在停止扫描...\r\n经过时间：") + elapsed + T(L"\r\nFound: ", L"\r\n已找到：") + found + T(L" installation(s).", L" 个安装版本。"));
    } else if (g_pauseScan) {
        SetText(g_stateLabel, T(L"Scan paused at ", L"扫描已暂停：") + elapsed);
        SetText(g_message, T(L"Scan paused.\r\nElapsed: ", L"扫描已暂停。\r\n经过时间：") + elapsed + T(L"\r\nFound: ", L"\r\n已找到：") + found + T(L" installation(s).\r\nClick Resume to continue or Stop to cancel.", L" 个安装版本。\r\n点击继续可恢复扫描，或点击停止取消。"));
    } else {
        SetText(g_stateLabel, T(L"Scanning... ", L"扫描中... ") + elapsed);
        SetText(g_message, T(L"Scanning for Minecraft.Windows.exe...\r\nElapsed: ", L"正在搜索 Minecraft.Windows.exe...\r\n经过时间：") + elapsed + T(L"\r\nFound: ", L"\r\n已找到：") + found + T(L" installation(s).\r\nYou can Pause or Stop the scan at any time.", L" 个安装版本。\r\n你可以随时暂停或停止扫描。"));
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
    SetText(g_detectedLabel, T(L"Scanning", L"扫描中"));
    SetText(g_stateLabel, T(L"Scanning for Minecraft.Windows.exe...", L"正在搜索 Minecraft.Windows.exe..."));
    SetText(g_message, T(L"Scanning common Minecraft and launcher folders...", L"正在扫描常见 Minecraft 与 launcher 文件夹..."));

    g_cancelScan = false;
    g_pauseScan = false;
    g_stoppingScan = false;
    g_detectedStorePackageAnyVersion = false;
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
    SetText(g_pauseButton, g_pauseScan ? T(L"Resume", L"继续") : T(L"Pause", L"暂停"));
    UpdateScanStatusText();
}

void StopScan() {
    if (!g_isScanning) {
        return;
    }

    g_stoppingScan = true;
    g_pauseScan = false;
    g_cancelScan = true;
    SetText(g_stateLabel, T(L"Stopping scan...", L"正在停止扫描..."));
    SetText(g_message, T(L"Stopping scan...", L"正在停止扫描..."));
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
    SetText(g_pauseButton, T(L"Pause", L"暂停"));
    RefreshList();

    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(g_installsMutex);
        count = g_installs.size();
    }

    if (cancelled) {
        SetText(g_stateLabel, T(L"Scan stopped", L"扫描已停止"));
        SetText(g_message, count == 0
            ? T(L"Scan stopped.", L"扫描已停止。")
            : T(L"Scan stopped. Found ", L"扫描已停止。停止前找到 ") + std::to_wstring(count) + T(L" installation(s) before stopping.", L" 个安装版本。"));
    } else if (count == 0) {
        if (g_detectedStorePackageAnyVersion) {
            SetText(g_detectedLabel, T(L"Microsoft Store Minecraft", L"Microsoft Store Minecraft"));
            SetText(g_stateLabel, T(L"Microsoft Store version only", L"只有 Microsoft Store 版本"));
            SetText(g_message,
                T(L"Only the official Microsoft Store version was detected.\r\n\r\n"
                  L"The Store version is protected by WindowsApps/AppX and cannot be safely patched directly.\r\n"
                  L"Use MCLauncher to install an older Minecraft version, then return to EasyKeyPatcher and click Scan or Choose file.",
                  L"只检测到 Microsoft Store 官方版本。\r\n\r\n"
                  L"Store 版本受到 WindowsApps/AppX 保护，无法安全地直接修补。\r\n"
                  L"请使用 MCLauncher 安装旧版 Minecraft，然后回到 EasyKeyPatcher 点击扫描或选择文件。"));
        } else {
            SetText(g_detectedLabel, T(L"Minecraft not found", L"找不到 Minecraft"));
            SetText(g_stateLabel, T(L"Minecraft not found", L"找不到 Minecraft"));
            SetText(g_message,
                T(L"Minecraft was not found.\r\n\r\n"
                  L"You can use MCLauncher to install an older Minecraft version, then return to EasyKeyPatcher and click Scan or Choose file.",
                  L"找不到 Minecraft。\r\n\r\n"
                  L"你可以使用 MCLauncher 安装旧版 Minecraft，然后回到 EasyKeyPatcher 点击扫描或选择文件。"));
        }
    } else if (!HasNonStoreInstall()) {
        SelectBestInstall();
        SetText(g_message,
            T(L"Only Microsoft Store Minecraft was found.\r\n\r\n"
              L"The Store version is protected by WindowsApps/AppX and cannot be safely patched directly.\r\n"
              L"Use MCLauncher to install an older Minecraft version, then return to EasyKeyPatcher and click Scan or Choose file.",
              L"只找到 Microsoft Store Minecraft。\r\n\r\n"
              L"Store 版本受到 WindowsApps/AppX 保护，无法安全地直接修补。\r\n"
              L"请使用 MCLauncher 安装旧版 Minecraft，然后回到 EasyKeyPatcher 点击扫描或选择文件。"));
    } else {
        SelectBestInstall();
        SetText(g_message, T(L"Scan complete. Found ", L"扫描完成。找到 ") + std::to_wstring(count) + T(L" installation(s).", L" 个安装版本。"));
    }

    UpdateButtonStates();
}

bool EnsureMinecraftClosed() {
    if (!IsMinecraftRunning()) {
        return true;
    }

    int result = MessageBoxW(g_mainWindow,
        T(L"Minecraft is currently running and must be closed before patching.\r\n\r\nClose Minecraft and continue?",
          L"Minecraft 正在运行，修补前需要先关闭。\r\n\r\n要关闭 Minecraft 并继续吗？").c_str(),
        AppTitle,
        MB_OKCANCEL | MB_ICONWARNING);
    if (result != IDOK) {
        SetText(g_message, T(L"Operation cancelled.", L"操作已取消。"));
        return false;
    }

    g_isBusy = true;
    SetText(g_stateLabel, T(L"Closing Minecraft...", L"正在关闭 Minecraft..."));
    SetText(g_message, T(L"Closing Minecraft...", L"正在关闭 Minecraft..."));
    UpdateButtonStates();
    bool closed = CloseMinecraft();
    g_isBusy = false;
    if (!closed) {
        SetText(g_message, T(L"Minecraft could not be closed. Close it manually, then try again.",
                             L"无法关闭 Minecraft。请手动关闭后再试一次。"));
    }
    UpdateButtonStates();
    return closed;
}

void PatchOne(const MinecraftInstall& install) {
    if (install.status == PatchStatus::AlreadyPatched) {
        SetText(g_message, InstallMessage(install));
        return;
    }

    if (install.status == PatchStatus::StoreProtected) {
        SetText(g_message,
            T(L"Microsoft Store version detected.\r\n\r\n"
              L"This version is protected by Windows AppX and cannot be safely modified directly.\r\n"
              L"Please use a sideloaded version or one installed by Minecraft Version Launcher.",
              L"检测到 Microsoft Store 版本。\r\n\r\n"
              L"此版本受到 Windows AppX 保护，无法安全地直接修改。\r\n"
              L"请使用侧载版本，或由 Minecraft Version Launcher 安装的版本。"));
        return;
    }

    if (install.status != PatchStatus::NeedsPatch) {
        SetText(g_message, InstallMessage(install));
        return;
    }

    if (!EnsureMinecraftClosed()) {
        return;
    }

    g_isBusy = true;
    SetText(g_stateLabel, T(L"Applying the KeyPatcher fix...", L"正在应用 KeyPatcher 修补..."));
    SetText(g_message, T(L"Applying the KeyPatcher fix...", L"正在应用 KeyPatcher 修补..."));
    UpdateButtonStates();
    PatchResult result = PatchFile(install.path);
    ReplaceInstall(result.install);
    RefreshList();
    SelectBestInstall();
    SetText(g_message, result.success ? T(L"Patch complete\r\n\r\n", L"修补完成\r\n\r\n") + result.message : result.message);
    g_isBusy = false;
    UpdateButtonStates();
}

void PatchSelected() {
    MinecraftInstall* selected = SelectedInstall();
    if (selected == nullptr) {
        MessageBoxW(g_mainWindow, T(L"Choose Minecraft.Windows.exe first.", L"请先选择 Minecraft.Windows.exe。").c_str(), AppTitle, MB_OK | MB_ICONINFORMATION);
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
        MessageBoxW(g_mainWindow, T(L"No Minecraft installation needs patching.", L"没有需要修补的 Minecraft 安装版本。").c_str(), AppTitle, MB_OK | MB_ICONINFORMATION);
        return;
    }

    if (!EnsureMinecraftClosed()) {
        return;
    }

    g_isBusy = true;
    SetText(g_stateLabel, T(L"Patching all needed installations...", L"正在修补所有需要修补的版本..."));
    SetText(g_message, T(L"Patching all needed installations...", L"正在修补所有需要修补的版本..."));
    UpdateButtonStates();

    std::wstring results;
    for (const MinecraftInstall& target : targets) {
        PatchResult result = PatchFile(target.path);
        ReplaceInstall(result.install);
        results += DisplayName(result.install) + L": " + (result.success ? T(L"patched", L"已修补") : result.message) + L"\r\n";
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
    std::wstring title = T(L"Choose Minecraft.Windows.exe", L"选择 Minecraft.Windows.exe");
    dialog.lpstrTitle = title.c_str();

    if (!GetOpenFileNameW(&dialog)) {
        return;
    }

    MinecraftInstall install = Analyze(fileName);
    if (install.status == PatchStatus::NotNeeded) {
        MessageBoxW(g_mainWindow, InstallMessage(install).c_str(), AppTitle, MB_OK | MB_ICONINFORMATION);
        return;
    }

    ReplaceInstall(install);
    RefreshList();
    SelectBestInstall();
    UpdateSelectedSummary();
}

void OpenInstalledMCLauncher() {
    if (!IsValidMCLauncherFolder(g_launcherInstallDir)) {
        SetText(g_versionsInfo, T(L"MCLauncher is not installed or the selected folder is incomplete.",
                                  L"尚未安装 MCLauncher，或选择的文件夹不完整。"));
        return;
    }

    HINSTANCE result = ShellExecuteW(g_mainWindow, L"open", LauncherExePath().c_str(), nullptr, g_launcherInstallDir.c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        SetText(g_versionsInfo, T(L"Failed to open MCLauncher. Check whether the selected folder is still complete.",
                                  L"无法打开 MCLauncher。请检查选择的文件夹是否仍然完整。"));
    }
}

void StartLauncherInstall() {
    if (g_isLauncherInstalling) {
        return;
    }

    std::wstring selectedFolder = PromptInstallPath(g_launcherInstallDir.empty() ? GetDefaultLauncherDir() : g_launcherInstallDir);
    if (selectedFolder.empty()) {
        return;
    }

    g_launcherInstallDir = selectedFolder;

    bool validLauncher = IsValidMCLauncherFolder(g_launcherInstallDir);
    if (validLauncher) {
        int result = MessageBoxW(g_mainWindow,
            T(L"MCLauncher already exists in the selected folder.\r\n\r\n"
              L"Do you want to reinstall or update it to the latest version?\r\n\r\n"
              L"Warning: reinstalling or updating may overwrite MCLauncher files and could cause data loss if you store custom files in this folder.",
              L"选择的文件夹已经有 MCLauncher。\r\n\r\n"
              L"是否要重新安装或更新到最新版本？\r\n\r\n"
              L"警告：重新安装或更新可能会覆盖 MCLauncher 文件；如果你在此文件夹存放自定义文件，可能造成数据损失。").c_str(),
            AppTitle,
            MB_YESNO | MB_ICONWARNING);
        if (result != IDYES) {
            SetText(g_versionsInfo,
                T(L"Existing MCLauncher folder selected.\r\n\r\n"
                  L"Click Open MCLauncher to install the Minecraft version you need, or click Install MCLauncher again to reinstall/update.",
                  L"已选择现有 MCLauncher 文件夹。\r\n\r\n"
                  L"点击打开 MCLauncher 来安装需要的 Minecraft 版本，或再次点击安装 MCLauncher 重新安装/更新。"));
            SendMessageW(g_launcherProgress, PBM_SETPOS, 100, 0);
            UpdateButtonStates();
            return;
        }
    }

    if (DirectoryExists(g_launcherInstallDir) && !IsDirectoryEmpty(g_launcherInstallDir)) {
        MessageBoxW(g_mainWindow,
            T(L"The selected folder is not empty and does not look like a complete MCLauncher folder.\r\n\r\n"
              L"Choose an empty folder, or choose an existing folder that already contains a complete MCLauncher install.",
              L"选择的文件夹不是空的，而且看起来不是完整的 MCLauncher 文件夹。\r\n\r\n"
              L"请选择空文件夹，或选择已包含完整 MCLauncher 的文件夹。").c_str(),
            AppTitle,
            MB_OK | MB_ICONWARNING);
        return;
    }

    g_isLauncherInstalling = true;
    SendMessageW(g_launcherProgress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    SendMessageW(g_launcherProgress, PBM_SETPOS, 0, 0);
    SetText(g_versionsInfo, T(L"Preparing MCLauncher installation...", L"正在准备 MCLauncher 安装..."));
    UpdateButtonStates();

    if (g_launcherThread.joinable()) {
        g_launcherThread.join();
    }
    g_launcherThread = std::thread(InstallLauncherWorker);
}

void UpdateLauncherUi() {
    if (IsValidMCLauncherFolder(g_launcherInstallDir)) {
        std::wstring message = T(L"MCLauncher is ready in the selected folder.\r\n\r\n",
                                 L"MCLauncher 已在选择的文件夹准备完成。\r\n\r\n")
            + T(L"Folder: ", L"文件夹：") + g_launcherInstallDir + L"\r\n\r\n"
            + T(L"Source: ", L"来源：") + L"MCMrARM/mc-w10-version-launcher\r\n"
            + T(L"License: ", L"授权：") + L"GPL-3.0\r\n"
            + L"GitHub: https://github.com/MCMrARM/mc-w10-version-launcher\r\n\r\n"
            + T(L"Click Open MCLauncher, install the Minecraft version you need, then return to EasyKeyPatcher and click Scan.\r\n\r\n"
                L"Click Install MCLauncher if you want to reinstall or update this folder. Reinstalling/updating may overwrite MCLauncher files.",
                L"点击打开 MCLauncher 安装你需要的 Minecraft 版本，完成后回到 EasyKeyPatcher 并点击扫描。\r\n\r\n"
                L"如果你想重新安装或更新这个文件夹，请再次点击安装 MCLauncher。重新安装或更新可能会覆盖 MCLauncher 文件。");
        SetText(g_versionsInfo, message);
        SendMessageW(g_launcherProgress, PBM_SETPOS, 100, 0);
    } else {
        SetText(g_versionsInfo,
            T(L"MCLauncher is required to download or install older Minecraft for Windows versions.\r\n\r\n"
              L"Source: MCMrARM/mc-w10-version-launcher\r\n"
              L"License: GPL-3.0\r\n"
              L"GitHub: https://github.com/MCMrARM/mc-w10-version-launcher\r\n\r\n"
              L"Click Install MCLauncher to choose an install folder. The default folder is:\r\n"
              L"%LOCALAPPDATA%\\EasyKeyPatcher\\MCLauncher\r\n\r\n"
              L"If the chosen folder already contains MCLauncher, EasyKeyPatcher will ask whether you want to reinstall or update it.",
              L"下载或安装旧版 Minecraft for Windows 需要使用 MCLauncher。\r\n\r\n"
              L"来源：MCMrARM/mc-w10-version-launcher\r\n"
              L"授权：GPL-3.0\r\n"
              L"GitHub：https://github.com/MCMrARM/mc-w10-version-launcher\r\n\r\n"
              L"点击安装 MCLauncher 可选择安装文件夹。默认文件夹是：\r\n"
              L"%LOCALAPPDATA%\\EasyKeyPatcher\\MCLauncher\r\n\r\n"
              L"如果选择的文件夹已经有 MCLauncher，EasyKeyPatcher 会询问是否要重新安装或更新。"));
        SendMessageW(g_launcherProgress, PBM_SETPOS, 0, 0);
    }
    UpdateButtonStates();
}

void ShowControl(HWND control, bool show) {
    if (control != nullptr) {
        ShowWindow(control, show ? SW_SHOW : SW_HIDE);
    }
}

void UpdateVisiblePage() {
    bool key = g_currentPage == AppPage::KeyPatcher;
    ShowControl(g_appTitleLabel, key);
    ShowControl(g_detectedTitleLabel, key);
    ShowControl(g_detectedLabel, key);
    ShowControl(g_statusTitleLabel, key);
    ShowControl(g_stateLabel, key);
    ShowControl(g_scanLabel, key && g_isScanning);
    ShowControl(g_progress, key && g_isScanning);
    ShowControl(g_list, key);
    ShowControl(g_message, key);
    ShowControl(g_scanButton, key);
    ShowControl(g_pauseButton, key);
    ShowControl(g_stopButton, key);
    ShowControl(g_chooseButton, key);
    ShowControl(g_patchButton, key);
    ShowControl(g_patchAllButton, key);

    bool versions = !key;
    ShowControl(g_versionsTitleLabel, versions);
    ShowControl(g_versionsInfo, versions);
    ShowControl(g_launcherProgress, versions);
    ShowControl(g_installLauncherButton, versions);
    ShowControl(g_openInstalledLauncherButton, versions);
    if (versions && !g_isLauncherInstalling) {
        UpdateLauncherUi();
        return;
    }

    if (key) {
        if (g_isScanning) {
            UpdateScanStatusText();
        } else {
            UpdateSelectedSummary();
        }
        return;
    }

    UpdateButtonStates();
}

void ResizeControls(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    int margin = 18;
    int contentWidth = width - margin * 2;
    int y = margin + 34;

    MoveWindow(g_tab, margin, margin, contentWidth - 86, 28, TRUE);
    MoveWindow(g_languageButton, width - margin - 76, margin, 76, 28, TRUE);
    MoveWindow(g_appTitleLabel, margin, y, 300, 24, TRUE);
    MoveWindow(g_detectedTitleLabel, margin, y + 32, 80, 22, TRUE);
    MoveWindow(g_detectedLabel, margin + 86, y + 32, contentWidth - 86, 22, TRUE);
    MoveWindow(g_statusTitleLabel, margin, y + 58, 80, 22, TRUE);
    MoveWindow(g_stateLabel, margin + 86, y + 58, contentWidth - 86, 22, TRUE);
    MoveWindow(g_scanLabel, margin, y + 84, 80, 22, TRUE);
    MoveWindow(g_progress, margin + 86, y + 84, contentWidth - 86, 18, TRUE);
    int listHeight = height - 326;
    if (listHeight < 120) {
        listHeight = 120;
    }
    MoveWindow(g_list, margin, y + 112, contentWidth, listHeight, TRUE);
    if (g_list != nullptr) {
        int versionColumnWidth = 122;
        int statusColumnWidth = 178;
        int pathColumnWidth = contentWidth - versionColumnWidth - statusColumnWidth - 8;
        if (pathColumnWidth < 260) {
            pathColumnWidth = 260;
        }

        ListView_SetColumnWidth(g_list, 0, versionColumnWidth);
        ListView_SetColumnWidth(g_list, 1, statusColumnWidth);
        ListView_SetColumnWidth(g_list, 2, pathColumnWidth);
    }
    int keyActionsY = height - 156;
    MoveWindow(g_scanButton, margin, keyActionsY, 76, 28, TRUE);
    MoveWindow(g_pauseButton, margin + 84, keyActionsY, 76, 28, TRUE);
    MoveWindow(g_stopButton, margin + 168, keyActionsY, 76, 28, TRUE);
    MoveWindow(g_chooseButton, margin + 252, keyActionsY, 94, 28, TRUE);
    MoveWindow(g_patchButton, margin + 354, keyActionsY, 76, 28, TRUE);
    MoveWindow(g_patchAllButton, margin + 438, keyActionsY, 126, 28, TRUE);
    MoveWindow(g_message, margin, height - 118, contentWidth, 82, TRUE);

    int versionsButtonY = height - 82;
    int versionsProgressY = versionsButtonY - 32;
    int versionsInfoY = y + 42;
    int versionsInfoHeight = versionsProgressY - versionsInfoY - 14;
    if (versionsInfoHeight < 120) {
        versionsInfoHeight = 120;
    }

    MoveWindow(g_versionsTitleLabel, margin, y, 360, 24, TRUE);
    MoveWindow(g_versionsInfo, margin, versionsInfoY, contentWidth, versionsInfoHeight, TRUE);
    MoveWindow(g_launcherProgress, margin, versionsProgressY, contentWidth, 18, TRUE);
    MoveWindow(g_installLauncherButton, margin, versionsButtonY, 132, 28, TRUE);
    MoveWindow(g_openInstalledLauncherButton, margin + 140, versionsButtonY, 132, 28, TRUE);
    MoveWindow(g_creditLabel, width - 250, height - 26, 230, 20, TRUE);
    UpdateVisiblePage();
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

HWND CreateTextBlock(HWND parent, const wchar_t* text, int x, int y, int w, int h) {
    HWND control = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, x, y, w, h, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    return control;
}

void InitializeUi(HWND hwnd) {
    g_font = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_smallFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    g_launcherInstallDir = GetDefaultLauncherDir();

    g_tab = CreateWindowExW(0, WC_TABCONTROLW, nullptr, WS_CHILD | WS_VISIBLE | WS_TABSTOP, 18, 18, 780, 28, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdList + 20)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_tab, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    g_languageButton = CreateButton(hwnd, L"中文", IdToggleLanguage);
    TCITEMW tabItem{};
    tabItem.mask = TCIF_TEXT;
    tabItem.pszText = const_cast<wchar_t*>(L"KeyPatcher");
    TabCtrl_InsertItem(g_tab, 0, &tabItem);
    tabItem.pszText = const_cast<wchar_t*>(L"Versions");
    TabCtrl_InsertItem(g_tab, 1, &tabItem);

    g_appTitleLabel = CreateLabel(hwnd, L"EasyKeyPatcher", 18, 52, 300, 24);
    g_detectedTitleLabel = CreateLabel(hwnd, L"Detected:", 18, 84, 80, 22);
    g_detectedLabel = CreateLabel(hwnd, L"Not scanned", 104, 50, 600, 22);
    g_statusTitleLabel = CreateLabel(hwnd, L"Status:", 18, 110, 80, 22);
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
    column.cx = 122;
    column.pszText = const_cast<wchar_t*>(L"Version");
    ListView_InsertColumn(g_list, 0, &column);
    column.cx = 178;
    column.pszText = const_cast<wchar_t*>(L"Status");
    ListView_InsertColumn(g_list, 1, &column);
    column.cx = 480;
    column.pszText = const_cast<wchar_t*>(L"Path");
    ListView_InsertColumn(g_list, 2, &column);

    g_scanButton = CreateButton(hwnd, L"Scan", IdScan);
    g_pauseButton = CreateButton(hwnd, L"Pause", IdPause);
    g_stopButton = CreateButton(hwnd, L"Stop", IdStop);
    g_chooseButton = CreateButton(hwnd, L"Choose file", IdChoose);
    g_patchButton = CreateButton(hwnd, L"Patch", IdPatch);
    g_patchAllButton = CreateButton(hwnd, L"Patch all needed", IdPatchAll);

    g_message = CreateTextBlock(hwnd, L"Click Scan to search for Minecraft.Windows.exe, or choose the file manually.", 18, 400, 780, 82);

    g_versionsTitleLabel = CreateLabel(hwnd, L"Versions", 18, 52, 300, 24);
    g_versionsInfo = CreateTextBlock(hwnd, L"", 18, 128, 780, 220);
    g_launcherProgress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr, WS_CHILD, 18, 360, 780, 18, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_launcherProgress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    g_installLauncherButton = CreateButton(hwnd, L"Install MCLauncher", IdInstallLauncher);
    g_openInstalledLauncherButton = CreateButton(hwnd, L"Open MCLauncher", IdOpenInstalledLauncher);

    g_creditLabel = CreateLabel(hwnd, L"Made with love by AshhTW \u2665", 0, 0, 230, 20);
    SendMessageW(g_creditLabel, WM_SETFONT, reinterpret_cast<WPARAM>(g_smallFont), TRUE);

    ApplyLanguage();
    UpdateLauncherUi();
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
                case IdInstallLauncher: StartLauncherInstall(); return 0;
                case IdOpenInstalledLauncher: OpenInstalledMCLauncher(); return 0;
                case IdToggleLanguage: ToggleLanguage(); return 0;
            }
            return 0;

        case WM_NOTIFY:
            if (reinterpret_cast<NMHDR*>(lParam)->hwndFrom == g_tab &&
                reinterpret_cast<NMHDR*>(lParam)->code == TCN_SELCHANGE) {
                int selectedTab = TabCtrl_GetCurSel(g_tab);
                g_currentPage = selectedTab == 1 ? AppPage::Versions : AppPage::KeyPatcher;
                ResizeControls(hwnd);
                return 0;
            }
            if (reinterpret_cast<NMHDR*>(lParam)->hwndFrom == g_list &&
                reinterpret_cast<NMHDR*>(lParam)->code == LVN_ITEMCHANGED &&
                !g_isRefreshingList) {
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

        case WM_LAUNCHER_PROGRESS: {
            std::wstring* messageText = reinterpret_cast<std::wstring*>(lParam);
            SendMessageW(g_launcherProgress, PBM_SETPOS, wParam, 0);
            SetText(g_versionsInfo, *messageText);
            delete messageText;
            return 0;
        }

        case WM_LAUNCHER_DONE: {
            std::wstring* messageText = reinterpret_cast<std::wstring*>(lParam);
            g_isLauncherInstalling = false;
            if (g_launcherThread.joinable()) {
                g_launcherThread.join();
            }
            SendMessageW(g_launcherProgress, PBM_SETPOS, wParam != 0 ? 100 : 0, 0);
            SetText(g_versionsInfo, *messageText);
            delete messageText;
            UpdateButtonStates();
            return 0;
        }

        case WM_DESTROY:
            g_cancelScan = true;
            g_pauseScan = false;
            if (g_scanThread.joinable()) {
                g_scanThread.join();
            }
            if (g_launcherThread.joinable()) {
                g_launcherThread.join();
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
    controls.dwICC = ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_TAB_CLASSES;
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


