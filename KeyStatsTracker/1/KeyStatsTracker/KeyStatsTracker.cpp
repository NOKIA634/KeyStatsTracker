// KeyStatsTracker.cpp
// C++17, Windows API

#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#include <commdlg.h>
#include <shlobj.h>
#include <unordered_map>
#include <string>
#include <chrono>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <ctime>
#include <filesystem>
#include <vector>
#include <iostream>

namespace fs = std::filesystem;

void EnsureFoldersAndFiles()
{
    try {
        // === 1. Создание основных папок ===
        fs::create_directories("stats_apps");
        fs::create_directories("Archive");

        // === 2. Проверка и создание config.json ===
        const std::string configPath = "config.json";
        if (!fs::exists(configPath)) {
            std::ofstream config(configPath);
            config << R"({
    "update_interval": 5,
    "language": "ru",
    "theme": "dark"
})";
            config.close();
            std::cout << "Создан config.json (по умолчанию)" << std::endl;
        }

        // === 3. Проверка и создание data.json ===
        const std::string dataPath = "data.json";
        if (!fs::exists(dataPath)) {
            std::ofstream data(dataPath);
            data << R"({
    "apps": []
})";
            data.close();
            std::cout << "Создан data.json (пустой)" << std::endl;
        }

        // === 4. Создание README.txt с инструкцией (по желанию) ===
        const std::string readmePath = "README.txt";
        if (!fs::exists(readmePath)) {
            std::ofstream readme(readmePath);
            readme << "KeyStatsTracker\n"
                << "====================\n"
                << "Эта программа автоматически создала нужные папки и файлы:\n"
                << " - stats_apps — данные по приложениям\n"
                << " - Archive — архив статистики\n"
                << " - config.json — настройки\n"
                << " - data.json — сохранённые данные\n";
            readme.close();
        }

    }
    catch (const std::exception& e) {
        std::cerr << "Ошибка при создании папок/файлов: " << e.what() << std::endl;
    }
}
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "comdlg32.lib")

// -------------------- Структуры --------------------
struct KeyInfo {
    RECT rect;
    std::wstring label;
    int count;
    bool pressed;
    std::chrono::steady_clock::time_point lastPressTime;
};

std::unordered_map<int, KeyInfo> keys;
HHOOK hHook = NULL;
HINSTANCE hInst = NULL;
CRITICAL_SECTION g_cs;
int totalCount = 0;

LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
void InitKeyboardLayout(RECT clientRect);
void DrawKeyboard(HDC hdc);

// Таймеры
const UINT_PTR TIMER_RENDER = 1;
const UINT_PTR TIMER_SAVE = 2;
const UINT_PTR TIMER_DAILY = 3;

// Tray
const UINT WM_TRAY = WM_APP + 1;
NOTIFYICONDATAW nid = {};

// Пути
std::wstring g_appDir;
std::wstring g_statsFilename;         // data.json (текущие)
std::wstring g_configFilename;        // config.json (параметры)
std::wstring g_archiveRootDir;        // Archive
std::wstring g_statsAppsDir;          // stats_apps
std::wstring g_lastSavedDate;
int g_lastSavedMonth = -1;
int g_lastSavedYear = -1;

// Меню команды
enum {
    IDM_SETTINGS = 2001,
    IDM_STATS_NOW,
    IDM_STATS_MONTH,
    IDM_STATS_YEAR,
    IDM_STATS_ALL,
    IDM_STATS_APPS,
    IDM_OPEN_ARCHIVE
};

// Настройки
bool g_enableAppTracking = true;
bool g_showOnlyAddedApps = false;
bool g_trackAllApps = false;
bool g_autoStartEnabled = false;


std::vector<std::wstring> g_userAddedProcs;


enum ViewMode { VM_NOW = 0, VM_MONTH = 1, VM_YEAR = 2, VM_ALL = 3, VM_APP = 4 };
ViewMode g_viewMode = VM_NOW;
std::wstring g_currentAppForView = L"";

std::unordered_map<int, int> monthlyCounts;
std::unordered_map<int, int> yearlyCounts;

std::unordered_map<std::wstring, std::unordered_map<int, int>> appStats;

std::vector<std::wstring> kWatchedProcs = {
    L"cs2.exe", L"csgo.exe", L"valorant.exe", L"dota2.exe", L"gta5.exe",
    L"counterstrike.exe", L"steam.exe",
    L"chrome.exe", L"firefox.exe", L"msedge.exe", L"opera.exe", L"brave.exe"
};

RECT g_returnBtnRect = { 10, 10, 120, 38 };
RECT g_appPrevRect = { 135, 10, 170, 38 };
RECT g_appNextRect = { 175, 10, 210, 38 };
RECT g_titleRect = { 220, 10, 1000, 38 };

// ---------- Utilities ----------
std::string WToU8(const std::wstring& w) {
    if (w.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string s(sz, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), sz, NULL, NULL);
    return s;
}

std::wstring U8ToW(const std::string& s) {
    if (s.empty()) return {};
    int sz = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0);
    std::wstring w(sz, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), sz);
    return w;
}

std::wstring NowDateStr() {
    auto t = std::time(nullptr);
    std::tm tm;
    localtime_s(&tm, &t);
    wchar_t buf[32];
    std::wcsftime(buf, sizeof(buf) / sizeof(wchar_t), L"%Y-%m-%d", &tm);
    return std::wstring(buf);
}

void NowYMD(int& year, int& month, int& day) {
    auto t = std::time(nullptr);
    std::tm tm;
    localtime_s(&tm, &t);
    year = tm.tm_year + 1900;
    month = tm.tm_mon + 1;
    day = tm.tm_mday;
}

std::wstring GetExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    std::filesystem::path p(path);
    return p.parent_path().wstring();
}

std::wstring FormatTwo(int v) {
    wchar_t buf[8];
    swprintf_s(buf, L"%02d", v);
    return std::wstring(buf);
}

// JSON helper (simple)
std::string EscapeJsonString(const std::string& s) {
    std::ostringstream o;
    for (unsigned char c : s) {
        switch (c) {
        case '"': o << "\\\""; break;
        case '\\': o << "\\\\"; break;
        case '\b': o << "\\b"; break;
        case '\f': o << "\\f"; break;
        case '\n': o << "\\n"; break;
        case '\r': o << "\\r"; break;
        case '\t': o << "\\t"; break;
        default:
            if (c < 0x20) {
                o << "\\u" << std::hex << std::setw(4) << std::setfill('0') << (int)c;
            }
            else {
                o << c;
            }
        }
    }
    return o.str();
}

// ---------- Registry helpers (autostart) ----------
bool EnableAutoStartRegistry(bool enable) {
    HKEY hKey = NULL;
    LONG r = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_WRITE, &hKey);
    if (r != ERROR_SUCCESS) return false;
    std::wstring name = L"KeyStatsTracker";
    if (enable) {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(NULL, path, MAX_PATH);
        r = RegSetValueExW(hKey, name.c_str(), 0, REG_SZ, (const BYTE*)path, (DWORD)((wcslen(path) + 1) * sizeof(wchar_t)));
        RegCloseKey(hKey);
        return (r == ERROR_SUCCESS);
    }
    else {
        r = RegDeleteValueW(hKey, name.c_str());
        RegCloseKey(hKey);
        return (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
    }
}

bool IsAutoStartEnabledRegistry() {
    HKEY hKey = NULL;
    LONG r = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_READ, &hKey);
    if (r != ERROR_SUCCESS) return false;
    wchar_t buf[MAX_PATH];
    DWORD sz = sizeof(buf);
    LONG rr = RegQueryValueExW(hKey, L"KeyStatsTracker", NULL, NULL, (LPBYTE)buf, &sz);
    RegCloseKey(hKey);
    return (rr == ERROR_SUCCESS);
}

// ---------- Config ----------
void SaveConfig() {
    EnterCriticalSection(&g_cs);
    std::ofstream ofs(WToU8(g_configFilename), std::ios::binary);
    if (!ofs.is_open()) { LeaveCriticalSection(&g_cs); return; }

    ofs << "{\n";
    ofs << "  \"enableAppTracking\": " << (g_enableAppTracking ? "true" : "false") << ",\n";
    ofs << "  \"trackAllApps\": " << (g_trackAllApps ? "true" : "false") << ",\n";
    ofs << "  \"showOnlyAddedApps\": " << (g_showOnlyAddedApps ? "true" : "false") << ",\n";
    ofs << "  \"autoStart\": " << (g_autoStartEnabled ? "true" : "false") << ",\n";
    ofs << "  \"lastViewMode\": " << (int)g_viewMode << ",\n";
    ofs << "  \"lastApp\": \"" << EscapeJsonString(WToU8(g_currentAppForView)) << "\",\n";
    ofs << "  \"userApps\": [";
    for (size_t i = 0; i < g_userAddedProcs.size(); ++i) {
        if (i) ofs << ",";
        ofs << "\"" << EscapeJsonString(WToU8(g_userAddedProcs[i])) << "\"";
    }
    ofs << "]\n";
    ofs << "}\n";
    ofs.close();
    LeaveCriticalSection(&g_cs);
}

void LoadConfig() {
    EnterCriticalSection(&g_cs);
    std::ifstream ifs(WToU8(g_configFilename), std::ios::binary);
    if (!ifs.is_open()) {
        g_autoStartEnabled = IsAutoStartEnabledRegistry();
        LeaveCriticalSection(&g_cs);
        return;
    }
    std::stringstream ss;
    ss << ifs.rdbuf();
    std::string content = ss.str();
    ifs.close();

    if (content.find("\"enableAppTracking\":") != std::string::npos) {
        size_t pos = content.find("\"enableAppTracking\":");
        size_t colon = content.find(":", pos);
        if (colon != std::string::npos) {
            size_t valStart = content.find_first_not_of(" \t\n\r", colon + 1);
            if (valStart != std::string::npos) {
                if (content.compare(valStart, 4, "true") == 0) g_enableAppTracking = true;
                else g_enableAppTracking = false;
            }
        }
    }

    if (content.find("\"trackAllApps\":") != std::string::npos) {
        size_t pos = content.find("\"trackAllApps\":");
        size_t colon = content.find(":", pos);
        if (colon != std::string::npos) {
            size_t valStart = content.find_first_not_of(" \t\n\r", colon + 1);
            if (valStart != std::string::npos) {
                if (content.compare(valStart, 4, "true") == 0) g_trackAllApps = true;
                else g_trackAllApps = false;
            }
        }
    }

    if (content.find("\"showOnlyAddedApps\":") != std::string::npos) {
        size_t pos = content.find("\"showOnlyAddedApps\":");
        size_t colon = content.find(":", pos);
        if (colon != std::string::npos) {
            size_t valStart = content.find_first_not_of(" \t\n\r", colon + 1);
            if (valStart != std::string::npos) {
                if (content.compare(valStart, 4, "true") == 0) g_showOnlyAddedApps = true;
                else g_showOnlyAddedApps = false;
            }
        }
    }

    if (content.find("\"autoStart\":") != std::string::npos) {
        size_t pos = content.find("\"autoStart\":");
        size_t colon = content.find(":", pos);
        if (colon != std::string::npos) {
            size_t valStart = content.find_first_not_of(" \t\n\r", colon + 1);
            if (valStart != std::string::npos) {
                if (content.compare(valStart, 4, "true") == 0) g_autoStartEnabled = true;
                else g_autoStartEnabled = false;
            }
        }
    }
    else {
        g_autoStartEnabled = IsAutoStartEnabledRegistry();
    }

    if (content.find("\"lastViewMode\":") != std::string::npos) {
        size_t pos = content.find("\"lastViewMode\":");
        size_t colon = content.find(":", pos);
        if (colon != std::string::npos) {
            size_t valStart = content.find_first_not_of(" \t\n\r", colon + 1);
            if (valStart != std::string::npos) {
                int v = 0;
                try { v = std::stoi(content.substr(valStart, 2)); }
                catch (...) { v = 0; }
                if (v >= 0 && v <= 4) g_viewMode = (ViewMode)v;
            }
        }
    }

    if (content.find("\"lastApp\":") != std::string::npos) {
        size_t pos = content.find("\"lastApp\":");
        size_t q1 = content.find('"', pos + 10);
        if (q1 != std::string::npos) {
            size_t q2 = content.find('"', q1 + 1);
            if (q2 != std::string::npos) {
                std::string appUtf = content.substr(q1 + 1, q2 - q1 - 1);
                g_currentAppForView = U8ToW(appUtf);
            }
        }
    }

    // userApps array (very simple parse)
    g_userAddedProcs.clear();
    size_t arrPos = content.find("\"userApps\":");
    if (arrPos != std::string::npos) {
        size_t lb = content.find('[', arrPos);
        size_t rb = content.find(']', lb == std::string::npos ? arrPos : lb);
        if (lb != std::string::npos && rb != std::string::npos && rb > lb) {
            std::string arr = content.substr(lb + 1, rb - lb - 1);
            size_t p = 0;
            while (p < arr.size()) {
                p = arr.find('"', p);
                if (p == std::string::npos) break;
                size_t q = arr.find('"', p + 1);
                if (q == std::string::npos) break;
                std::string s = arr.substr(p + 1, q - p - 1);
                g_userAddedProcs.push_back(U8ToW(s));
                p = q + 1;
            }
        }
    }

    LeaveCriticalSection(&g_cs);
}

// ---------- Сохранение ----------
// Сохранение текущих счетчиков (data.json)
void SaveStatsToFile() {
    EnterCriticalSection(&g_cs);
    std::ofstream ofs(WToU8(g_statsFilename), std::ios::binary);
    if (!ofs.is_open()) { LeaveCriticalSection(&g_cs); return; }
    ofs << "{\n";
    bool first = true;
    for (const auto& kv : keys) {
        const KeyInfo& ki = kv.second;
        std::string label = WToU8(ki.label.empty() ? std::to_wstring(kv.first) : ki.label);
        if (!first) ofs << ",\n";
        first = false;
        ofs << "  \"" << EscapeJsonString(label) << "\": " << ki.count;
    }
    ofs << ",\n  \"Total\":" << totalCount << "\n";
    ofs << "}\n";
    ofs.close();
    LeaveCriticalSection(&g_cs);
}

// Загрузка текущего файла (data.json)
void LoadStatsFromFile() {
    EnterCriticalSection(&g_cs);
    std::ifstream ifs(WToU8(g_statsFilename), std::ios::binary);
    if (!ifs.is_open()) { LeaveCriticalSection(&g_cs); return; }

    std::stringstream ss;
    ss << ifs.rdbuf();
    std::string content = ss.str();
    ifs.close();

    size_t pos = 0;
    while (pos < content.size()) {
        pos = content.find('"', pos);
        if (pos == std::string::npos) break;
        size_t endq = content.find('"', pos + 1);
        if (endq == std::string::npos) break;
        std::string label = content.substr(pos + 1, endq - pos - 1);

        pos = endq + 1;
        pos = content.find(':', pos);
        if (pos == std::string::npos) break;
        pos++;
        while (pos < content.size() && isspace((unsigned char)content[pos])) pos++;
        size_t numEnd = pos;
        while (numEnd < content.size() && (content[numEnd] == '-' || isdigit((unsigned char)content[numEnd]))) numEnd++;
        std::string numStr = content.substr(pos, numEnd - pos);
        int val = 0;
        try { val = std::stoi(numStr); }
        catch (...) { val = 0; }
        std::wstring wlabel = U8ToW(label);
        for (auto& kv : keys) {
            if (kv.second.label == wlabel) {
                kv.second.count = val;
                break;
            }
        }
        pos = numEnd;
    }

    size_t totalPos = content.find("\"Total\":");
    if (totalPos != std::string::npos) {
        size_t colon = content.find(":", totalPos);
        if (colon != std::string::npos) {
            size_t numEnd = colon + 1;
            while (numEnd < content.size() && (isdigit((unsigned char)content[numEnd]) || content[numEnd] == '-')) numEnd++;
            std::string numStr = content.substr(colon + 1, numEnd - colon - 1);
            try { totalCount = std::stoi(numStr); }
            catch (...) { totalCount = 0; }
        }
    }

    LeaveCriticalSection(&g_cs);
}

// ---------- Архивация ----------
void EnsureDir(const std::wstring& p) {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
}

void AppendLineToFile(const std::wstring& filename, const std::string& line) {
    std::ofstream ofs(WToU8(filename), std::ios::app | std::ios::binary);
    if (!ofs.is_open()) return;

    ofs << line << "\n";
    ofs.close();
}

void SaveAppStatsToFile(const std::wstring& procName) {
    EnterCriticalSection(&g_cs);
    auto it = appStats.find(procName);
    if (it == appStats.end()) { LeaveCriticalSection(&g_cs); return; }
    std::wstring safeName = procName;
    for (auto& c : safeName) if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'\"'
        || c == L'<' || c == L'>' || c == L'|') c = L'_';

    EnsureDir(g_statsAppsDir);
    std::wstring fname = g_statsAppsDir + L"\\" + safeName + L".json";
    std::ofstream ofs(WToU8(fname), std::ios::binary);
    if (!ofs.is_open()) { LeaveCriticalSection(&g_cs); return; }
    ofs << "{\n";
    bool first = true;
    for (auto& kv : it->second) {
        if (!first) ofs << ",\n";
        first = false;
        ofs << "  \"" << kv.first << "\":" << kv.second;
    }
    ofs << "\n}\n";
    ofs.close();
    LeaveCriticalSection(&g_cs);
}

void RecordAppKeyPress(const std::wstring& procName, int vk) {
    if (!g_enableAppTracking) return;

    std::wstring low = procName;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);

    bool isInUserList = false;
    for (auto& u : g_userAddedProcs) { std::wstring lu = u; std::transform(lu.begin(), lu.end(), lu.begin(), ::towlower); if (low == lu) { isInUserList = true; break; } }

    bool isInWatched = false;
    for (auto& p : kWatchedProcs) { std::wstring pl = p; std::transform(pl.begin(), pl.end(), pl.begin(), ::towlower); if (low == pl) { isInWatched = true; break; } }

    bool shouldRecord = false;
    if (g_trackAllApps) shouldRecord = true;
    else if (g_showOnlyAddedApps) shouldRecord = isInUserList;
    else shouldRecord = isInUserList || isInWatched;

    if (!shouldRecord) return;

    EnterCriticalSection(&g_cs);
    auto& mapRef = appStats[procName];
    mapRef[vk]++;
    LeaveCriticalSection(&g_cs);
    SaveAppStatsToFile(procName);
}

// Ежедневная архивация + обнуление текущих счётчиков
void ArchiveAndResetCounts() {
    EnterCriticalSection(&g_cs);

    int year, month, day;
    NowYMD(year, month, day);
    std::wstring yearStr = std::to_wstring(year);
    std::wstring monthStr = FormatTwo(month);

    std::wstring dayDir = g_archiveRootDir + L"\\" + yearStr + L"\\" + monthStr;
    EnsureDir(dayDir);

    std::ostringstream oss;
    oss << "{";
    std::string date = WToU8(NowDateStr());
    oss << "\"date\":\"" << date << "\",";
    oss << "\"counts\":{";

    bool first = true;
    for (auto& kv : keys) {
        std::string label = kv.second.label.empty() ? std::to_string(kv.first) : WToU8(kv.second.label);
        if (!first) oss << ",";
        first = false;
        oss << "\"" << EscapeJsonString(label) << "\":" << kv.second.count;
    }
    int tot = 0;
    for (const auto& kv : keys) tot += kv.second.count;
    oss << "}, \"total\":" << tot << "}";
    std::string line = oss.str();

    std::wstring dailyFile = dayDir + L"\\daily.jsonl";
    AppendLineToFile(dailyFile, line);

    for (auto& kv : keys) {
        monthlyCounts[kv.first] += kv.second.count;
        yearlyCounts[kv.first] += kv.second.count;
    }

    {
        std::wstring monthSummary = dayDir + L"\\month_summary.json";
        std::ofstream ofs(WToU8(monthSummary), std::ios::binary);
        if (ofs.is_open()) {
            ofs << "{\n";
            bool f = true;
            for (auto& kv : monthlyCounts) {
                if (!f) ofs << ",\n";
                f = false;
                ofs << "  \"" << kv.first << "\":" << kv.second;
            }
            ofs << "\n}\n";
            ofs.close();
        }
    }
    {
        std::wstring yearDir = g_archiveRootDir + L"\\" + yearStr;
        EnsureDir(yearDir);
        std::wstring yearSummary = yearDir + L"\\year_summary.json";
        std::ofstream ofs(WToU8(yearSummary), std::ios::binary);
        if (ofs.is_open()) {
            ofs << "{\n";
            bool f = true;
            for (auto& kv : yearlyCounts) {
                if (!f) ofs << ",\n";
                f = false;
                ofs << "  \"" << kv.first << "\":" << kv.second;
            }
            ofs << "\n}\n";
            ofs.close();
        }
    }

    for (auto& kv : keys) kv.second.count = 0;
    totalCount = 0;
    g_lastSavedDate = NowDateStr();

    LeaveCriticalSection(&g_cs);

    SaveStatsToFile();
}

// Сбросить только текущие показания без архивации (для кнопки "Сбросить сейчас")
void ResetTodayCounts() {
    EnterCriticalSection(&g_cs);
    for (auto& kv : keys) kv.second.count = 0;
    totalCount = 0;
    g_lastSavedDate = NowDateStr();
    LeaveCriticalSection(&g_cs);
    SaveStatsToFile();
}


// при смене месяца — архивируем месяц и обнуляем monthlyCounts
void OnMonthBoundaryIfNeeded() {
    int year, month, day;
    NowYMD(year, month, day);
    if (g_lastSavedMonth == -1) { g_lastSavedMonth = month; g_lastSavedYear = year; return; }

    if (month != g_lastSavedMonth || year != g_lastSavedYear) {
        int prevYear = g_lastSavedYear;
        int prevMonth = g_lastSavedMonth;
        std::wstring prevYearStr = std::to_wstring(prevYear);
        std::wstring prevMonthStr = FormatTwo(prevMonth);
        std::wstring prevDir = g_archiveRootDir + L"\\" + prevYearStr + L"\\" + prevMonthStr;
        std::wstring monthSummary = prevDir + L"\\month_summary.json";

        if (std::filesystem::exists(monthSummary)) {
            std::wstring dest = prevDir + L"\\archived_month_" + prevYearStr + L"-" + prevMonthStr + L".json";
            std::error_code ec;
            std::filesystem::copy_file(monthSummary, dest, std::filesystem::copy_options::overwrite_existing, ec);
            monthlyCounts.clear();
        }
        g_lastSavedMonth = month;
        g_lastSavedYear = year;
    }
}

// при смене года — архивируем год и обнуляем yearlyCounts
void OnYearBoundaryIfNeeded() {
    int year, month, day;
    NowYMD(year, month, day);
    if (g_lastSavedYear == -1) { g_lastSavedYear = year; return; }

    if (year != g_lastSavedYear) {
        std::wstring prevYearStr = std::to_wstring(g_lastSavedYear);
        std::wstring yearDir = g_archiveRootDir + L"\\" + prevYearStr;
        std::wstring yearSummary = yearDir + L"\\year_summary.json";
        if (std::filesystem::exists(yearSummary)) {
            std::wstring dest = yearDir + L"\\archived_year_" + prevYearStr + L".json";
            std::error_code ec;
            std::filesystem::copy_file(yearSummary, dest, std::filesystem::copy_options::overwrite_existing, ec);
            yearlyCounts.clear();
        }
        g_lastSavedYear = year;
    }
}

// ---------- Tray ----------
void AddTrayIcon(HWND hwnd) {
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = (HICON)LoadIcon(NULL, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"KeyStatsTracker (в трее)");
    Shell_NotifyIconW(NIM_ADD, &nid);
}

void RemoveTrayIcon() {
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void ShowTrayMenu(HWND hwnd) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;
    InsertMenuW(hMenu, -1, MF_BYPOSITION, 1001, L"Открыть окно");
    InsertMenuW(hMenu, -1, MF_BYPOSITION, 1002, L"Выход");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(hMenu);
}
// ---------- UI: настройки — отдельное окно (модальное) ----------
// Небольшая Win32-форма: табы (кнопки) + чекбоксы + список + редактирование + кнопки
// Контролы ID
#define IDC_CHK_ENABLE_TRACK 3001
#define IDC_CHK_TRACK_ALL     3002
#define IDC_CHK_SHOW_ONLY_ADDED 3003
#define IDC_EDIT_ADD_APP      3010
#define IDC_BTN_ADD_APP       3011
#define IDC_LIST_APPS         3020
#define IDC_BTN_REMOVE_APP    3021
#define IDC_BTN_CLOSE_SETTINGS 3030

// Новые контролы (табы / глобальные)
#define IDC_BTN_TAB_APPS      3040
#define IDC_BTN_TAB_GLOBAL    3041
#define IDC_CHK_AUTOSTART     3042
#define IDC_BTN_RESET_TODAY   3043

// Идентификатор для окна статистики по приложениям
#define CLASS_APPS_STATS      L"KeyStatsAppsStats"

struct SettingsWndState {
    int page;
    HFONT hFont;
};

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    SettingsWndState* st = (SettingsWndState*)GetWindowLongPtr(hwnd, GWLP_USERDATA);

    switch (uMsg) {
    case WM_CREATE: {
        st = new SettingsWndState();
        st->page = 1;
        st->hFont = CreateFontW(16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, VARIABLE_PITCH, L"Segoe UI");
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)st);

        CreateWindowW(L"BUTTON", L"Приложения", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 10, 8, 140, 28, hwnd, (HMENU)IDC_BTN_TAB_APPS, hInst, NULL);
        CreateWindowW(L"BUTTON", L"Глобальные", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 160, 8, 140, 28, hwnd, (HMENU)IDC_BTN_TAB_GLOBAL, hInst, NULL);

        HWND hChk1 = CreateWindowW(L"BUTTON", L"Включить трекинг по приложениям", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            10, 48, 360, 24, hwnd, (HMENU)IDC_CHK_ENABLE_TRACK, hInst, NULL);

        HWND hChk2 = CreateWindowW(L"BUTTON", L"Трекать все приложения (игнорировать списки)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            10, 76, 420, 24, hwnd, (HMENU)IDC_CHK_TRACK_ALL, hInst, NULL);

        HWND hChk3 = CreateWindowW(L"BUTTON", L"Показывать только добавленные приложения", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            10, 104, 360, 24, hwnd, (HMENU)IDC_CHK_SHOW_ONLY_ADDED, hInst, NULL);

        CreateWindowW(L"STATIC", L"Добавить приложение (выберите .exe):", WS_CHILD | WS_VISIBLE,
            10, 136, 260, 20, hwnd, NULL, hInst, NULL);

        CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
            10, 158, 260, 26, hwnd, (HMENU)IDC_EDIT_ADD_APP, hInst, NULL);

        CreateWindowW(L"BUTTON", L"Добавить (выбрать)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            280, 158, 140, 26, hwnd, (HMENU)IDC_BTN_ADD_APP, hInst, NULL);

        CreateWindowW(L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | LBS_NOTIFY | LBS_STANDARD,
            10, 198, 410, 220, hwnd, (HMENU)IDC_LIST_APPS, hInst, NULL);

        CreateWindowW(L"BUTTON", L"Удалить выбранное", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            10, 428, 160, 28, hwnd, (HMENU)IDC_BTN_REMOVE_APP, hInst, NULL);

        CreateWindowW(L"BUTTON", L"Закрыть", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            270, 428, 150, 28, hwnd, (HMENU)IDC_BTN_CLOSE_SETTINGS, hInst, NULL);

        CreateWindowW(L"STATIC", L"", WS_CHILD, 10, 48, 420, 24, hwnd, NULL, hInst, NULL); 

        CreateWindowW(L"BUTTON", L"Автозапуск с Windows", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            10, 48, 300, 24, hwnd, (HMENU)IDC_CHK_AUTOSTART, hInst, NULL);

        CreateWindowW(L"BUTTON", L"Сбросить данные нажатий за сегодня (сейчас)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            10, 78, 360, 28, hwnd, (HMENU)IDC_BTN_RESET_TODAY, hInst, NULL);
        // --- Надпись © Shevchenko corp., 2025 ---
        CreateWindowW(L"STATIC", L"© Shevchenko corp., 2025",
            WS_CHILD | WS_VISIBLE | SS_CENTER,
            10, 400, 410, 20, hwnd, NULL, hInst, NULL);
        HWND child = GetWindow(hwnd, GW_CHILD);
        while (child) {
            SendMessageW(child, WM_SETFONT, (WPARAM)st->hFont, TRUE);
            child = GetWindow(child, GW_HWNDNEXT);
        }

        SendDlgItemMessageW(hwnd, IDC_CHK_ENABLE_TRACK, BM_SETCHECK, g_enableAppTracking ? BST_CHECKED : BST_UNCHECKED, 0);
        SendDlgItemMessageW(hwnd, IDC_CHK_TRACK_ALL, BM_SETCHECK, g_trackAllApps ? BST_CHECKED : BST_UNCHECKED, 0);
        SendDlgItemMessageW(hwnd, IDC_CHK_SHOW_ONLY_ADDED, BM_SETCHECK, g_showOnlyAddedApps ? BST_CHECKED : BST_UNCHECKED, 0);

        SendDlgItemMessageW(hwnd, IDC_CHK_AUTOSTART, BM_SETCHECK, IsAutoStartEnabledRegistry() ? BST_CHECKED : BST_UNCHECKED, 0);
        g_autoStartEnabled = IsAutoStartEnabledRegistry();

        HWND hList = GetDlgItem(hwnd, IDC_LIST_APPS);
        SendMessageW(hList, LB_RESETCONTENT, 0, 0);
        for (auto& p : g_userAddedProcs) {
            SendMessageW(hList, LB_ADDSTRING, 0, (LPARAM)p.c_str());
        }
        ShowWindow(GetDlgItem(hwnd, IDC_CHK_ENABLE_TRACK), SW_HIDE);
        ShowWindow(GetDlgItem(hwnd, IDC_CHK_TRACK_ALL), SW_HIDE);
        ShowWindow(GetDlgItem(hwnd, IDC_CHK_SHOW_ONLY_ADDED), SW_HIDE);
        ShowWindow(GetDlgItem(hwnd, IDC_EDIT_ADD_APP), SW_HIDE);
        ShowWindow(GetDlgItem(hwnd, IDC_BTN_ADD_APP), SW_HIDE);
        ShowWindow(GetDlgItem(hwnd, IDC_LIST_APPS), SW_HIDE);
        ShowWindow(GetDlgItem(hwnd, IDC_BTN_REMOVE_APP), SW_HIDE);
        ShowWindow(GetDlgItem(hwnd, IDC_CHK_AUTOSTART), SW_SHOW);
        ShowWindow(GetDlgItem(hwnd, IDC_BTN_RESET_TODAY), SW_SHOW);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (!st) break;
        if (id == IDC_BTN_TAB_APPS) {
            st->page = 0;
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_ENABLE_TRACK), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_TRACK_ALL), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_SHOW_ONLY_ADDED), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_EDIT_ADD_APP), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_BTN_ADD_APP), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_LIST_APPS), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_BTN_REMOVE_APP), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_AUTOSTART), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_BTN_RESET_TODAY), SW_HIDE);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        else if (id == IDC_BTN_TAB_GLOBAL) {
            st->page = 1;
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_ENABLE_TRACK), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_TRACK_ALL), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_SHOW_ONLY_ADDED), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_EDIT_ADD_APP), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_BTN_ADD_APP), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_LIST_APPS), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_BTN_REMOVE_APP), SW_HIDE);
            ShowWindow(GetDlgItem(hwnd, IDC_CHK_AUTOSTART), SW_SHOW);
            ShowWindow(GetDlgItem(hwnd, IDC_BTN_RESET_TODAY), SW_SHOW);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        else if (id == IDC_BTN_ADD_APP) {
            OPENFILENAMEW ofn = {};
            wchar_t szFile[MAX_PATH] = {};
            ofn.lStructSize = sizeof(OPENFILENAMEW);
            ofn.hwndOwner = hwnd;
            ofn.lpstrFile = szFile;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrFilter = L"Executable Files\0*.exe\0All Files\0*.*\0";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_DONTADDTORECENT;
            if (GetOpenFileNameW(&ofn)) {
                std::filesystem::path p(szFile);
                std::wstring name = p.filename().wstring();
                std::wstring lower = name;
                std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
                bool exists = false;
                for (auto& u : g_userAddedProcs) { if (_wcsicmp(u.c_str(), name.c_str()) == 0) { exists = true; break; } }
                if (!exists) {
                    g_userAddedProcs.push_back(name);
                    HWND hList = GetDlgItem(hwnd, IDC_LIST_APPS);
                    SendMessageW(hList, LB_ADDSTRING, 0, (LPARAM)name.c_str());
                    SaveConfig();
                }
            }
            return 0;
        }
        else if (id == IDC_BTN_REMOVE_APP) {
            HWND hList = GetDlgItem(hwnd, IDC_LIST_APPS);
            int idx = (int)SendMessageW(hList, LB_GETCURSEL, 0, 0);
            if (idx != LB_ERR) {
                wchar_t item[512] = {};
                SendMessageW(hList, LB_GETTEXT, idx, (LPARAM)item);
                std::wstring s = item;
                for (auto it = g_userAddedProcs.begin(); it != g_userAddedProcs.end(); ++it) {
                    if (_wcsicmp(it->c_str(), s.c_str()) == 0) { g_userAddedProcs.erase(it); break; }
                }
                SendMessageW(hList, LB_DELETESTRING, idx, 0);
                SaveConfig();
            }
            return 0;
        }
        else if (id == IDC_BTN_CLOSE_SETTINGS) {
            g_enableAppTracking = (SendDlgItemMessageW(hwnd, IDC_CHK_ENABLE_TRACK, BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_trackAllApps = (SendDlgItemMessageW(hwnd, IDC_CHK_TRACK_ALL, BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_showOnlyAddedApps = (SendDlgItemMessageW(hwnd, IDC_CHK_SHOW_ONLY_ADDED, BM_GETCHECK, 0, 0) == BST_CHECKED);
            bool newAuto = (SendDlgItemMessageW(hwnd, IDC_CHK_AUTOSTART, BM_GETCHECK, 0, 0) == BST_CHECKED);
            if (newAuto != g_autoStartEnabled) {
                if (EnableAutoStartRegistry(newAuto)) {
                    g_autoStartEnabled = newAuto;
                }
                else {
                    MessageBoxW(hwnd, L"Не удалось изменить автозапуск (проверьте права).", L"Ошибка", MB_OK | MB_ICONERROR);
                    SendDlgItemMessageW(hwnd, IDC_CHK_AUTOSTART, BM_SETCHECK, g_autoStartEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
                }
            }
            SaveConfig();
            DestroyWindow(hwnd);
            return 0;
        }
        else if (id == IDC_CHK_ENABLE_TRACK || id == IDC_CHK_TRACK_ALL || id == IDC_CHK_SHOW_ONLY_ADDED) {
            g_enableAppTracking = (SendDlgItemMessageW(hwnd, IDC_CHK_ENABLE_TRACK, BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_trackAllApps = (SendDlgItemMessageW(hwnd, IDC_CHK_TRACK_ALL, BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_showOnlyAddedApps = (SendDlgItemMessageW(hwnd, IDC_CHK_SHOW_ONLY_ADDED, BM_GETCHECK, 0, 0) == BST_CHECKED);
            SaveConfig();
            return 0;
        }
        else if (id == IDC_CHK_AUTOSTART) {
            bool newVal = (SendDlgItemMessageW(hwnd, IDC_CHK_AUTOSTART, BM_GETCHECK, 0, 0) == BST_CHECKED);
            if (newVal != g_autoStartEnabled) {
                if (EnableAutoStartRegistry(newVal)) {
                    g_autoStartEnabled = newVal;
                    SaveConfig();
                }
                else {
                    MessageBoxW(hwnd, L"Не удалось изменить автозапуск (проверьте права).", L"Ошибка", MB_OK | MB_ICONERROR);
                    SendDlgItemMessageW(hwnd, IDC_CHK_AUTOSTART, BM_SETCHECK, g_autoStartEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
                }
            }
            return 0;
        }
        else if (id == IDC_BTN_RESET_TODAY) {
            if (MessageBoxW(hwnd, L"Сбросить текущие данные нажатий (без архивации)?", L"Подтверждение", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                ResetTodayCounts();
                MessageBoxW(hwnd, L"Данные сброшены.", L"Готово", MB_OK | MB_ICONINFORMATION);
            }
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (st) {
            if (st->hFont) DeleteObject(st->hFont);
            delete st;
            SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
        }
        return 0;
    default:
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }
    return 0;
}
// Показываем окно настроек (модальное)
void ShowSettingsDialog(HWND parentHwnd) {
    const wchar_t CLASS_NAME[] = L"KeyStatsTrackerSettings";
    WNDCLASS wc = {};
    wc.lpfnWndProc = SettingsWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = CLASS_NAME;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(0, CLASS_NAME, L"Настройки — KeyStatsTracker",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, 460, 500,
        parentHwnd, NULL, hInst, NULL);
    if (!hwnd) return;

    MSG msg;
    while (IsWindow(hwnd) && GetMessage(&msg, NULL, 0, 0)) {
        if (!IsDialogMessage(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }

    UnregisterClassW(CLASS_NAME, hInst);
}

// ---------- Помощь: загрузка всех приложений (список в stats_apps) ----------
std::vector<std::wstring> EnumerateAvailableApps() {
    std::vector<std::wstring> res;
    EnsureDir(g_statsAppsDir);
    for (auto& entry : std::filesystem::directory_iterator(g_statsAppsDir)) {
        if (!entry.is_regular_file()) continue;
        std::wstring fn = entry.path().filename().wstring();
        if (fn.size() > 5 && fn.substr(fn.size() - 5) == L".json") {
            fn = fn.substr(0, fn.size() - 5);
        }
        res.push_back(fn);
    }
    for (auto& up : g_userAddedProcs) {
        bool found = false;
        for (auto& r : res) { if (_wcsicmp(r.c_str(), up.c_str()) == 0) { found = true; break; } }
        if (!found) res.push_back(up);
    }
    std::sort(res.begin(), res.end());
    return res;
}

// ---------- UI: вспомогательные для отображения режимов ----------
std::unordered_map<int, int> LoadSummaryFromMonthDir(const std::wstring& yearStr, const std::wstring& monthStr) {
    std::unordered_map<int, int> res;
    std::wstring path = g_archiveRootDir + L"\\" + yearStr + L"\\" + monthStr + L"\\month_summary.json";
    std::ifstream ifs(WToU8(path), std::ios::binary);
    if (!ifs.is_open()) return res;
    std::stringstream ss; ss << ifs.rdbuf(); std::string content = ss.str();
    ifs.close();
    size_t pos = 0;
    while (pos < content.size()) {
        pos = content.find('"', pos);
        if (pos == std::string::npos) break;
        size_t endq = content.find('"', pos + 1);
        if (endq == std::string::npos) break;
        std::string key = content.substr(pos + 1, endq - pos - 1);
        pos = endq + 1;
        pos = content.find(':', pos);
        if (pos == std::string::npos) break;
        pos++;
        while (pos < content.size() && isspace((unsigned char)content[pos])) pos++;
        size_t numEnd = pos;
        while (numEnd < content.size() && (content[numEnd] == '-' || isdigit((unsigned char)content[numEnd]))) numEnd++;
        std::string numStr = content.substr(pos, numEnd - pos);
        int val = 0; try { val = std::stoi(numStr); }
        catch (...) { val = 0; }
        int vk = 0; try { vk = std::stoi(key); }
        catch (...) { vk = 0; }
        res[vk] = val;
        pos = numEnd;
    }
    return res;
}

// Суммарная статистика за всё время — суммируем year_summary.json по всем годам
std::unordered_map<int, int> LoadAllTimeSummary() {
    std::unordered_map<int, int> all;
    if (!std::filesystem::exists(g_archiveRootDir)) return all;

    for (auto& yearEntry : std::filesystem::directory_iterator(g_archiveRootDir)) {
        if (!yearEntry.is_directory()) continue;
        std::wstring yearDir = yearEntry.path().wstring();

        std::wstring yearSummary = yearDir + L"\\year_summary.json";
        if (std::filesystem::exists(yearSummary)) {
            std::ifstream ifs(WToU8(yearSummary), std::ios::binary);
            if (!ifs.is_open()) continue;
            std::stringstream ss; ss << ifs.rdbuf(); std::string content = ss.str();
            ifs.close();
            size_t pos = 0;
            while (pos < content.size()) {
                pos = content.find('"', pos);
                if (pos == std::string::npos) break;
                size_t endq = content.find('"', pos + 1);
                if (endq == std::string::npos) break;
                std::string key = content.substr(pos + 1, endq - pos - 1);
                pos = endq + 1;
                pos = content.find(':', pos);
                if (pos == std::string::npos) break;
                pos++;
                while (pos < content.size() && isspace((unsigned char)content[pos])) pos++;
                size_t numEnd = pos;
                while (numEnd < content.size() && (content[numEnd] == '-' || isdigit((unsigned char)content[numEnd]))) numEnd++;
                std::string numStr = content.substr(pos, numEnd - pos);
                int val = 0; try { val = std::stoi(numStr); }
                catch (...) { val = 0; }
                int vk = 0; try { vk = std::stoi(key); }
                catch (...) { vk = 0; }
                all[vk] += val;
                pos = numEnd;
            }
        }
    }
    return all;
}

// Загрузить статистику по приложению из файла
std::unordered_map<int, int> LoadAppStatsFromFile(const std::wstring& procName) {
    std::unordered_map<int, int> res;
    std::wstring fname = g_statsAppsDir + L"\\" + procName + L".json";
    std::ifstream ifs(WToU8(fname), std::ios::binary);
    if (!ifs.is_open()) return res;
    std::stringstream ss; ss << ifs.rdbuf(); std::string content = ss.str();
    ifs.close();
    size_t pos = 0;
    while (pos < content.size()) {
        pos = content.find('"', pos);
        if (pos == std::string::npos) break;
        size_t endq = content.find('"', pos + 1);
        if (endq == std::string::npos) break;
        std::string key = content.substr(pos + 1, endq - pos - 1);
        pos = endq + 1;

        pos = content.find(':', pos);
        if (pos == std::string::npos) break;
        pos++;
        while (pos < content.size() && isspace((unsigned char)content[pos])) pos++;
        size_t numEnd = pos;
        while (numEnd < content.size() && (content[numEnd] == '-' || isdigit((unsigned char)content[numEnd]))) numEnd++;
        std::string numStr = content.substr(pos, numEnd - pos);
        int val = 0; try { val = std::stoi(numStr); }
        catch (...) { val = 0; }
        int vk = 0; try { vk = std::stoi(key); }
        catch (...) { vk = 0; }
        res[vk] = val;
        pos = numEnd;
    }
    return res;
}

// ---------- Отрисовка клавиатуры и режимов ----------
void DrawTitleAndButtons(HDC hdc) {
    HBRUSH br = CreateSolidBrush(RGB(245, 245, 245));
    FillRect(hdc, &g_titleRect, br);
    FrameRect(hdc, &g_titleRect, (HBRUSH)GetStockObject(BLACK_BRUSH));
    DeleteObject(br);

    HBRUSH btn = CreateSolidBrush(RGB(220, 220, 220));
    FillRect(hdc, &g_returnBtnRect, btn);
    FrameRect(hdc, &g_returnBtnRect, (HBRUSH)GetStockObject(BLACK_BRUSH));
    DrawTextW(hdc, L"Вернуться", -1, &g_returnBtnRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(btn);

    HBRUSH nav = CreateSolidBrush(RGB(235, 235, 235));
    FillRect(hdc, &g_appPrevRect, nav);
    FrameRect(hdc, &g_appPrevRect, (HBRUSH)GetStockObject(BLACK_BRUSH));
    DrawTextW(hdc, L"<", -1, &g_appPrevRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    FillRect(hdc, &g_appNextRect, nav);
    FrameRect(hdc, &g_appNextRect, (HBRUSH)GetStockObject(BLACK_BRUSH));
    DrawTextW(hdc, L">", -1, &g_appNextRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(nav);

    std::wstring title;

    switch (g_viewMode) {
    case VM_NOW: title = L"Режим: Сейчас (в реальном времени)"; break;
    case VM_MONTH: title = L"Статистика: за месяц"; break;
    case VM_YEAR: title = L"Статистика: за год"; break;
    case VM_ALL: title = L"Статистика: за всё время"; break;
    case VM_APP:
        if (g_currentAppForView.empty()) title = L"Статистика: приложение (не выбрано)";
        else title = L"Статистика: " + g_currentAppForView;
        break;
    default: title = L""; break;
    }
    RECT tr = g_titleRect;
    tr.left += 6;
    DrawTextW(hdc, title.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

// Возвращаем значение для конкретной клавиши в зависимости от текущего режима просмотра
int ValueForKeyInView(int vk) {
    if (g_viewMode == VM_NOW) {
        auto it = keys.find(vk);
        if (it != keys.end()) return it->second.count;
        return 0;
    }
    else if (g_viewMode == VM_MONTH) {
        auto it = monthlyCounts.find(vk);
        if (it != monthlyCounts.end()) return it->second;
        return 0;
    }
    else if (g_viewMode == VM_YEAR) {
        auto it = yearlyCounts.find(vk);
        if (it != yearlyCounts.end()) return it->second;
        return 0;
    }
    else if (g_viewMode == VM_ALL) {
        static std::unordered_map<int, int> cacheAll;
        static bool cached = false;
        if (!cached) {
            cacheAll = LoadAllTimeSummary();
            cached = true;
        }
        auto it = cacheAll.find(vk);
        if (it != cacheAll.end()) return it->second;
        return 0;
    }
    else if (g_viewMode == VM_APP) {
        if (g_currentAppForView.empty()) return 0;
        auto itApp = appStats.find(g_currentAppForView);

        if (itApp == appStats.end()) {
            std::unordered_map<int, int> loaded = LoadAppStatsFromFile(g_currentAppForView);
            if (!loaded.empty()) {
                appStats[g_currentAppForView] = loaded;
                auto it2 = appStats[g_currentAppForView].find(vk);
                if (it2 != appStats[g_currentAppForView].end()) return it2->second;
            }
            return 0;
        }
        auto it2 = itApp->second.find(vk);
        if (it2 != itApp->second.end()) return it2->second;
        return 0;
    }
    return 0;
}

void DrawKeyboard(HDC hdc) {
    SetBkMode(hdc, TRANSPARENT);
    auto now = std::chrono::steady_clock::now();

    EnterCriticalSection(&g_cs);

    // Рисуем область заголовка и кнопки
    DrawTitleAndButtons(hdc);

    // Рисуем все клавиши
    for (auto& [vk, key] : keys) {
        double elapsed = std::chrono::duration<double, std::milli>(now - key.lastPressTime).count();
        double fade = 0.0;
        if (key.pressed && g_viewMode == VM_NOW) fade = 1.0;
        else if (elapsed < 300.0 && g_viewMode == VM_NOW) fade = 1.0 - (elapsed / 300.0);
        fade = std::clamp(fade, 0.0, 1.0);

        COLORREF base = RGB(235, 235, 235);
        COLORREF active = RGB(100, 180, 255);
        int r = (int)(GetRValue(base) + fade * (GetRValue(active) - GetRValue(base)));
        int g = (int)(GetGValue(base) + fade * (GetGValue(active) - GetGValue(base)));
        int b = (int)(GetBValue(base) + fade * (GetBValue(active) - GetBValue(base)));

        HBRUSH br = CreateSolidBrush(RGB(r, g, b));
        RECT rect = key.rect;

        if (key.pressed && g_viewMode == VM_NOW) OffsetRect(&rect, 0, 3);

        FillRect(hdc, &rect, br);
        FrameRect(hdc, &rect, (HBRUSH)GetStockObject(BLACK_BRUSH));
        DrawTextW(hdc, key.label.c_str(), -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        RECT r2 = rect;
        r2.top += 42;
        int val = ValueForKeyInView(vk);
        DrawTextW(hdc, std::to_wstring(val).c_str(), -1, &r2, DT_CENTER | DT_SINGLELINE);

        DeleteObject(br);
    }

    // --- Отдельно: общее количество нажатий под NumPad ---
    RECT totalRect;
    int padding = 5;
    int numX = keys[VK_NUMPAD0].rect.left;
    int numY = keys[VK_NUMPAD0].rect.bottom + 10;
    int numWidth = keys[VK_NUMPAD3].rect.right - keys[VK_NUMPAD0].rect.left + 2 * padding;
    int numHeight = 40;

    totalRect = { numX, numY, numX + numWidth, numY + numHeight };

    // Рисуем фон и рамку
    HBRUSH brTotal = CreateSolidBrush(RGB(220, 220, 220));

    FillRect(hdc, &totalRect, brTotal);
    FrameRect(hdc, &totalRect, (HBRUSH)GetStockObject(BLACK_BRUSH));
    DeleteObject(brTotal);

    // Рисуем текст "Total: <число>" (в выбранном режиме)
    int total = 0;
    if (g_viewMode == VM_NOW) {
        for (const auto& kv : keys) total += kv.second.count;
    }
    else {
        for (const auto& kv : keys) {
            total += ValueForKeyInView(kv.first);
        }
    }
    std::wstring totalText = L"Total: " + std::to_wstring(total);
    DrawTextW(hdc, totalText.c_str(), -1, &totalRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    LeaveCriticalSection(&g_cs);
}
// ---------- UI: обраб. мыши для кнопок ----------
bool PtInRect2(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

// Переключение по приложениям (влево/вправо)
void SwitchAppView(bool toNext) {
    std::vector<std::wstring> apps = EnumerateAvailableApps();
    if (apps.empty()) { g_currentAppForView = L""; return; }
    int idx = -1;
    for (size_t i = 0; i < apps.size(); ++i) {
        if (apps[i] == g_currentAppForView) { idx = (int)i; break; }
    }
    if (idx == -1) {
        idx = 0;
    }
    else {
        if (toNext) idx = (idx + 1) % (int)apps.size();
        else idx = (idx - 1 + (int)apps.size()) % (int)apps.size();
    }
    g_currentAppForView = apps[idx];
    appStats[g_currentAppForView] = LoadAppStatsFromFile(g_currentAppForView);
    SaveConfig();
}

// ---------- Отдельное окно: Статистика по приложениям (список + поиск) ----------
LRESULT CALLBACK AppsStatsWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    switch (uMsg) {
    case WM_CREATE: {
        HFONT hFont = CreateFontW(16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, VARIABLE_PITCH, L"Segoe UI");
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)hFont);

        CreateWindowW(L"STATIC", L"Поиск:", WS_CHILD | WS_VISIBLE, 10, 10, 50, 24, hwnd, NULL, hInst, NULL);
        CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 70, 10, 300, 24, hwnd, (HMENU)4001, hInst, NULL);
        CreateWindowW(L"BUTTON", L"Выбрать", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 380, 10, 100, 24, hwnd, (HMENU)4002, hInst, NULL);
        CreateWindowW(L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | LBS_NOTIFY | LBS_STANDARD, 10, 48, 470, 360, hwnd, (HMENU)4003, hInst, NULL);

        HWND hList = GetDlgItem(hwnd, 4003);
        auto apps = EnumerateAvailableApps();
        for (auto& a : apps) SendMessageW(hList, LB_ADDSTRING, 0, (LPARAM)a.c_str());

        HWND child = GetWindow(hwnd, GW_CHILD);
        while (child) {
            SendMessageW(child, WM_SETFONT, (WPARAM)hFont, TRUE);
            child = GetWindow(child, GW_HWNDNEXT);
        }
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == 4002) {
            HWND hList = GetDlgItem(hwnd, 4003);
            int idx = (int)SendMessageW(hList, LB_GETCURSEL, 0, 0);
            if (idx != LB_ERR) {
                wchar_t item[512] = {};
                SendMessageW(hList, LB_GETTEXT, idx, (LPARAM)item);
                g_currentAppForView = item;
                appStats[g_currentAppForView] = LoadAppStatsFromFile(g_currentAppForView);
                g_viewMode = VM_APP;
                SaveConfig();
                MessageBoxW(hwnd, L"Приложение выбрано и отображается на основном экране.", L"Готово", MB_OK | MB_ICONINFORMATION);
            }
            return 0;
        }
        else if (id == 4001) {
            return 0;
        }
        return 0;
    }
    case WM_DESTROY: {
        HFONT f = (HFONT)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (f) DeleteObject(f);
        return 0;
    }
    default:
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }
    return 0;
}

void ShowAppsStatsWindow(HWND parent) {
    WNDCLASS wc = {};
    wc.lpfnWndProc = AppsStatsWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = CLASS_APPS_STATS;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(0, CLASS_APPS_STATS, L"Статистика по приложениям",
        WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX),
        CW_USEDEFAULT, CW_USEDEFAULT, 510, 460, parent, NULL, hInst, NULL);
    if (!hwnd) return;
    ShowWindow(hwnd, SW_SHOW);
}

// ---------- Точка входа ----------
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    HWND hwndExisting = FindWindow(L"KeyStatsTrackerWindow", L"KeyStatsTracker");
    if (hwndExisting) {
        ShowWindow(hwndExisting, SW_SHOW);
        SetForegroundWindow(hwndExisting);
        return 0;
    }

    InitializeCriticalSection(&g_cs);
    hInst = hInstance;

    g_appDir = GetExeDir();
    g_statsFilename = g_appDir + L"\\data.json";
    g_configFilename = g_appDir + L"\\config.json";
    g_archiveRootDir = g_appDir + L"\\Archive";
    g_statsAppsDir = g_appDir + L"\\stats_apps";
    g_lastSavedDate = NowDateStr();

    LoadConfig();

    const wchar_t CLASS_NAME[] = L"KeyStatsTrackerWindow";
    WNDCLASS wc = {};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClass(&wc);

    HWND hwnd = CreateWindowEx(
        0,
        CLASS_NAME,
        L"KeyStatsTracker",
        WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX),
        CW_USEDEFAULT, CW_USEDEFAULT, 1735, 700,
        NULL, NULL, hInstance, NULL
    );
    if (!hwnd) {
        DeleteCriticalSection(&g_cs);
        return 0;
    }

    // Меню
    HMENU hMenubar = CreateMenu();
    HMENU hMenuSettings = CreatePopupMenu();
    HMENU hMenuStats = CreatePopupMenu();

    AppendMenuW(hMenuSettings, MF_STRING, IDM_SETTINGS, L"Настройки");
    AppendMenuW(hMenuStats, MF_STRING, IDM_STATS_NOW, L"Сейчас");
    AppendMenuW(hMenuStats, MF_STRING, IDM_STATS_MONTH, L"За месяц");
    AppendMenuW(hMenuStats, MF_STRING, IDM_STATS_YEAR, L"За год");
    AppendMenuW(hMenuStats, MF_STRING, IDM_STATS_ALL, L"За всё время");
    AppendMenuW(hMenuStats, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenuStats, MF_STRING, IDM_STATS_APPS, L"Статистика по приложениям");
    AppendMenuW(hMenuStats, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenuStats, MF_STRING, IDM_OPEN_ARCHIVE, L"Открыть папку архива");

    AppendMenuW(hMenubar, MF_POPUP, (UINT_PTR)hMenuSettings, L"Настройки");
    AppendMenuW(hMenubar, MF_POPUP, (UINT_PTR)hMenuStats, L"Статистика");
    SetMenu(hwnd, hMenubar);

    ShowWindow(hwnd, nCmdShow);

    RECT rc;
    GetClientRect(hwnd, &rc);

    InitKeyboardLayout(rc);

    LoadStatsFromFile();

    // Hook
    hHook = SetWindowsHookEx(WH_KEYBOARD_LL, LowLevelKeyboardProc, hInst, 0);

    SetTimer(hwnd, TIMER_RENDER, 7, NULL);
    SetTimer(hwnd, TIMER_SAVE, 5 * 60 * 1000, NULL);
    SetTimer(hwnd, TIMER_DAILY, 60 * 1000, NULL);

    AddTrayIcon(hwnd);

    {
        int y, m, d;
        NowYMD(y, m, d);
        g_lastSavedMonth = m;
        g_lastSavedYear = y;
    }

    if (g_viewMode == VM_APP && !g_currentAppForView.empty()) {
        appStats[g_currentAppForView] = LoadAppStatsFromFile(g_currentAppForView);
    }

    MSG msg = {};
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    if (hHook) { UnhookWindowsHookEx(hHook); hHook = NULL; }
    RemoveTrayIcon();
    SaveStatsToFile();
    SaveConfig();
    DeleteCriticalSection(&g_cs);

    return 0;
}

// === Раскладка клавиатуры (то, что было) ===
void InitKeyboardLayout(RECT clientRect) {
    EnterCriticalSection(&g_cs);
    keys.clear();

    int w = 65, h = 65, gap = 6;
    int x0 = 10, y0 = 60;
    int x = x0, y = y0;

    // Ряд 1: Esc + F1..F12
    {
        int vkRow1[] = { VK_ESCAPE,
VK_F1,VK_F2,VK_F3,VK_F4,VK_F5,VK_F6,VK_F7,VK_F8,VK_F9,VK_F10,VK_F11,VK_F12 };
        std::wstring labelsRow1[] = {
L"Esc",L"F1",L"F2",L"F3",L"F4",L"F5",L"F6",L"F7",L"F8",L"F9",L"F10",L"F11",L"F12" };
        x = x0;
        for (int i = 0; i < 13; ++i) {
            keys[vkRow1[i]] = { {x, y, x + w, y + h}, labelsRow1[i], 0, false,
std::chrono::steady_clock::now() };
            x += w + gap;
            if (vkRow1[i] == VK_F4 || vkRow1[i] == VK_F8) x += w + gap;
        }
    }
    y += h + gap;

    // Ряд 2
    x = x0;
    {
        int vkRow2[] = {
VK_OEM_3,'1','2','3','4','5','6','7','8','9','0',VK_OEM_MINUS,VK_OEM_PLUS,VK_BACK };
        std::wstring labelsRow2[] = {
L"`",L"1",L"2",L"3",L"4",L"5",L"6",L"7",L"8",L"9",L"0",L"-",L"=",L"Backspace" };
        for (int i = 0; i < 14; ++i) {
            int keyW;
            if (vkRow2[i] == VK_BACK) {
                int rightBorder = keys[VK_F12].rect.right;
                keyW = rightBorder - x;
            }
            else keyW = w;
            keys[vkRow2[i]] = { {x, y, x + keyW, y + h}, labelsRow2[i], 0, false,
std::chrono::steady_clock::now() };
            x += keyW + gap;
        }
    }

    y += h + gap;

    // Ряд 3
    x = x0;
    {
        int vkRow3[] = {
VK_TAB,'Q','W','E','R','T','Y','U','I','O','P',VK_OEM_4,VK_OEM_6,VK_OEM_5 };
        std::wstring labelsRow3[] = {
L"Tab",L"Q",L"W",L"E",L"R",L"T",L"Y",L"U",L"I",L"O",L"P",L"[",L"]",L"\\" };
        for (int i = 0; i < 14; ++i) {
            int keyW;
            if (vkRow3[i] == VK_TAB) keyW = int(1.5 * w);
            else if (vkRow3[i] == VK_OEM_5) {
                int rightBorder = keys[VK_F12].rect.right;
                keyW = rightBorder - x;
            }
            else keyW = w;
            keys[vkRow3[i]] = { {x, y, x + keyW, y + h}, labelsRow3[i], 0, false,
std::chrono::steady_clock::now() };
            x += keyW + gap;
        }
    }
    y += h + gap;

    // Ряд 4
    x = x0;
    {
        int vkRow4[] = { VK_CAPITAL,'A','S','D','F','G','H','J','K','L',VK_OEM_1,VK_OEM_7 };
        std::wstring labelsRow4[] = {
L"Caps",L"A",L"S",L"D",L"F",L"G",L"H",L"J",L"K",L"L",L";",L"'" };
        for (int i = 0; i < 12; ++i) {
            int keyW = (vkRow4[i] == VK_CAPITAL) ? int(1.75 * w) : w;
            keys[vkRow4[i]] = { {x, y, x + keyW, y + h}, labelsRow4[i], 0, false,
std::chrono::steady_clock::now() };
            x += keyW + gap;
        }
        keys[-1] = { {x, y, keys[VK_F12].rect.right, y + h}, L"Enter", 0, false,
std::chrono::steady_clock::now() };
    }
    y += h + gap;

    // Ряд 5
    x = x0;
    {
        int vkRow5[] = {
VK_LSHIFT,'Z','X','C','V','B','N','M',VK_OEM_COMMA,VK_OEM_PERIOD,VK_OEM_2,VK_RSHIFT };

        std::wstring labelsRow5[] = {
L"LShift",L"Z",L"X",L"C",L"V",L"B",L"N",L"M",L",",L".",L"/",L"RShift" };
        for (int i = 0; i < 12; ++i) {
            int keyW;
            if (vkRow5[i] == VK_LSHIFT) keyW = int(2.25 * w);
            else if (vkRow5[i] == VK_RSHIFT) {
                int rightBorder = keys[VK_F12].rect.right;
                keyW = rightBorder - x;
            }
            else keyW = w;
            keys[vkRow5[i]] = { {x, y, x + keyW, y + h}, labelsRow5[i], 0, false,
std::chrono::steady_clock::now() };
            x += keyW + gap;
        }
    }
    y += h + gap;

    // Ряд 6
    x = x0;
    y = y0 + 5 * (h + gap);
    {
        int vkRow6[] = { VK_LCONTROL, VK_LWIN, VK_LMENU, VK_SPACE, VK_RMENU,
VK_RWIN, VK_APPS, VK_RCONTROL };
        std::wstring labelsRow6[] = { L"Ctrl", L"Win", L"Alt", L"Space", L"Alt", L"Win", L"Menu", L"Ctrl" };
        keys[VK_LCONTROL] = { {x, y, x + w, y + h}, L"Ctrl", 0, false,
std::chrono::steady_clock::now() };
        x += w + gap;
        keys[VK_LWIN] = { {x, y, x + w, y + h}, L"Win", 0, false, std::chrono::steady_clock::now() };
        x += w + gap;
        keys[VK_LMENU] = { {x, y, x + w, y + h}, L"Alt", 0, false,
std::chrono::steady_clock::now() };
        x += w + gap;

        int rightStart = keys[VK_BACK].rect.right - (4 * w + 3 * gap);
        keys[VK_RMENU] = { {rightStart, y, rightStart + w, y + h}, L"Alt", 0, false,
std::chrono::steady_clock::now() };
        rightStart += w + gap;
        keys[VK_RWIN] = { {rightStart, y, rightStart + w, y + h}, L"Win", 0, false,
std::chrono::steady_clock::now() };
        rightStart += w + gap;
        keys[VK_APPS] = { {rightStart, y, rightStart + w, y + h}, L"Menu", 0, false,
std::chrono::steady_clock::now() };
        rightStart += w + gap;
        keys[VK_RCONTROL] = { {rightStart, y, rightStart + w, y + h}, L"Ctrl", 0, false,
std::chrono::steady_clock::now() };

        int spaceX = keys[VK_LMENU].rect.right + gap;
        int spaceW = keys[VK_RMENU].rect.left - gap - spaceX;
        keys[VK_SPACE] = { {spaceX, y, spaceX + spaceW, y + h}, L"Space", 0, false,
std::chrono::steady_clock::now() };
    }

    // Вспомогательный блок
    int assistX = x0 + 15 * (w + gap) + (w + gap);
    int assistY = y0;

    int vkTop[] = { VK_SNAPSHOT, VK_SCROLL, VK_PAUSE };
    std::wstring labelsTop[] = { L"PrtSc", L"ScrLk", L"Pause" };
    for (int i = 0; i < 3; ++i) {
        int ax = assistX + i * (w + gap);
        keys[vkTop[i]] = { {ax, assistY, ax + w, assistY + h}, labelsTop[i], 0, false,
std::chrono::steady_clock::now() };
    }
    assistY += h + gap;

    int vkEdit[] = { VK_INSERT, VK_HOME, VK_PRIOR, VK_DELETE, VK_END, VK_NEXT };
    std::wstring labelsEdit[] = { L"Ins", L"Home", L"PgUp", L"Del", L"End", L"PgDn" };
    for (int i = 0; i < 6; ++i) {
        int row = i / 3;
        int col = i % 3;
        int ax = assistX + col * (w + gap);
        int ay = assistY + row * (h + gap);
        keys[vkEdit[i]] = { {ax, ay, ax + w, ay + h}, labelsEdit[i], 0, false,
std::chrono::steady_clock::now() };
    }

    int arrowBaseX = assistX + (w + gap);
    int arrowBaseY = assistY + 3 * (h + gap);

    keys[VK_UP] = { {arrowBaseX, arrowBaseY, arrowBaseX + w, arrowBaseY + h}, L"↑", 0,
false, std::chrono::steady_clock::now() };
    keys[VK_LEFT] = { {arrowBaseX - (w + gap), arrowBaseY + h + gap, arrowBaseX - (w + gap) + w, arrowBaseY + 2 * h + gap}, L"←", 0, false, std::chrono::steady_clock::now() };
    keys[VK_DOWN] = { {arrowBaseX, arrowBaseY + h + gap, arrowBaseX + w, arrowBaseY + 2 * h + gap}, L"↓", 0, false, std::chrono::steady_clock::now() };
    keys[VK_RIGHT] = { {arrowBaseX + (w + gap), arrowBaseY + h + gap, arrowBaseX + 2 * w + gap, arrowBaseY + 2 * h + gap}, L"→", 0, false, std::chrono::steady_clock::now() };

    int numX = assistX + 4 * (w + gap);
    int numY = y0;
    int keyH = h;

    keys[VK_NUMLOCK] = { {numX, numY, numX + w, numY + keyH}, L"Num", 0, false, std::chrono::steady_clock::now() };

    keys[VK_DIVIDE] = { {numX + w + gap, numY, numX + 2 * w + gap, numY + keyH}, L"/",
0, false, std::chrono::steady_clock::now() };
    keys[VK_MULTIPLY] = { {numX + 2 * (w + gap), numY, numX + 3 * w + 2 * gap, numY + keyH}, L"*", 0, false, std::chrono::steady_clock::now() };
    keys[VK_SUBTRACT] = { {numX + 3 * (w + gap), numY, numX + 4 * w + 3 * gap, numY + keyH}, L"-", 0, false, std::chrono::steady_clock::now() };

    numY += keyH + gap;
    keys[VK_NUMPAD7] = { {numX, numY, numX + w, numY + keyH}, L"7", 0, false, std::chrono::steady_clock::now() };
    keys[VK_NUMPAD8] = { {numX + w + gap, numY, numX + 2 * w + gap, numY + keyH}, L"8", 0, false, std::chrono::steady_clock::now() };
    keys[VK_NUMPAD9] = { {numX + 2 * (w + gap), numY, numX + 3 * w + 2 * gap, numY + keyH}, L"9", 0, false, std::chrono::steady_clock::now() };
    keys[VK_ADD] = { {numX + 3 * (w + gap), numY, numX + 4 * w + 3 * gap, numY + 2 * keyH + gap}, L"+", 0, false, std::chrono::steady_clock::now() };

    numY += keyH + gap;
    keys[VK_NUMPAD4] = { {numX, numY, numX + w, numY + keyH}, L"4", 0, false, std::chrono::steady_clock::now() };
    keys[VK_NUMPAD5] = { {numX + w + gap, numY, numX + 2 * w + gap, numY + keyH}, L"5", 0, false, std::chrono::steady_clock::now() };
    keys[VK_NUMPAD6] = { {numX + 2 * (w + gap), numY, numX + 3 * w + 2 * gap, numY + keyH}, L"6", 0, false, std::chrono::steady_clock::now() };

    numY += keyH + gap;
    keys[VK_NUMPAD1] = { {numX, numY, numX + w, numY + keyH}, L"1", 0, false, std::chrono::steady_clock::now() };
    keys[VK_NUMPAD2] = { {numX + w + gap, numY, numX + 2 * w + gap, numY + keyH}, L"2", 0, false, std::chrono::steady_clock::now() };
    keys[VK_NUMPAD3] = { {numX + 2 * (w + gap), numY, numX + 3 * w + 2 * gap, numY + keyH}, L"3", 0, false, std::chrono::steady_clock::now() };
    keys[VK_RETURN] = { {numX + 3 * (w + gap), numY, numX + 4 * w + 3 * gap, numY + 2 * keyH + gap}, L"Enter", 0, false, std::chrono::steady_clock::now() };

    numY += keyH + gap;
    keys[VK_NUMPAD0] = { {numX, numY, numX + 2 * w + gap, numY + keyH}, L"0", 0, false, std::chrono::steady_clock::now() };
    keys[VK_DECIMAL] = { {numX + 2 * (w + gap), numY, numX + 3 * w + 2 * gap, numY + keyH}, L".", 0, false, std::chrono::steady_clock::now() };

    LeaveCriticalSection(&g_cs);
}

// === Обработка окна ===
LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    switch (uMsg) {
    case WM_SIZE: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        InitKeyboardLayout(rc);
        InvalidateRect(hwnd, NULL, TRUE);
        break;
    }

    case WM_TIMER:
        if (wParam == TIMER_RENDER) {
            InvalidateRect(hwnd, NULL, FALSE);
        }
        else if (wParam == TIMER_SAVE) {
            SaveStatsToFile();
            SaveConfig();
        }
        else if (wParam == TIMER_DAILY) {
            std::wstring today = NowDateStr();
            if (today != g_lastSavedDate) {
                ArchiveAndResetCounts();
                OnMonthBoundaryIfNeeded();
                OnYearBoundaryIfNeeded();
            }
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);

        HDC memDC = CreateCompatibleDC(hdc);
        HBITMAP memBM = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
        HGDIOBJ oldBM = SelectObject(memDC, memBM);

        FillRect(memDC, &rc, (HBRUSH)(COLOR_WINDOW + 1));
        DrawKeyboard(memDC);

        BitBlt(hdc, 0, 0, rc.right, rc.bottom, memDC, 0, 0, SRCCOPY);

        SelectObject(memDC, oldBM);
        DeleteObject(memBM);
        DeleteDC(memDC);

        EndPaint(hwnd, &ps);
        break;
    }
    case WM_LBUTTONDOWN: {
        int x = LOWORD(lParam);
        int y = HIWORD(lParam);
        if (PtInRect2(g_returnBtnRect, x, y)) {
            g_viewMode = VM_NOW;
            SaveConfig();
            InvalidateRect(hwnd, &g_titleRect, TRUE);
            break;
        }
        if (PtInRect2(g_appPrevRect, x, y)) {
            if (g_viewMode == VM_APP) {
                SwitchAppView(false);
                RECT region = g_titleRect;
                region.right = g_appNextRect.right;
                InvalidateRect(hwnd, &region, TRUE);
            }
            else {
                if (g_viewMode == VM_NOW) g_viewMode = VM_ALL;
                else if (g_viewMode == VM_MONTH) g_viewMode = VM_NOW;
                else if (g_viewMode == VM_YEAR) g_viewMode = VM_MONTH;
                else if (g_viewMode == VM_ALL) g_viewMode = VM_YEAR;
                SaveConfig();
                RECT region = g_titleRect;
                region.right = g_appNextRect.right;
                InvalidateRect(hwnd, &region, TRUE);
            }
            break;
        }
        if (PtInRect2(g_appNextRect, x, y)) {
            if (g_viewMode == VM_APP) {
                SwitchAppView(true);
                RECT region = g_titleRect;
                region.right = g_appNextRect.right;
                InvalidateRect(hwnd, &region, TRUE);
            }
            else {
                if (g_viewMode == VM_NOW) g_viewMode = VM_MONTH;
                else if (g_viewMode == VM_MONTH) g_viewMode = VM_YEAR;
                else if (g_viewMode == VM_YEAR) g_viewMode = VM_ALL;
                else if (g_viewMode == VM_ALL) g_viewMode = VM_NOW;
                SaveConfig();
                RECT region = g_titleRect;
                region.right = g_appNextRect.right;
                InvalidateRect(hwnd, &region, TRUE);
            }
            break;
        }
        break;
    }
    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        wcscpy_s(nid.szTip, L"KeyStatsTracker (в трее) - ПКМ для меню");
        Shell_NotifyIconW(NIM_MODIFY, &nid);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_RENDER);
        KillTimer(hwnd, TIMER_SAVE);
        KillTimer(hwnd, TIMER_DAILY);
        PostQuitMessage(0);
        break;
    case WM_TRAY:
        if (lParam == WM_RBUTTONUP) {
            ShowTrayMenu(hwnd);
        }
        break;
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == 1001) {
            ShowWindow(hwnd, SW_SHOW);
            SetForegroundWindow(hwnd);
        }
        else if (id == 1002) {
            RemoveTrayIcon();
            SaveStatsToFile();
            SaveConfig();
            if (hHook) { UnhookWindowsHookEx(hHook); hHook = NULL; }
            PostQuitMessage(0);
        }
        else if (id == IDM_SETTINGS) {
            ShowSettingsDialog(hwnd);
        }
        else if (id == IDM_STATS_NOW) {
            g_viewMode = VM_NOW;
            SaveConfig();
        }
        else if (id == IDM_STATS_MONTH) {
            g_viewMode = VM_MONTH;
            SaveConfig();
        }
        else if (id == IDM_STATS_YEAR) {
            g_viewMode = VM_YEAR;
            SaveConfig();
        }
        else if (id == IDM_STATS_ALL) {
            g_viewMode = VM_ALL;
            SaveConfig();
        }
        else if (id == IDM_STATS_APPS) {
            ShowAppsStatsWindow(hwnd);
        }
        else if (id == IDM_OPEN_ARCHIVE) {
            EnsureDir(g_archiveRootDir);
            ShellExecuteW(NULL, L"explore", g_archiveRootDir.c_str(), NULL, NULL, SW_SHOW);
        }
        InvalidateRect(hwnd, &g_titleRect, TRUE);
        break;
    }
    default:
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }
    return 0;
}

// === Хук клавиатуры ===
LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        KBDLLHOOKSTRUCT* p = (KBDLLHOOKSTRUCT*)lParam;
        int vk = (int)p->vkCode;
        int keyIndex = vk;
        if (vk == VK_RETURN && p->scanCode == 0x1C) keyIndex = -1;

        EnterCriticalSection(&g_cs);
        auto it = keys.find(keyIndex);
        if (it != keys.end()) {
            KeyInfo& key = it->second;
            if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
                if (!key.pressed) {
                    key.count++;
                    key.pressed = true;
                    key.lastPressTime = std::chrono::steady_clock::now();
                }
            }
            else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
                key.pressed = false;
                key.lastPressTime = std::chrono::steady_clock::now();
            }

            HWND hwnd = FindWindow(L"KeyStatsTrackerWindow", L"KeyStatsTracker");
            if (hwnd) {

                InvalidateRect(hwnd, &key.rect, FALSE);

                RECT totalRect;
                int padding = 5;
                int numX = keys[VK_NUMPAD0].rect.left;
                int numY = keys[VK_NUMPAD0].rect.bottom + 10;
                int numWidth = keys[VK_NUMPAD3].rect.right - keys[VK_NUMPAD0].rect.left + 2 * padding;
                int numHeight = 40;
                totalRect = { numX, numY, numX + numWidth, numY + numHeight };
                InvalidateRect(hwnd, &totalRect, FALSE);
            }
        }
        LeaveCriticalSection(&g_cs);

        // Запись статистики по приложению (если включено)
        if (g_enableAppTracking && (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)) {
            HWND fg = GetForegroundWindow();
            if (fg) {
                DWORD pid = 0;
                GetWindowThreadProcessId(fg, &pid);
                if (pid) {
                    HANDLE hProc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
                    if (hProc) {
                        wchar_t procPath[MAX_PATH] = L"";
                        if (GetModuleFileNameExW(hProc, NULL, procPath, MAX_PATH)) {
                            std::filesystem::path p(procPath);
                            std::wstring procName = p.filename().wstring();

                            RecordAppKeyPress(procName, vk);
                        }
                        CloseHandle(hProc);
                    }
                }
            }
        }
    }
    return CallNextHookEx(hHook, nCode, wParam, lParam);
}



