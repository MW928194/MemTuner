// ============================================================================
//  MemTuner  ——  Windows 轻量内存守护进程
// ----------------------------------------------------------------------------
//  · 纯 Win32 API 实现，零第三方依赖，可静态编译为单个绿色 exe
//  · 无任何网络请求，完全离线运行
//  · 实时监控、全局热键与托盘后台模式
//  · 按配置文件设定的间隔检测物理内存使用率，超过阈值自动执行内存回收
//
//  原创声明：MemTuner 由梦泽没有睡着（MW928194）主导开发和维护。
//  早期版本由 WorkBuddy 辅助生成，后续开发使用了 AI 编程工具。
//  原许可：可自由修改使用。署名不代表第三方版本获得官方认可。
//  运行项目根目录的 build.bat 嵌入版本资源并构建单文件程序。
// ============================================================================

#define MT_VERSION "1.2.1"
#define MT_FILE_VERSION 1,2,1,0
#define MT_AUTHOR "梦泽没有睡着（MW928194）"
#define MT_COPYRIGHT "Copyright © 2026 梦泽没有睡着（MW928194）"
#define MT_HOME "https://github.com/MW928194/MemTuner"

// 同一个文件分别由 windres 和 C++ 编译器处理，避免另维护一份资源文件。
#ifdef RC_INVOKED
1 VERSIONINFO
 FILEVERSION MT_FILE_VERSION
 PRODUCTVERSION MT_FILE_VERSION
 FILEFLAGSMASK 0x3fL
 FILEFLAGS 0x0L
 FILEOS 0x40004L
 FILETYPE 0x1L
 FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "080404B0"
        BEGIN
            VALUE "CompanyName", MT_AUTHOR
            VALUE "FileDescription", "MemTuner 轻量内存监控与清理工具"
            VALUE "FileVersion", MT_VERSION
            VALUE "InternalName", "MemTuner"
            VALUE "LegalCopyright", MT_COPYRIGHT
            VALUE "OriginalFilename", "MemTuner.exe"
            VALUE "ProductName", "MemTuner"
            VALUE "ProductVersion", MT_VERSION
            VALUE "Comments", MT_HOME
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x0804, 1200
    END
END
#else

#define MT_WIDEN_(x) L##x
#define MT_WIDEN(x) MT_WIDEN_(x)
#define MT_CREDIT L"MemTuner v" MT_WIDEN(MT_VERSION) L"    开发者 " MT_WIDEN(MT_AUTHOR) L"\n" \
                  L"官方项目 " MT_WIDEN(MT_HOME) L"\n"

#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#define _CRT_SECURE_NO_WARNINGS
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <string>
#include <vector>
#include <utility>

// ============================================================================
//  常量
// ============================================================================
static const wchar_t* APP_NAME   = L"MemTuner";
static const wchar_t* WND_CLASS  = L"MemTuner.HiddenWindow.1";
static const wchar_t* MUTEX_NAME = L"Local\\MemTuner_SingleInstance_Mutex";
static const wchar_t* RUN_KEY    = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* RUN_VALUE  = L"MemTuner";

#define WM_TRAYICON  (WM_APP + 1)
#define IDT_CHECK    1
#define IDT_ICON     2
#define IDT_BOOT     3
#define IDT_SCHED    4

enum MenuId {
    IDM_STATUS = 2001,
    IDM_OPT_NOW,
    IDM_ELEVATE,
    IDM_PAUSE,
    IDM_OPEN_CFG,
    IDM_RELOAD_CFG,
    IDM_AUTOSTART,
    IDM_TASKSTART,
    IDM_ABOUT,
    IDM_MONITOR, IDM_STANDBY,
    IDM_EXIT
};

// 策略枚举
enum Strategy { STRAT_GENTLE = 0, STRAT_BALANCED = 1, STRAT_AGGRESSIVE = 2, STRAT_DEEP = 3 };
#include <process.h>
#include <atomic>
#include <algorithm>
#include <mutex>

// ============================================================================
//  配置
// ============================================================================
struct Config {
    int  checkIntervalSec   = 300;    // 检测间隔（秒）
    int  thresholdPct       = 80;     // 触发优化的使用率阈值（%）
    int  recoverTargetPct   = 65;     // 期望回落目标（%）
    int  cooldownSec        = 600;    // 两次优化之间的最小间隔（秒）
    int  firstDelaySec      = 30;     // 启动后首次检测延迟（秒）

    int  strategy           = STRAT_AGGRESSIVE;
    int  minWorkingSetMB    = 10;     // 只处理工作集大于该值的进程
    bool trimWorkingSets    = true;
    bool purgeStandbyList   = true;
    bool clearFileCache     = false;
    bool trimShellProcesses = true;   // 是否也修剪 explorer / dwm 等外壳进程
    bool kernelTrimAll      = true;   // 内核级一次性清空全部工作集（需管理员）
    bool flushModified      = true;   // 把"已修改页"写回磁盘——实测单项释放量最大
    bool escalateIfNotEnough = true;
    // 升级轮的"补刀"：一轮跑到最后仍会留下约 2.6 GB 已修改页——第 4 步的写回跑在第 5 步
    // 清待机之前，而清空待机列表本身会产生新的脏页，这批没人回收。开启后在升级轮末尾
    // 静置几秒让脏页沉淀，再写回一次、再清一次待机，专门收掉这一块。
    // 默认关闭：这是待实测的改动，先不改变所有人的行为。
    bool escalateTopUp         = false; // 升级轮末尾是否做"静置 → 写回 → 清待机"补刀
    int  escalateTopUpSettleSec = 3;    // 补刀前的静置秒数（让脏页沉淀）
    bool selfTrim           = true;   // 每轮检测后给自己瘦身，常驻占用压到 1~2MB

    std::wstring shortcut = L"Ctrl+Alt+Shift+M";
    bool standbyKey = false;
    bool enableTray         = true;
    bool showBalloon        = false;
    bool autoInstallRunKey  = false;   // 首次运行时自动写入开机启动项

    // 开机后立即执行一次清理
    bool bootCleanEnabled   = false;   // 开机（程序启动）后自动做一次清理
    int  bootCleanDelaySec  = 90;     // 启动后等待多少秒再清理（避开开机高峰）

    // 定时检查与自动清理策略
    // 默认关闭：新增的周期性行为不应对老用户静默生效。
    bool schedCleanEnabled  = false;  // 是否启用定时自动清理
    int  schedCleanMin      = 60;     // 定时清理间隔（分钟）
    bool ScheduledRespectCooldown = true;
    int ScheduledMinMemoryPercent = 60;
    bool AdaptiveCleaning = false;
    bool ProtectForegroundProcess = false;
    bool gameGuard = true;
    bool DeferWhenFullscreen = true;
    int EmergencyMemoryPercent = 95;
    bool MonitorRecovery = true;

    // 累计统计持久化：把累计轮次/释放量写到 MemTuner.stats，跨重启累计
    bool persistStats       = true;

    // 托盘图标外观（参考 Mem Reduct：图标上直接显示内存占用百分比）
    bool showPercentOnIcon  = true;   // true=图标显示百分比数字；false=旧的内存条图形
    int  iconRefreshSec     = 5;      // 图标数字刷新间隔（秒）
    int  iconWarnPct        = 60;     // 背景由绿转橙的使用率
    int  iconDangerPct      = 85;     // 背景由橙转红的使用率

    bool logEnabled         = true;
    int  logMaxKB           = 1024;
    std::wstring logFileName = L"MemTuner.log";

    std::vector<std::wstring> excludes;       // 绝对保护：任何时候都不动
    std::vector<std::wstring> shellProcs;     // 外壳进程：仅在开启外壳修剪时处理
    std::wstring strategyText = L"balanced";
};

static Config g_cfg;

// ============================================================================
//  全局状态
// ============================================================================
static HINSTANCE   g_hInst        = NULL;
static HWND        g_hWnd         = NULL;
static HICON       g_hSmallIcon   = NULL;
static UINT        g_wmTaskbarCreated = 0;
static bool        g_inTray       = false;
static bool        g_paused       = false;
static bool        g_firstCheckDone = false;
static int         g_lastPct      = -1;
static ULONGLONG   g_lastOptTick  = 0;
static std::atomic<int> g_totalOpts{0};
static int         g_iniSupplemented = 0;   // 本次启动自动补充到 ini 的新配置项数
static std::wstring g_exePath, g_exeDir, g_iniPath, g_logPath;

// --- 累计统计（持久化到 MemTuner.stats，跨重启累计）---
// 单独一个文件，不写进 ini：ini 是用户手改的配置，统计是程序自己写的数据，
// 混在一起容易出现"用户手改的注释被程序覆盖"或"统计写坏导致配置读不出"的连锁故障。
struct StatsDay {
    std::wstring       day;        // YYYY-MM-DD
    unsigned long long rounds  = 0;
    long long          freedMB = 0;
};
struct StatsData {
    unsigned long long totalRounds    = 0;   // 累计优化轮次
    unsigned long long totalEscalated = 0;   // 累计升级轮次
    long long          totalFreedMB   = 0;   // 累计净释放（MB，可为正）
    long long          maxFreedMB     = 0;   // 单轮最高净释放
    std::wstring       firstDay;             // 首次记录的日期
    StatsDay           days[7];              // 最近 7 天，days[0] 最新
    int                dayCount       = 0;
};
static StatsData    g_stats;
static std::wstring g_statsPath;

// 命令行模式下的控制台
static bool g_ownConsole = false;

// 前置声明
static void ShowTrayBalloon(const wchar_t* text);
static void RefreshIcon(int pct, bool force = false);

// --- 绝对保护名单：内核与关键系统进程，任何时候都不修剪 ---
static const wchar_t* kCoreExcludes[] = {
    L"system", L"idle", L"memcompression", L"registry", L"secure system",
    L"smss.exe", L"csrss.exe", L"wininit.exe", L"services.exe",
    L"lsass.exe", L"winlogon.exe", L"fontdrvhost.exe",
    L"memtuner.exe"
};

// --- 外壳与常驻应用名单 ---
// 实测：这些进程常常各占数十到数百 MB 工作集，是否修剪它们直接决定清理量的大小。
// 代价是资源管理器 / 任务栏 / 搜索在被修剪后需要短暂重新载入（通常几百毫秒内自愈）。
// 把 TrimShellProcesses 设为 false 即可让它们免于处理。
static const wchar_t* kDefaultShellProcs[] = {
    L"dwm.exe", L"explorer.exe", L"audiodg.exe",
    L"searchindexer.exe", L"searchapp.exe", L"searchhost.exe",
    L"startmenuexperiencehost.exe", L"shellexperiencehost.exe",
    L"textinputhost.exe", L"ctfmon.exe", L"runtimebroker.exe",
    L"applicationframehost.exe", L"dllhost.exe", L"widgets.exe",
    L"msmpeng.exe", L"nissrv.exe", L"securityhealthservice.exe",
    L"securityhealthsystray.exe",
    L"phoneexperiencehost.exe", L"yourphone.exe"
};

// ============================================================================
//  小工具
// ============================================================================
static std::wstring Utf8ToW(const std::string& s)
{
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::string WToUtf8(const std::wstring& w)
{
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

static std::wstring ToLowerW(const std::wstring& s)
{
    std::wstring r = s;
    for (size_t i = 0; i < r.size(); ++i) r[i] = (wchar_t)towlower(r[i]);
    return r;
}

static void TrimW(std::wstring& s)
{
    const wchar_t* ws = L" \t\r\n";
    size_t b = s.find_first_not_of(ws);
    size_t e = s.find_last_not_of(ws);
    if (b == std::wstring::npos) { s.clear(); return; }
    s = s.substr(b, e - b + 1);
}

static void TrimA(std::string& s)
{
    const char* ws = " \t\r\n";
    size_t b = s.find_first_not_of(ws);
    size_t e = s.find_last_not_of(ws);
    if (b == std::string::npos) { s.clear(); return; }
    s = s.substr(b, e - b + 1);
}

static int ClampInt(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static std::string ReadWholeFileA(const std::wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return std::string();

    LARGE_INTEGER li;
    li.QuadPart = 0;
    GetFileSizeEx(h, &li);
    if (li.QuadPart > 4 * 1024 * 1024) li.QuadPart = 4 * 1024 * 1024;   // 上限 4MB

    std::string s;
    s.resize((size_t)li.QuadPart);
    DWORD rd = 0;
    if (!s.empty()) {
        if (!ReadFile(h, &s[0], (DWORD)s.size(), &rd, NULL)) rd = 0;
    }
    s.resize(rd);
    CloseHandle(h);

    // 去掉 UTF-8 BOM
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF &&
        (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF)
        s.erase(0, 3);

    return s;
}

static bool WriteWholeFileU8(const std::wstring& path, const std::wstring& text)
{
    std::string u8 = WToUtf8(text);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = WriteFile(h, u8.data(), (DWORD)u8.size(), &wr, NULL) && wr == u8.size();
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    return ok;
}

// ============================================================================
//  日志
// ============================================================================
static void RotateLogIfNeeded()
{
    if (g_cfg.logMaxKB <= 0) return;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &fad)) return;
    ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    if (sz > (ULONGLONG)g_cfg.logMaxKB * 1024ULL) {
        std::wstring oldPath = g_logPath + L".1";
        DeleteFileW(oldPath.c_str());
        MoveFileW(g_logPath.c_str(), oldPath.c_str());
    }
}

static void LogLine(const wchar_t* fmt, ...)
{
    if (!g_cfg.logEnabled) return;
    static std::mutex logMutex;
    std::lock_guard<std::mutex> guard(logMutex);

    wchar_t body[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(body, 1023, fmt, ap);
    va_end(ap);
    body[1023] = L'\0';

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[1200];
    _snwprintf(line, 1199, L"[%04d-%02d-%02d %02d:%02d:%02d] %s\r\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, body);
    line[1199] = L'\0';

    RotateLogIfNeeded();

    bool isNew = (GetFileAttributesW(g_logPath.c_str()) == INVALID_FILE_ATTRIBUTES);

    std::string u8 = WToUtf8(line);
    HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        SetFilePointer(h, 0, NULL, FILE_END);
        DWORD wr = 0;
        if (isNew) {
            const char bom[3] = { (char)0xEF, (char)0xBB, (char)0xBF };
            WriteFile(h, bom, 3, &wr, NULL);
        }
        WriteFile(h, u8.data(), (DWORD)u8.size(), &wr, NULL);
        CloseHandle(h);
    }
}

// ============================================================================
//  INI 解析（极简：忽略节名，按 key 名匹配，大小写不敏感）
// ============================================================================
typedef std::vector<std::pair<std::string, std::string> > KeyValues;

static KeyValues ParseIniText(const std::string& text)
{
    KeyValues kv;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find('\n', pos);
        std::string line = (e == std::string::npos) ? text.substr(pos) : text.substr(pos, e - pos);
        pos = (e == std::string::npos) ? text.size() + 1 : e + 1;

        TrimA(line);
        if (line.empty()) continue;
        if (line[0] == ';' || line[0] == '#' || line[0] == '[') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        TrimA(k);
        TrimA(v);
        for (size_t i = 0; i < k.size(); ++i) k[i] = (char)tolower((unsigned char)k[i]);
        kv.push_back(std::make_pair(k, v));
    }
    return kv;
}

static const std::string* FindKv(const KeyValues& kv, const char* key)
{
    for (size_t i = 0; i < kv.size(); ++i)
        if (kv[i].first == key) return &kv[i].second;
    return NULL;
}

static int GetIntKv(const KeyValues& kv, const char* key, int def)
{
    const std::string* v = FindKv(kv, key);
    if (!v || v->empty()) return def;
    return atoi(v->c_str());
}

static bool GetBoolKv(const KeyValues& kv, const char* key, bool def)
{
    const std::string* v = FindKv(kv, key);
    if (!v || v->empty()) return def;
    std::string s = *v;
    for (size_t i = 0; i < s.size(); ++i) s[i] = (char)tolower((unsigned char)s[i]);
    if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
    if (s == "0" || s == "false" || s == "no" || s == "off") return false;
    if (s == "\xe6\x98\xaf" || s == "\xe5\xbc\x80") return true;    // 是 / 开
    if (s == "\xe5\x90\xa6" || s == "\xe5\x85\xb3") return false;   // 否 / 关
    return def;
}

static std::wstring GetStrKv(const KeyValues& kv, const char* key, const wchar_t* def)
{
    const std::string* v = FindKv(kv, key);
    if (!v || v->empty()) return std::wstring(def);
    return Utf8ToW(*v);
}

// ============================================================================
//  配置文件
// ============================================================================
static const wchar_t* kDefaultIniText =
L"\xFEFF"
L"; ============================================================\r\n"
L";  MemTuner 配置文件\r\n"
L";  修改后可在托盘图标右键菜单选择「重新加载配置」，无需重启程序\r\n"
L";  布尔值写法：1/0  或  true/false  或  yes/no\r\n"
L"; ============================================================\r\n"
L"\r\n"
L"[检测]\r\n"
L"; 检测间隔（秒）。默认 300 = 每 5 分钟检查一次\r\n"
L"CheckIntervalSeconds = 300\r\n"
L"\r\n"
L"; 内存使用率阈值（%）。达到或超过该值即触发优化\r\n"
L"MemoryThresholdPercent = 80\r\n"
L"\r\n"
L"; 期望回落目标（%）。仅用于判断优化是否奏效，以及决定是否升级策略\r\n"
L"RecoveryTargetPercent = 65\r\n"
L"\r\n"
L"; 冷却时间（秒）。一次优化后，至少间隔这么久才会再次优化\r\n"
L"CooldownSeconds = 600\r\n"
L"\r\n"
L"; 程序启动后延迟多久做首次检测（秒），避免干扰开机过程\r\n"
L"FirstCheckDelaySeconds = 30\r\n"
L"\r\n"
L"[优化]\r\n"
L"; 优化策略，从轻到重：\r\n"
L";   gentle      只修剪进程工作集，最温和\r\n"
L";   balanced    修剪工作集 + 写回已修改页 + 清低优先级待机列表\r\n"
L";   aggressive  再加内核级“一次清空全部工作集”+ 清空整个待机列表（默认）\r\n"
L";   deep        aggressive 再加系统文件缓存清理，效果最猛\r\n"
L"; 提示：待机列表/内核命令只有在管理员权限下才真正生效，\r\n"
L";       详见 README 的“关于管理员权限”一节。\r\n"
L"Strategy = aggressive\r\n"
L"\r\n"
L"; 只对工作集大于该值（MB）的进程执行修剪，避免打搅小进程\r\n"
L"; 调小可以让更多中等进程参与，清理量略增；调大则只处理大块头\r\n"
L"MinProcessWorkingSetMB = 10\r\n"
L"\r\n"
L"; 是否修剪各进程工作集（把闲置物理页交还给系统）—— 核心开关\r\n"
L"TrimWorkingSets = true\r\n"
L"\r\n"
L"; 【影响清理量最大的选项之一】是否也修剪资源管理器/任务栏/搜索等外壳进程。\r\n"
L"; 关闭后单次清理量会明显变小；开启时任务栏可能在清理瞬间重新载入一次（很快自愈）\r\n"
L"TrimShellProcesses = true\r\n"
L"\r\n"
L"; 【实测单项效果最强】把“已修改页”写回磁盘后释放，单步可释放上 GB 内存\r\n"
L"; 代价是有一些磁盘写入，机械硬盘上建议关闭\r\n"
L"FlushModifiedPages = true\r\n"
L"\r\n"
L"; 用内核接口一次性清空全部进程工作集。管理员下能覆盖普通方式打不开的受保护进程\r\n"
L"KernelTrimAllWorkingSets = true\r\n"
L"\r\n"
L"; 是否清理系统待机内存列表（管理员下才能真正生效）\r\n"
L"PurgeStandbyList = true\r\n"
L"\r\n"
L"; 是否清理系统文件缓存（需管理员；清理后短时间内读取大文件会变慢）\r\n"
L"ClearFileCache = false\r\n"
L"\r\n"
L"; 若一轮优化后仍未降到目标值，是否自动升级为更强力策略再试一次\r\n"
L"EscalateIfNotEnough = true\r\n"
L"\r\n"
L"; 【升级补刀】在升级轮末尾再补一次：静置 -> 写回已修改页 -> 清空待机列表。\r\n"
L"; 一轮跑完后仍会留下 GB 级的已修改页（清空待机列表本身会新产生脏页），这一步专门收掉它。\r\n"
L"; 默认关闭；开启后升级轮会多花几秒，并多一次磁盘写入。\r\n"
L"EscalateTopUp = false\r\n"
L"\r\n"
L"; 补刀前的静置秒数，让脏页沉淀下来；0 表示不等待。建议 2~10\r\n"
L"EscalateTopUpSettleSeconds = 3\r\n"
L"\r\n"
L"; 每轮检测结束后给本程序自己做一次工作集瘦身，把常驻内存压到 1~2MB\r\n"
L"; 若发现托盘子菜单首次点开有轻微延迟，可改为 false\r\n"
L"SelfTrim = true\r\n"
L"\r\n"
L"[开机清理]\r\n"
L"; 程序启动（含开机自启）后是否立即自动执行一次内存清理\r\n"
L"BootCleanOnStart = false\r\n"
L"\r\n"
L"; 启动后等待多少秒再清理。建议 60~180，避开开机时各程序争抢内存的高峰\r\n"
L"BootCleanDelaySeconds = 90\r\n"
L"\r\n"
L"[定时清理]\r\n"
L"; 周期检查，默认遵守冷却期和最低占用率\r\n"
L"; 与上面的开机清理、以及按阈值触发的自动优化相互独立；默认关闭\r\n"
L"ScheduledCleanEnabled = false\r\n"
L"\r\n"
L"; 定时清理的间隔（分钟）。建议 30~180；设得太短会反复打断前台程序\r\n"
L"; 托盘菜单里的「暂停自动监控」也会一并暂停本项\r\n"
L"ScheduledCleanIntervalMinutes = 60\r\n"
L"; 定时任务遵守常驻实例冷却期\r\n"
L"ScheduledRespectCooldown = true\r\n"
L"; 定时清理最低占用率，0 禁用限制\r\n"
L"ScheduledMinMemoryPercent = 60\r\n"
L"; 自动和定时清理按压力分级，保留原策略作为上限\r\n"
L"AdaptiveCleaning = false\r\n"
L"; 自动清理保护前台进程，跳过全局工作集修剪\r\n"
L"ProtectForegroundProcess = false\r\n"
L"; 全屏期间跳过本次自动清理\r\n"
L"DeferWhenFullscreen = true\r\n"
L"; 游戏保护：全屏时暂停图表和进程榜。常规热键与紧急自动清理只修剪后台非外壳进程。\r\n"
L"GameGuard = true\r\n"
L"; 达到此占用率解除全屏和前台保护\r\n"
L"EmergencyMemoryPercent = 95\r\n"
L"; 记录清理后 1、5、10 分钟内存变化\r\n"
L"MonitorRecovery = true\r\n"
L"\r\n"
L"; 绝对不参与优化的进程名，英文逗号分隔（不区分大小写）\r\n"
L"; 这里是内核与关键系统进程，动了会导致系统不稳定，一般无需修改\r\n"
L"ExcludeProcesses = System, Idle, MemCompression, Registry, smss.exe, csrss.exe, wininit.exe, services.exe, lsass.exe, winlogon.exe, fontdrvhost.exe, MemTuner.exe\r\n"
L"\r\n"
L"; 外壳进程名单，仅当 TrimShellProcesses = true 时才会被修剪\r\n"
L"ShellProcesses = dwm.exe, explorer.exe, audiodg.exe, SearchIndexer.exe, SearchApp.exe, SearchHost.exe, StartMenuExperienceHost.exe, ShellExperienceHost.exe, TextInputHost.exe, ctfmon.exe, RuntimeBroker.exe, MsMpEng.exe, NisSrv.exe, SecurityHealthService.exe, PhoneExperienceHost.exe\r\n"
L"\r\n"
L"[界面]\r\n"
L"; 是否显示系统托盘图标（配合 --tray 可无界面运行）\r\n"
L"EnableTrayIcon = true\r\n"
L"\r\n"
L"; 在托盘图标上直接显示内存占用百分比数字，背景色随占用变化（绿 / 橙 / 红）\r\n"
L"; 设为 false 则改回“内存条”图形样式\r\n"
L"ShowPercentOnIcon = true\r\n"
L"\r\n"
L"; 图标上百分比数字的刷新间隔（秒）。1 表示每秒刷新一次\r\n"
L"IconRefreshSeconds = 5\r\n"
L"\r\n"
L"; 图标背景的配色分界点：达到 60% 转橙色，达到 85% 转红色\r\n"
L"IconWarnPercent = 60\r\n"
L"IconDangerPercent = 85\r\n"
L"\r\n"
L"; 优化完成后是否弹出气泡提示\r\n"
L"ShowBalloonTips = false\r\n"
L"; 全局热键：Ctrl 或 Alt 配合字母、数字或 F1-F11，可加 Shift，Off 禁用\r\n"
L"CleanHotkey = Ctrl+Alt+Shift+M\r\n"
L"; true 表示热键只清待机列表（需管理员），false 使用当前优化策略\r\n"
L"HotkeyStandbyOnly = false\r\n"
L"\r\n"
L"; 首次运行时是否自动写入注册表开机启动项（用户级，无需管理员）\r\n"
L"AutoInstallOnFirstRun = false\r\n"
L"\r\n"
L"[日志]\r\n"
L"LogEnabled = true\r\n"
L"LogFileName = MemTuner.log\r\n"
L"; 单个日志文件大小上限（KB），超出后自动轮转为 .1\r\n"
L"LogMaxSizeKB = 1024\r\n"
L"\r\n"
L"[统计]\r\n"
L"; 是否把累计清理量持久化到 exe 同目录的 MemTuner.stats（跨重启累计）\r\n"
L"; 累计轮次 / 净释放 / 单轮峰值 / 近 7 天汇总，可用 MemTuner.exe --status 查看\r\n"
L"; 统计文件损坏时会自动从零重来，不影响清理功能\r\n"
L"PersistStats = true\r\n";

static void InitPaths()
{
    wchar_t buf[MAX_PATH * 2];
    buf[0] = L'\0';
    GetModuleFileNameW(NULL, buf, MAX_PATH * 2);
    g_exePath = buf;
    size_t p = g_exePath.find_last_of(L"\\/");
    g_exeDir = (p == std::wstring::npos) ? L"." : g_exePath.substr(0, p);
    g_iniPath = g_exeDir + L"\\MemTuner.ini";
    g_logPath = g_exeDir + L"\\MemTuner.log";
    g_statsPath = g_exeDir + L"\\MemTuner.stats";
}

// ============================================================================
//  累计统计（持久化到 MemTuner.stats）
// ============================================================================
// 记录累计轮次 / 累计净释放 / 单轮峰值 / 升级次数，以及最近 7 天的按日汇总，
// 跨重启累计。文件是纯 ASCII 行格式（key value），与 ini / log 分开。
// 失败策略：读不出来或格式不对就从零开始、只记一笔日志，绝不影响清理主流程；
// 写失败同样只记日志。统计是锦上添花，不能变成新的崩溃或卡顿来源。
static void StatsToday(wchar_t* out, int cch)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    _snwprintf(out, (size_t)cch - 1, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    out[cch - 1] = L'\0';
}

// 日期与数字都是 ASCII，直接摊宽，不引入额外的编码转换依赖
static std::wstring AsciiToW(const std::string& s)
{
    std::wstring w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) w += (wchar_t)(unsigned char)s[i];
    return w;
}

static bool LoadStats()
{
    g_stats = StatsData();
    if (!g_cfg.persistStats) return true;

    std::string raw = ReadWholeFileA(g_statsPath);
    if (raw.empty()) {
        if (GetFileAttributesW(g_statsPath.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetLastError() == ERROR_FILE_NOT_FOUND) return true;
        LogLine(L"统计文件为空或读取失败，保留原文件");
        return false;
    }

    int badLines = 0;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t e = raw.find('\n', pos);
        std::string line = (e == std::string::npos) ? raw.substr(pos) : raw.substr(pos, e - pos);
        pos = (e == std::string::npos) ? raw.size() + 1 : e + 1;
        TrimA(line);
        if (line.empty()) continue;

        size_t sp = line.find(' ');
        std::string key = (sp == std::string::npos) ? line : line.substr(0, sp);
        std::string val = (sp == std::string::npos) ? std::string() : line.substr(sp + 1);

        if (key == "v1") {
            continue;
        } else if (key == "rounds") {
            g_stats.totalRounds = strtoull(val.c_str(), NULL, 10);
        } else if (key == "escalated") {
            g_stats.totalEscalated = strtoull(val.c_str(), NULL, 10);
        } else if (key == "freed") {
            g_stats.totalFreedMB = strtoll(val.c_str(), NULL, 10);
        } else if (key == "maxfreed") {
            g_stats.maxFreedMB = strtoll(val.c_str(), NULL, 10);
        } else if (key == "firstday") {
            g_stats.firstDay = AsciiToW(val);
        } else if (key == "day") {
            // 格式：day YYYY-MM-DD rounds freed
            size_t a = val.find(' ');
            if (a == std::string::npos) { badLines++; continue; }
            std::string rest = val.substr(a + 1);
            size_t b = rest.find(' ');
            if (b == std::string::npos) { badLines++; continue; }
            if (g_stats.dayCount >= 7) continue;   // 只保留最近 7 天
            StatsDay& d = g_stats.days[g_stats.dayCount++];
            d.day     = AsciiToW(val.substr(0, a));
            d.rounds  = strtoull(rest.substr(0, b).c_str(), NULL, 10);
            d.freedMB = strtoll(rest.substr(b + 1).c_str(), NULL, 10);
        } else {
            badLines++;
        }
    }

    if (badLines > 0)
        LogLine(L"累计统计有 %d 行无法识别，已忽略（%ls）", badLines, g_statsPath.c_str());
    return true;
}

static void SaveStats()
{
    if (!g_cfg.persistStats) return;

    wchar_t buf[320];
    std::wstring out = L"v1\r\n";

    _snwprintf(buf, 319, L"rounds %llu\r\n",   g_stats.totalRounds);    buf[319] = L'\0'; out += buf;
    _snwprintf(buf, 319, L"escalated %llu\r\n", g_stats.totalEscalated); buf[319] = L'\0'; out += buf;
    _snwprintf(buf, 319, L"freed %lld\r\n",    g_stats.totalFreedMB);   buf[319] = L'\0'; out += buf;
    _snwprintf(buf, 319, L"maxfreed %lld\r\n", g_stats.maxFreedMB);     buf[319] = L'\0'; out += buf;
    _snwprintf(buf, 319, L"firstday %ls\r\n",  g_stats.firstDay.c_str()); buf[319] = L'\0'; out += buf;

    for (int i = 0; i < g_stats.dayCount; ++i) {
        _snwprintf(buf, 319, L"day %ls %llu %lld\r\n", g_stats.days[i].day.c_str(),
                   g_stats.days[i].rounds, g_stats.days[i].freedMB);
        buf[319] = L'\0';
        out += buf;
    }

    const auto tmp = g_statsPath + L".tmp";
    if (!WriteWholeFileU8(tmp, out) ||
        !MoveFileExW(tmp.c_str(), g_statsPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        LogLine(L"累计统计写入失败（%ls）—— 本轮数据不会持久化", g_statsPath.c_str());
}

// 每轮优化结束后调用：更新累计值与当天的桶，然后立刻落盘
static void StatsAddRound(long long gainedMB, bool escalated)
{
    if (!g_cfg.persistStats) return;

    wchar_t today[16];
    StatsToday(today, 16);

    if (g_stats.firstDay.empty()) g_stats.firstDay = today;
    g_stats.totalRounds++;
    if (escalated) g_stats.totalEscalated++;
    g_stats.totalFreedMB += gainedMB;
    if (gainedMB > g_stats.maxFreedMB) g_stats.maxFreedMB = gainedMB;

    // 找当天的桶；没有就把最新日期插到 days[0]，并把整体裁到 7 天
    int idx = -1;
    for (int i = 0; i < g_stats.dayCount; ++i) {
        if (g_stats.days[i].day == today) { idx = i; break; }
    }
    if (idx < 0) {
        int last = (g_stats.dayCount < 7) ? g_stats.dayCount : 6;
        for (int i = last; i > 0; --i) g_stats.days[i] = g_stats.days[i - 1];
        g_stats.days[0].day     = today;
        g_stats.days[0].rounds  = 0;
        g_stats.days[0].freedMB = 0;
        if (g_stats.dayCount < 7) g_stats.dayCount++;
        idx = 0;
    }
    g_stats.days[idx].rounds++;
    g_stats.days[idx].freedMB += gainedMB;

    SaveStats();
}

static std::wstring FormatStatsTotal()
{
    if (g_stats.totalRounds == 0) return L"暂无记录";
    long long avg = g_stats.totalFreedMB / (long long)g_stats.totalRounds;
    wchar_t buf[512];
    _snwprintf(buf, 511,
               L"累计 %llu 轮，净释放 %.2f GB（平均 %+lld MB/轮，单轮最高 %+lld MB），升级 %llu 次",
               g_stats.totalRounds, g_stats.totalFreedMB / 1024.0, avg,
               g_stats.maxFreedMB, g_stats.totalEscalated);
    buf[511] = L'\0';
    return buf;
}

static std::wstring FormatStatsToday()
{
    wchar_t today[16];
    StatsToday(today, 16);
    for (int i = 0; i < g_stats.dayCount; ++i) {
        if (g_stats.days[i].day == today) {
            wchar_t buf[256];
            _snwprintf(buf, 255, L"今日 %llu 轮，净释放 %+lld MB",
                       g_stats.days[i].rounds, g_stats.days[i].freedMB);
            buf[255] = L'\0';
            return buf;
        }
    }
    return L"今日尚未执行";
}

static void ParseExcludeList(const std::wstring& s, std::vector<std::wstring>& out)
{
    out.clear();
    std::wstring cur;
    for (size_t i = 0; i <= s.size(); ++i) {
        wchar_t c = (i < s.size()) ? s[i] : L',';
        if (c == L',' || c == L';' || c == L'|') {
            TrimW(cur);
            if (!cur.empty()) out.push_back(ToLowerW(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
}

static void LoadDefaultExcludes()
{
    g_cfg.excludes.clear();
    for (size_t i = 0; i < sizeof(kCoreExcludes) / sizeof(kCoreExcludes[0]); ++i)
        g_cfg.excludes.push_back(kCoreExcludes[i]);

    g_cfg.shellProcs.clear();
    for (size_t i = 0; i < sizeof(kDefaultShellProcs) / sizeof(kDefaultShellProcs[0]); ++i)
        g_cfg.shellProcs.push_back(kDefaultShellProcs[i]);
}

// 以 UTF-8 字节形式追加到文件末尾
static void AppendUtf8TextToFile(const std::wstring& path, const std::string& bytes)
{
    if (bytes.empty()) return;
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, NULL, FILE_END);
    DWORD wr = 0;
    WriteFile(h, bytes.data(), (DWORD)bytes.size(), &wr, NULL);
    CloseHandle(h);
}

// 版本升级后，配置文件里会缺少新加的选项。这里把它们连同模板里的注释
// 一起补写到文件末尾，既不让老配置失效，也避免新功能"凭空消失"。
// 返回补充的条目数。
static int AppendMissingKeysToIni(const std::string& iniText)
{
    if (iniText.empty()) return 0;

    KeyValues cur = ParseIniText(iniText);

    std::wstring tpl = kDefaultIniText;      // 含 BOM
    std::string  add;
    std::string  pendingComment;
    int          count = 0;

    size_t pos = 0;
    while (pos <= tpl.size()) {
        size_t e = tpl.find(L'\n', pos);
        std::wstring line = (e == std::wstring::npos) ? tpl.substr(pos)
                                                     : tpl.substr(pos, e - pos);
        pos = (e == std::wstring::npos) ? tpl.size() + 1 : e + 1;

        // 去掉行尾 CR 与行首 BOM
        while (!line.empty() && line[line.size() - 1] == L'\r') line.erase(line.size() - 1);
        while (!line.empty() && line[0] == 0xFEFF)               line.erase(line.begin());

        std::wstring wl = line;
        TrimW(wl);
        if (wl.empty()) continue;

        if (wl[0] == L';') {                       // 注释：暂存，等遇到键时一起带上
            pendingComment += WToUtf8(wl) + "\r\n";
            continue;
        }
        if (wl[0] == L'[') {                       // 章节标题
            pendingComment.clear();
            continue;
        }

        size_t eq = wl.find(L'=');
        if (eq == std::wstring::npos) continue;

        std::wstring k = wl.substr(0, eq);
        TrimW(k);
        std::string ka = WToUtf8(ToLowerW(k));
        if (ka.empty()) continue;

        if (!FindKv(cur, ka.c_str())) {            // 老配置里没有 -> 需要补充
            add += "\r\n";
            add += pendingComment;
            add += WToUtf8(wl);
            add += "\r\n";
            count++;
        }
        pendingComment.clear();
    }

    if (count == 0) return 0;

    std::string out;
    out += "\r\n";
    out += "; ============================================================\r\n";
    out += "; 以下为程序升级后自动补充的配置项，取自新版本的默认值\r\n";
    out += "; 可以直接修改，下次启动/重新加载配置时生效\r\n";
    out += "; ============================================================\r\n";
    out += add;

    AppendUtf8TextToFile(g_iniPath, out);
    return count;
}

static void LoadConfig()
{
    g_cfg = Config();
    LoadDefaultExcludes();

    if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES)
        WriteWholeFileU8(g_iniPath, kDefaultIniText);

    std::string text = ReadWholeFileA(g_iniPath);

    // 新版本可能新增了配置项：先补齐再解析，保证本次启动就能用上
    int added = AppendMissingKeysToIni(text);
    if (added > 0) {
        g_iniSupplemented = added;
        text = ReadWholeFileA(g_iniPath);
    }

    KeyValues kv = ParseIniText(text);

    g_cfg.checkIntervalSec = ClampInt(GetIntKv(kv, "checkintervalseconds", 300), 10, 86400);
    g_cfg.thresholdPct     = ClampInt(GetIntKv(kv, "memorythresholdpercent", 80), 10, 99);
    g_cfg.recoverTargetPct = ClampInt(GetIntKv(kv, "recoverytargetpercent", 65), 5, 98);
    g_cfg.cooldownSec      = ClampInt(GetIntKv(kv, "cooldownseconds", 600), 5, 86400);
    g_cfg.firstDelaySec    = ClampInt(GetIntKv(kv, "firstcheckdelayseconds", 30), 0, 3600);

    std::wstring strat = GetStrKv(kv, "strategy", L"aggressive");
    strat = ToLowerW(strat);
    TrimW(strat);
    if (strat == L"gentle" || strat == L"0" || strat == L"\u8f7b\u5ea6") {
        g_cfg.strategy = STRAT_GENTLE;
        g_cfg.strategyText = L"gentle";
    } else if (strat == L"aggressive" || strat == L"2" || strat == L"\u5f3a\u529b") {
        g_cfg.strategy = STRAT_AGGRESSIVE;
        g_cfg.strategyText = L"aggressive";
    } else if (strat == L"deep" || strat == L"3" || strat == L"\u6df1\u5ea6") {
        g_cfg.strategy = STRAT_DEEP;
        g_cfg.strategyText = L"deep";
    } else {
        g_cfg.strategy = STRAT_BALANCED;
        g_cfg.strategyText = L"balanced";
    }

    g_cfg.minWorkingSetMB     = ClampInt(GetIntKv(kv, "minprocessworkingsetmb", 10), 0, 1000000);
    g_cfg.trimWorkingSets     = GetBoolKv(kv, "trimworkingsets", true);
    g_cfg.purgeStandbyList    = GetBoolKv(kv, "purgestandbylist", true);
    g_cfg.clearFileCache      = GetBoolKv(kv, "clearfilecache", false);
    g_cfg.trimShellProcesses  = GetBoolKv(kv, "trimshellprocesses", true);
    g_cfg.flushModified       = GetBoolKv(kv, "flushmodifiedpages", true);
    g_cfg.kernelTrimAll       = GetBoolKv(kv, "kerneltrimallworkingsets", true);
    g_cfg.escalateIfNotEnough = GetBoolKv(kv, "escalateifnotenough", true);
    g_cfg.escalateTopUp         = GetBoolKv(kv, "escalatetopup", false);
    g_cfg.escalateTopUpSettleSec = ClampInt(GetIntKv(kv, "escalatetopupsettleseconds", 3), 0, 30);
    g_cfg.selfTrim            = GetBoolKv(kv, "selftrim", true);

    g_cfg.bootCleanEnabled    = GetBoolKv(kv, "bootcleanonstart", false);
    g_cfg.bootCleanDelaySec   = ClampInt(GetIntKv(kv, "bootcleandelayseconds", 90), 0, 3600);

    g_cfg.schedCleanEnabled   = GetBoolKv(kv, "scheduledcleanenabled", false);
    g_cfg.schedCleanMin       = ClampInt(GetIntKv(kv, "scheduledcleanintervalminutes", 60), 5, 1440);
    g_cfg.ScheduledRespectCooldown = GetBoolKv(kv, "scheduledrespectcooldown", true);
    g_cfg.ScheduledMinMemoryPercent = ClampInt(GetIntKv(kv, "scheduledminmemorypercent", 60), 0, 100);
    g_cfg.AdaptiveCleaning = GetBoolKv(kv, "adaptivecleaning", false);
    g_cfg.ProtectForegroundProcess = GetBoolKv(kv, "protectforegroundprocess", false);
    g_cfg.gameGuard = GetBoolKv(kv,"gameguard",true);
    g_cfg.DeferWhenFullscreen = GetBoolKv(kv, "deferwhenfullscreen", true);
    g_cfg.EmergencyMemoryPercent = ClampInt(GetIntKv(kv, "emergencymemorypercent", 95), 1, 100);
    g_cfg.MonitorRecovery = GetBoolKv(kv, "monitorrecovery", true);

    g_cfg.shortcut = GetStrKv(kv,"cleanhotkey",L"Ctrl+Alt+Shift+M");
    g_cfg.standbyKey = GetBoolKv(kv,"hotkeystandbyonly",false);
    g_cfg.enableTray          = GetBoolKv(kv, "enabletrayicon", true);
    g_cfg.showBalloon         = GetBoolKv(kv, "showballoontips", false);
    g_cfg.autoInstallRunKey   = GetBoolKv(kv, "autoinstallonfirstrun", false);

    g_cfg.showPercentOnIcon   = GetBoolKv(kv, "showpercentonicon", true);
    g_cfg.iconRefreshSec      = ClampInt(GetIntKv(kv, "iconrefreshseconds", 5), 1, 3600);
    g_cfg.iconWarnPct         = ClampInt(GetIntKv(kv, "iconwarnpercent", 60), 1, 99);
    g_cfg.iconDangerPct       = ClampInt(GetIntKv(kv, "icondangerpercent", 85), 2, 100);
    if (g_cfg.iconDangerPct <= g_cfg.iconWarnPct)
        g_cfg.iconDangerPct = g_cfg.iconWarnPct + 1;

    g_cfg.logEnabled          = GetBoolKv(kv, "logenabled", true);
    g_cfg.logMaxKB            = ClampInt(GetIntKv(kv, "logmaxsizekb", 1024), 0, 1024 * 100);
    g_cfg.logFileName         = GetStrKv(kv, "logfilename", L"MemTuner.log");
    TrimW(g_cfg.logFileName);

    g_cfg.persistStats        = GetBoolKv(kv, "persiststats", true);

    const std::string* ex = FindKv(kv, "excludeprocesses");
    if (ex && !ex->empty())
        ParseExcludeList(Utf8ToW(*ex), g_cfg.excludes);

    const std::string* sh = FindKv(kv, "shellprocesses");
    if (sh && !sh->empty())
        ParseExcludeList(Utf8ToW(*sh), g_cfg.shellProcs);

    // 日志路径
    if (g_cfg.logFileName.find(L":") != std::wstring::npos ||
        g_cfg.logFileName.find(L"\\") != std::wstring::npos)
        g_logPath = g_cfg.logFileName;                     // 绝对路径
    else
        g_logPath = g_exeDir + L"\\" + g_cfg.logFileName;

    // 始终排除自身
    bool selfExcluded = false;
    for (size_t i = 0; i < g_cfg.excludes.size(); ++i)
        if (g_cfg.excludes[i] == L"memtuner.exe") selfExcluded = true;
    if (!selfExcluded) g_cfg.excludes.push_back(L"memtuner.exe");
    if (g_cfg.recoverTargetPct >= g_cfg.thresholdPct)
        LogLine(L"配置警告：回落目标应低于触发阈值");
    for (const auto& name : g_cfg.excludes) {
        auto& shell = g_cfg.shellProcs;
        auto it = std::remove(shell.begin(), shell.end(), name);
        if (it != shell.end()) {
            LogLine(L"名单冲突：%ls 保留在排除名单，忽略外壳名单同名项", name.c_str());
            shell.erase(it, shell.end());
        }
    }
}

// ============================================================================
//  内存信息
// ============================================================================
struct MemInfo {
    unsigned long long totalMB;
    unsigned long long availMB;
    unsigned long long usedMB;
    int loadPct;
};

static MemInfo GetMemInfo()
{
    MEMORYSTATUSEX ms;
    ZeroMemory(&ms, sizeof(ms));
    ms.dwLength = sizeof(ms);

    MemInfo mi{};
    static std::atomic<bool> warned{false};
    if (!GlobalMemoryStatusEx(&ms)) {
        DWORD err = GetLastError();
        if (!warned.exchange(true)) LogLine(L"读取物理内存状态失败，错误码 %lu", err);
        return mi;
    }
    if (warned.exchange(false)) LogLine(L"物理内存读取恢复");
    mi.totalMB = ms.ullTotalPhys / (1024ULL * 1024ULL);
    mi.availMB = ms.ullAvailPhys / (1024ULL * 1024ULL);
    mi.usedMB  = mi.totalMB > mi.availMB ? (mi.totalMB - mi.availMB) : 0;
    mi.loadPct = (int)ms.dwMemoryLoad;
    return mi;
}

static std::wstring FormatMemStatus(const MemInfo& mi)
{
    wchar_t b[256];
    _snwprintf(b, 255, L"内存 %d%%  (可用 %.2f GB / 共 %.2f GB)",
               mi.loadPct, mi.availMB / 1024.0, mi.totalMB / 1024.0);
    b[255] = L'\0';
    return std::wstring(b);
}

// ============================================================================
//  权限
// ============================================================================
static bool EnablePrivilege(const wchar_t* name)
{
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
        return false;

    TOKEN_PRIVILEGES tp;
    ZeroMemory(&tp, sizeof(tp));
    tp.PrivilegeCount = 1;
    if (!LookupPrivilegeValueW(NULL, name, &tp.Privileges[0].Luid)) {
        CloseHandle(tok);
        return false;
    }
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    SetLastError(ERROR_SUCCESS);
    BOOL ok = AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), NULL, NULL);
    DWORD err = GetLastError();
    CloseHandle(tok);
    return ok && err == ERROR_SUCCESS;
}

static bool IsElevated()
{
    BOOL isAdmin = FALSE;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID grp = NULL;
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &grp)) {
        CheckTokenMembership(NULL, grp, &isAdmin);
        FreeSid(grp);
    }
    return isAdmin != FALSE;
}

// 判断某个窗口所属进程的完整性级别是否高于当前进程。
// 存在的理由：UIPI（用户界面特权隔离）会静默丢弃"低完整性 → 高完整性"的窗口消息，
// 而 PostMessageW 在这种情况下**依然返回成功**。因此不能靠它的返回值判断 --stop 是否生效，
// 只能比对双方的完整性级别，才能给出"为什么没停掉"的准确原因。
// 普通权限的 --stop 去停管理员常驻实例，命中的就是这个盲区。
static bool IsWindowOwnerHigherIntegrity(HWND hWnd, bool* known)
{
    if (known) *known = false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hWnd, &pid);
    if (pid == 0) return false;

    HANDLE hTarget = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hTarget) return false;          // 打不开通常也是权限差，但无法确证，交由调用方兜底

    HANDLE hTok = NULL;
    if (!OpenProcessToken(hTarget, TOKEN_QUERY, &hTok)) { CloseHandle(hTarget); return false; }

    DWORD  sz   = 0;
    BYTE   buf[256];
    DWORD  lvlSelf = 0, lvlTarget = 0;
    bool   okTarget = false, okSelf = false;
    HANDLE hSelfTok = NULL;

    if (GetTokenInformation(hTok, TokenIntegrityLevel, buf, sizeof(buf), &sz)) {
        TOKEN_MANDATORY_LABEL* tml = (TOKEN_MANDATORY_LABEL*)buf;
        DWORD cnt = *GetSidSubAuthorityCount(tml->Label.Sid);
        lvlTarget = *GetSidSubAuthority(tml->Label.Sid, cnt - 1);
        okTarget  = true;
    }
    CloseHandle(hTok);

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hSelfTok)) {
        if (GetTokenInformation(hSelfTok, TokenIntegrityLevel, buf, sizeof(buf), &sz)) {
            TOKEN_MANDATORY_LABEL* tml = (TOKEN_MANDATORY_LABEL*)buf;
            DWORD cnt = *GetSidSubAuthorityCount(tml->Label.Sid);
            lvlSelf = *GetSidSubAuthority(tml->Label.Sid, cnt - 1);
            okSelf  = true;
        }
        CloseHandle(hSelfTok);
    }
    CloseHandle(hTarget);

    if (!okTarget || !okSelf) return false;
    if (known) *known = true;
    return lvlTarget > lvlSelf;
}

// 等窗口消失，用来验证 --stop 到底有没有生效。
// 返回 true = 窗口（连同进程）已经退出；false = 等了 totalMs 仍在。
// -1 表示没有实例或当前令牌无权查询。
static int ResidentElevation()
{
    HWND hwnd = FindWindowW(WND_CLASS, NULL);
    DWORD pid = 0;
    if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid)) return -1;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return -1;
    HANDLE token = NULL;
    int result = -1;
    if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION info{};
        DWORD size = 0;
        if (GetTokenInformation(token, TokenElevation, &info, sizeof(info), &size))
            result = info.TokenIsElevated ? 1 : 0;
        CloseHandle(token);
    }
    CloseHandle(process);
    return result;
}

static bool WaitWindowGone(HWND hWnd, DWORD totalMs, DWORD stepMs)
{
    for (DWORD waited = 0; waited < totalMs; waited += stepMs) {
        Sleep(stepMs);
        if (!IsWindow(hWnd)) return true;
    }
    return !IsWindow(hWnd);
}

// 以管理员权限重新启动自己。
// 深度清理用到的几个内核命令（清空全部工作集 / 清空待机列表）需要
// SeProfileSingleProcessPrivilege，而普通用户令牌里根本没有这条权限项
// （不是"未启用"而是"不存在"），所以只能整体提升进程权限。
static bool ElevateSelf(const wchar_t* extraArgs)
{
    wchar_t self[MAX_PATH * 2];
    self[0] = L'\0';
    GetModuleFileNameW(NULL, self, MAX_PATH * 2);

    std::wstring params = (extraArgs && *extraArgs) ? extraArgs : L"--tray";

    SHELLEXECUTEINFOW sei;
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize       = sizeof(sei);
    sei.fMask        = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb       = L"runas";                 // 触发 UAC
    sei.lpFile       = self;
    sei.lpParameters = params.c_str();
    sei.lpDirectory  = g_exeDir.c_str();
    sei.nShow        = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) return false;
    if (sei.hProcess) CloseHandle(sei.hProcess);
    return true;
}

// ============================================================================
//  内核级内存操作（动态加载 ntdll，不产生静态依赖）
// ============================================================================
typedef LONG (NTAPI *PFN_NtSetSystemInformation)(ULONG, PVOID, ULONG);
typedef LONG (NTAPI *PFN_NtQuerySystemInformation)(ULONG, PVOID, ULONG, PULONG);

#define SystemFileCacheInformation  0x15
#define SystemMemoryListInformation 0x50

enum MemoryListCommand {
    MemCmdCaptureAccessedBits        = 0,
    MemCmdCaptureAndResetAccessed    = 1,
    MemCmdEmptyWorkingSets           = 2,
    MemCmdFlushModifiedList          = 3,
    MemCmdPurgeStandbyList           = 4,
    MemCmdPurgeLowPriorityStandby    = 5
};

#define NT_RC_OK                    ((LONG)0x00000000L)
#define NT_RC_PRIVILEGE_NOT_HELD    ((LONG)0xC0000061L)

static PFN_NtSetSystemInformation GetNtSetSystemInformation()
{
    static PFN_NtSetSystemInformation fn = NULL;
    static bool tried = false;
    if (!tried) {
        tried = true;
        HMODULE h = GetModuleHandleW(L"ntdll.dll");
        if (!h) h = LoadLibraryW(L"ntdll.dll");
        if (h) fn = (PFN_NtSetSystemInformation)(void*)GetProcAddress(h, "NtSetSystemInformation");
    }
    return fn;
}

static PFN_NtQuerySystemInformation GetNtQuerySystemInformation()
{
    static PFN_NtQuerySystemInformation fn = NULL;
    static bool tried = false;
    if (!tried) {
        tried = true;
        HMODULE h = GetModuleHandleW(L"ntdll.dll");
        if (!h) h = LoadLibraryW(L"ntdll.dll");
        if (h) fn = (PFN_NtQuerySystemInformation)(void*)GetProcAddress(h, "NtQuerySystemInformation");
    }
    return fn;
}

// 发送一条内存列表命令。outRc 回传 NTSTATUS，便于区分"权限不足"与"不支持"。
static bool SendMemListCommand(DWORD cmd, LONG* outRc)
{
    PFN_NtSetSystemInformation fn = GetNtSetSystemInformation();
    if (!fn) { if (outRc) *outRc = -1; return false; }
    ULONG c = (ULONG)cmd;
    LONG st = fn(SystemMemoryListInformation, &c, sizeof(c));
    if (outRc) *outRc = st;
    return st == NT_RC_OK;
}

// ---------------------------------------------------------------------------
//  读取内存构成（待机列表 / 已修改页 / 空闲页，单位 MB）
//  用来把"这一轮到底释放了多少"量化出来写进日志，而不是只报一个百分比。
// ---------------------------------------------------------------------------
struct MemLists {
    unsigned long long standbyMB  = 0;
    unsigned long long modifiedMB = 0;
    unsigned long long freeMB     = 0;
    bool valid = false;
};

static MemLists QueryMemLists()
{
    MemLists ml;
    PFN_NtQuerySystemInformation fn = GetNtQuerySystemInformation();
    if (!fn) return ml;

    // 该结构实际长度随 Windows 版本变化，必须给足缓冲，
    // 否则内核回写越界 → 访问冲突崩溃（已实测踩过）
    static BYTE buf[4096];
    ZeroMemory(buf, sizeof(buf));
    ULONG ret = 0;
    if (fn(SystemMemoryListInformation, buf, sizeof(buf), &ret) != 0) return ml;

    const SIZE_T* v = (const SIZE_T*)buf;
    // 布局：0 ZeroPage  1 FreePage  2 Modified  3 ModifiedNoWrite  4 BadPage
    //       5..12 PageCountByPriority[8]   13..20 RepurposedPages
    unsigned long long standbyPages = 0;
    for (int i = 5; i < 13; ++i) standbyPages += v[i];

    ml.standbyMB  = standbyPages * 4ULL / 1024ULL;              // 页 = 4KB
    ml.modifiedMB = (unsigned long long)v[2] * 4ULL / 1024ULL;
    ml.freeMB     = (unsigned long long)v[1] * 4ULL / 1024ULL;
    ml.valid      = true;
    return ml;
}

// ---------------------------------------------------------------------------
//  系统文件缓存清理
//  注意：网上常见的 SetSystemFileCacheSize(-1, -1, 0) 在 Windows 11 26200 上
//  会直接让进程崩溃（本机实测复现），因此改用 ntdll 的 SystemFileCacheInformation：
//  先读出当前上下限，压到 0 强制回收，随后立刻恢复原值，避免长期拖慢文件 I/O。
// ---------------------------------------------------------------------------
typedef struct _SYSTEM_FILECACHE_INFORMATION {
    SIZE_T CurrentSize;
    SIZE_T PeakSize;
    ULONG  PageFaultCount;
    SIZE_T MinimumWorkingSet;
    SIZE_T MaximumWorkingSet;
    SIZE_T CurrentSizeIncludingTransitionInPages;
    SIZE_T PeakSizeIncludingTransitionInPages;
    ULONG  TransitionRePurposeCount;
    ULONG  Flags;
} SYSTEM_FILECACHE_INFORMATION;

static bool ClearSystemFileCache()
{
    PFN_NtSetSystemInformation fn = GetNtSetSystemInformation();
    if (!fn) return false;

    SYSTEM_FILECACHE_INFORMATION info;
    ZeroMemory(&info, sizeof(info));
    info.MinimumWorkingSet = (SIZE_T)-1;      // -1 = 保持原值
    info.MaximumWorkingSet = (SIZE_T)-1;
    if (fn(SystemFileCacheInformation, &info, sizeof(info)) != NT_RC_OK) return false;

    SIZE_T savedMin = info.MinimumWorkingSet;
    SIZE_T savedMax = info.MaximumWorkingSet;

    ZeroMemory(&info, sizeof(info));
    info.MinimumWorkingSet = 0;
    info.MaximumWorkingSet = 0;
    LONG st = fn(SystemFileCacheInformation, &info, sizeof(info));

    if (st == NT_RC_OK) {                     // 立刻还原限制
        ZeroMemory(&info, sizeof(info));
        info.MinimumWorkingSet = savedMin;
        info.MaximumWorkingSet = savedMax;
        fn(SystemFileCacheInformation, &info, sizeof(info));
    }
    return st == NT_RC_OK;
}

// ============================================================================
//  工作集修剪
// ============================================================================
static bool IsExcludedName(const wchar_t* exeName)
{
    std::wstring n = ToLowerW(exeName);
    for (size_t i = 0; i < g_cfg.excludes.size(); ++i)
        if (g_cfg.excludes[i] == n) return true;
    return false;
}

static bool IsShellProcessName(const wchar_t* exeName)
{
    std::wstring n = ToLowerW(exeName);
    for (size_t i = 0; i < g_cfg.shellProcs.size(); ++i)
        if (g_cfg.shellProcs[i] == n) return true;
    return false;
}

struct OptStats {
    int  scanned      = 0;
    bool valid = false, partial = false;
    int  trimmed      = 0;
    unsigned long long freedMB = 0;

    // ---- 逐进程修剪的原因统计 ----
    // 只用于把"扫描 N 个、成功 M 个"这个笼统数字拆开，不参与任何效果判定。
    // 加这些计数是为了定位"成功数/扫描数"忽高忽低（实测 84/230 ~ 218/229）的原因：
    // 日志原先不写被跳过的理由，只能靠猜。注意 freedMB 的累加语义未做任何改动。
    int  enumTotal     = 0;   // 快照里枚举到的进程项总数（下面各项的分类基数）
    int  skipSelfPid   = 0;   // pid 0 / 4 / 自身
    int  skipExcluded  = 0;   // 命中 ExcludeProcesses 保护名单
    int  skipShell     = 0;   // 命中 ShellProcesses 且本次不修剪外壳进程
    int  skipOpenFail  = 0;   // OpenProcess 两次都失败（受保护进程/权限不足）
    int  skipQueryFail = 0;   // 拿不到工作集大小
    int  skipBelowMin  = 0;   // 工作集小于 MinProcessWorkingSetMB
    int  failEmptyWS   = 0;   // EmptyWorkingSet 调用失败

    bool kernelAllDone   = false;   // 内核级清空全部工作集是否成功
    bool flushed         = false;   // 已修改页写回是否成功
    bool standbyPurged   = false;   // 待机列表清理是否成功
    bool cacheCleared    = false;   // 文件缓存清理是否成功
    bool privSkipped     = false;   // 是否因权限不足跳过了项目
    bool elevated        = false;

    int  beforePct      = 0;
    int  afterPct       = 0;
    unsigned long long beforeAvailMB    = 0;
    unsigned long long afterAvailMB     = 0;
    unsigned long long beforeStandbyMB  = 0;
    unsigned long long afterStandbyMB   = 0;
    unsigned long long beforeModifiedMB = 0;
    unsigned long long afterModifiedMB  = 0;
    unsigned long long beforeFreeMB     = 0;
    unsigned long long afterFreeMB      = 0;
};

// 把逐进程修剪的跳过原因拼成一行可读文字，形如
//   "实际枚举 283 项：打不开句柄 155，低于MinWS 38，受保护名单 11"
// 原因按数量从多到少排列。开头带上枚举总数，是为了让"扫描 N / 成功 M / 各原因"
// 三者能对上账 —— 既有的 st.scanned 只统计通过名单过滤后的进程，
// 因此 scanned + 各原因之和会比实际枚举数少（差的就是 pid 0/4/自身的项）。
// 这个函数只影响日志，不改变任何修剪行为。
static std::wstring DescribeTrimSkips(const OptStats& s)
{
    struct Row { int n; const wchar_t* name; };
    const Row rows[] = {
        { s.skipBelowMin,  L"低于MinWS" },
        { s.skipOpenFail,  L"打不开句柄" },
        { s.skipShell,     L"外壳名单跳过" },
        { s.skipExcluded,  L"受保护名单" },
        { s.skipQueryFail, L"取不到工作集" },
        { s.failEmptyWS,   L"EmptyWorkingSet失败" },
        { s.skipSelfPid,   L"Idle/System/自身" },
    };
    const int n = (int)(sizeof(rows) / sizeof(rows[0]));

    // 按数量降序排列（固定 7 个元素，插入排序足够）
    int order[7];
    for (int i = 0; i < n; ++i) order[i] = i;
    for (int i = 1; i < n; ++i) {
        int key = order[i], j = i - 1;
        while (j >= 0 && rows[order[j]].n < rows[key].n) { order[j + 1] = order[j]; --j; }
        order[j + 1] = key;
    }

    wchar_t buf[64];
    _snwprintf(buf, 63, L"实际枚举 %d 项：", s.enumTotal);
    buf[63] = L'\0';
    std::wstring out = buf;

    bool first = true;
    for (int i = 0; i < n; ++i) {
        const Row& r = rows[order[i]];
        if (r.n <= 0) continue;
        _snwprintf(buf, 63, L"%s %d", r.name, r.n);
        buf[63] = L'\0';
        if (!first) out += L"，";
        out += buf;
        first = false;
    }
    return out;
}

// 修剪各进程工作集。
// includeShell=true 时连资源管理器 / 任务栏 / 搜索等外壳进程一并处理——
// 实测这些进程往往贡献了清理量的大头，排除它们会明显削弱效果。
struct PassPolicy {
    int strategy;
    DWORD foreground;
    bool adaptive;
};
static void TrimAllWorkingSets(OptStats& st, bool includeShell, DWORD foreground)
{
    // 让自身令牌具备调试权限（管理员下可覆盖更多进程）
    EnablePrivilege(SE_DEBUG_NAME);
    EnablePrivilege(SE_INCREASE_QUOTA_NAME);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) { LogLine(L"进程快照失败，错误码 %lu", GetLastError()); return; }

    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);

    DWORD selfPid = GetCurrentProcessId();

    if (Process32FirstW(snap, &pe)) {
        do {
            DWORD pid = pe.th32ProcessID;
            st.enumTotal++;
            if (pid == 0 || pid == 4) { st.skipSelfPid++; continue; }  // Idle / System
            if (pid == foreground) { st.skipExcluded++; continue; }
            if (pid == selfPid)       { st.skipSelfPid++; continue; }
            if (IsExcludedName(pe.szExeFile)) { st.skipExcluded++; continue; }  // 内核级保护名单
            if (!includeShell && IsShellProcessName(pe.szExeFile)) { st.skipShell++; continue; }

            st.scanned++;

            HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_SET_QUOTA,
                                   FALSE, pid);
            if (!h)
                h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_QUOTA,
                                FALSE, pid);
            if (!h) { st.skipOpenFail++; continue; }

            PROCESS_MEMORY_COUNTERS_EX pmc;
            ZeroMemory(&pmc, sizeof(pmc));
            pmc.cb = sizeof(pmc);

            if (GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
                unsigned long long wsMB = pmc.WorkingSetSize / (1024ULL * 1024ULL);
                if ((int)wsMB >= g_cfg.minWorkingSetMB) {
                    if (EmptyWorkingSet(h)) {
                        st.trimmed++;
                        st.freedMB += wsMB;
                    } else {
                        st.failEmptyWS++;
                    }
                } else {
                    st.skipBelowMin++;
                }
            } else {
                st.skipQueryFail++;
            }
            CloseHandle(h);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

// ============================================================================
//  执行一轮优化
// ============================================================================
// 执行顺序依据本机实测的"性价比"排定，六步由易到难：
//   1) 逐进程修剪工作集           普通权限即可，先吃掉最容易回收的部分
//   2) 内核级一次性清空全部工作集  管理员下可覆盖受保护进程（实测 +600MB 级）
//   3) 再补一轮逐进程修剪          回收第 2 步之后新产生的空闲页
//   4) 写回"已修改页"             实测单项释放量最大（本机达 1.4GB）
//   5) 清理待机内存列表            实测 standby 降近 8GB、free 直接涨 6GB
//   6) 清理系统文件缓存（可选）
static void RunOptimizePass(bool escalate, OptStats& st, const PassPolicy& policy)
{
    EnablePrivilege(SE_DEBUG_NAME);
    EnablePrivilege(SE_PROF_SINGLE_PROCESS_NAME);
    EnablePrivilege(SE_INCREASE_QUOTA_NAME);
    st.elevated = IsElevated();

    MemInfo  before = GetMemInfo();
    MemLists mlb    = QueryMemLists();
    if (!before.totalMB) return;
    st.beforePct        = before.loadPct;
    st.beforeAvailMB    = before.availMB;
    st.beforeStandbyMB  = mlb.standbyMB;
    st.beforeModifiedMB = mlb.modifiedMB;
    st.beforeFreeMB     = mlb.freeMB;

    bool wantMid    = escalate || policy.strategy >= STRAT_BALANCED;
    bool wantStrong = escalate || policy.strategy >= STRAT_AGGRESSIVE;
    bool wantDeep   = escalate || policy.strategy >= STRAT_DEEP;

    LogLine(L"开始内存优化（%s%s / %s）— 起始占用 %d%%，可用 %llu MB，待机 %llu MB，已修改 %llu MB",
            policy.strategy == STRAT_GENTLE ? L"gentle" : policy.strategy == STRAT_BALANCED ? L"balanced" : policy.strategy == STRAT_DEEP ? L"deep" : L"aggressive", escalate ? L" / 升级" : L"",
            st.elevated ? L"管理员" : L"普通权限",
            before.loadPct, before.availMB, mlb.standbyMB, mlb.modifiedMB);

    // ---- 1) 逐进程修剪工作集 ----
    if (g_cfg.trimWorkingSets) {
        TrimAllWorkingSets(st, (g_cfg.trimShellProcesses && (!policy.adaptive || wantMid)) || escalate, policy.foreground);
        std::wstring why = DescribeTrimSkips(st);
        LogLine(L"[1/6] 工作集修剪：扫描 %d 个进程，成功 %d 个（涉及约 %llu MB）｜%s",
                st.scanned, st.trimmed, st.freedMB, why.c_str());
    }

    // ---- 2) 内核级一次性清空全部工作集 ----
    if (g_cfg.kernelTrimAll && wantMid && !policy.foreground) {
        LONG rc = 0;
        st.kernelAllDone = SendMemListCommand(MemCmdEmptyWorkingSets, &rc);
        if (st.kernelAllDone) {
            LogLine(L"[2/6] 内核级清空全部工作集：成功");
        } else {
            if (rc == NT_RC_PRIVILEGE_NOT_HELD) st.privSkipped = true;
            LogLine(L"[2/6] 内核级清空全部工作集：失败（%s，NTSTATUS=%08lX）",
                    rc == NT_RC_PRIVILEGE_NOT_HELD ? L"需要管理员权限" : L"系统不支持",
                    (unsigned long)rc);
        }
    }

    // ---- 3) 补一轮修剪，回收上一步之后新产生的空闲页 ----
    if (st.kernelAllDone && g_cfg.trimWorkingSets) {
        OptStats tmp;
        TrimAllWorkingSets(tmp, true, policy.foreground);
        st.trimmed += tmp.trimmed;
        st.freedMB += tmp.freedMB;
        LogLine(L"[3/6] 补充修剪：又处理 %d 个进程（约 %llu MB）", tmp.trimmed, tmp.freedMB);
    }

    // ---- 4) 把"已修改页"写回磁盘 ----
    if (g_cfg.flushModified && (!policy.adaptive || wantStrong)) {
        LONG rc = 0;
        st.flushed = SendMemListCommand(MemCmdFlushModifiedList, &rc);
        LogLine(L"[4/6] 已修改页写回：%s%s",
                st.flushed ? L"成功" : L"失败",
                st.flushed ? L"" : (rc == NT_RC_PRIVILEGE_NOT_HELD ? L"（需要管理员权限）" : L""));
    }

    // ---- 5) 待机内存列表 ----
    if (g_cfg.purgeStandbyList && wantMid) {
        LONG rc = 0;
        DWORD cmd = wantStrong ? MemCmdPurgeStandbyList : MemCmdPurgeLowPriorityStandby;
        st.standbyPurged = SendMemListCommand(cmd, &rc);
        if (st.standbyPurged) {
            LogLine(L"[5/6] 待机内存列表清理：成功（模式 %lu / %s）",
                    (unsigned long)cmd, wantStrong ? L"全部" : L"仅低优先级");
        } else {
            if (rc == NT_RC_PRIVILEGE_NOT_HELD) st.privSkipped = true;
            LogLine(L"[5/6] 待机内存列表清理：失败（%s，NTSTATUS=%08lX）",
                    rc == NT_RC_PRIVILEGE_NOT_HELD ? L"需要管理员权限" : L"系统不支持",
                    (unsigned long)rc);
        }
    }

    // ---- 6) 系统文件缓存 ----
    if (g_cfg.clearFileCache && wantDeep) {
        st.cacheCleared = ClearSystemFileCache();
        LogLine(L"[6/6] 系统文件缓存清理：%s", st.cacheCleared ? L"成功" : L"跳过（需要管理员权限）");
    }

    st.partial = (g_cfg.kernelTrimAll && wantMid && !policy.foreground && !st.kernelAllDone)
              || (g_cfg.flushModified && (!policy.adaptive || wantStrong) && !st.flushed)
              || (g_cfg.purgeStandbyList && wantMid && !st.standbyPurged)
              || (g_cfg.clearFileCache && wantDeep && !st.cacheCleared)
              || (g_cfg.trimWorkingSets && (!st.enumTotal || st.failEmptyWS));
    // ---- 升级补刀：收掉第 5 步自己制造出来的已修改页 ----
    // 【为什么需要】实测一轮结束时"已修改页"中位仍有约 2.6 GB：第 4 步的写回跑在第 5 步
    // 之前，而清空待机列表本身会产生一批新脏页，这批没人回收。这里是升级轮的收尾动作——
    // 先静置几秒让脏页沉淀，再写回一次、再清一次待机。补刀前后的内存数据单独打进日志，
    // 这样每一轮都能直接读出补刀赚了多少，而不是只能看整轮合计。
    // 只在升级轮做：它本来就是"一轮不够、要再来一次"的场景，此时多花几秒是划算的。
    if (escalate && g_cfg.escalateTopUp &&
        (g_cfg.flushModified || (g_cfg.purgeStandbyList && wantMid))) {
        MemLists mb = QueryMemLists();
        MemInfo  ib = GetMemInfo();

        // 【护栏】补刀的收益来自回收"遗留脏页"。实测「已修改页 = 0」时它无事可做，反而
        // 倒亏约 91 MB 可用内存（白付一次写回的开销），所以没有脏页就直接跳过、只记一笔。
        if (mb.modifiedMB < 128) {
            LogLine(L"[升级补刀] 已修改页仅 %llu MB，没有遗留脏页可收，本次跳过", mb.modifiedMB);
        } else {
            LogLine(L"[升级补刀] 补刀前：可用 %llu MB，空闲 %llu MB，待机 %llu MB，已修改 %llu MB"
                    L" —— 静置 %d 秒后写回 + 清待机",
                    ib.availMB, mb.freeMB, mb.standbyMB, mb.modifiedMB,
                    g_cfg.escalateTopUpSettleSec);

            if (g_cfg.escalateTopUpSettleSec > 0)
                Sleep((DWORD)g_cfg.escalateTopUpSettleSec * 1000);

            LONG rc1 = 0, rc2 = 0;
            bool okFlush = false, okPurge = false;
            if (g_cfg.flushModified)
                okFlush = SendMemListCommand(MemCmdFlushModifiedList, &rc1);
            if (g_cfg.purgeStandbyList && wantMid)
                okPurge = SendMemListCommand(wantStrong ? MemCmdPurgeStandbyList
                                                        : MemCmdPurgeLowPriorityStandby, &rc2);

            st.flushed       = st.flushed       || okFlush;
            st.standbyPurged = st.standbyPurged || okPurge;

            MemLists ma = QueryMemLists();
            MemInfo  ia = GetMemInfo();
            LogLine(L"[升级补刀] 写回：%s；清待机：%s —— 补刀后：可用 %llu → %llu MB（%+lld），"
                    L"空闲 %llu → %llu MB，待机 %llu → %llu MB，已修改 %llu → %llu MB",
                    okFlush ? L"成功" : L"失败",
                    okPurge ? L"成功" : L"失败",
                    ib.availMB, ia.availMB, (long long)ia.availMB - (long long)ib.availMB,
                    mb.freeMB, ma.freeMB,
                    mb.standbyMB, ma.standbyMB,
                    mb.modifiedMB, ma.modifiedMB);
        }
    }

    // 给自己也瘦身
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    Sleep(escalate ? 700 : 400);

    MemInfo  after = GetMemInfo();
    if (!after.totalMB) return;
    st.valid = true;
    MemLists mla   = QueryMemLists();
    st.afterPct        = after.loadPct;
    st.afterAvailMB    = after.availMB;
    st.afterStandbyMB  = mla.standbyMB;
    st.afterModifiedMB = mla.modifiedMB;
    st.afterFreeMB     = mla.freeMB;

    LogLine(L"本轮结束：占用 %d%% → %d%%，可用 %llu → %llu MB，空闲 %llu → %llu MB，"
            L"待机 %llu → %llu MB，已修改 %llu → %llu MB",
            st.beforePct, st.afterPct,
            st.beforeAvailMB, st.afterAvailMB,
            st.beforeFreeMB, st.afterFreeMB,
            st.beforeStandbyMB, st.afterStandbyMB,
            st.beforeModifiedMB, st.afterModifiedMB);
}

// 返回 true 表示执行过优化
struct Job {
    PassPolicy policy;
    const wchar_t* reason;
    wchar_t message[512];
    ULONGLONG finished;
    int after;
    bool notify;
    bool standby;
};

static bool DoOptimize(Job& job)
{
    // 文件句柄跨会话互斥，进程异常退出时系统自动释放。
    HANDLE lock = CreateFileW((g_statsPath + L".lock").c_str(), GENERIC_WRITE, 0, NULL,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (lock == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        LogLine(L"跳过优化：%ls（错误码 %lu）", err == ERROR_SHARING_VIOLATION ?
                L"其他实例正在清理" : L"无法取得清理锁", err);
        return false;
    }
    struct AutoClose { HANDLE h; ~AutoClose() { CloseHandle(h); } } guard{lock};
    ULONGLONG start = GetTickCount64();
    LogLine(L"%ls：本轮策略级别 %d，保护 PID %lu", job.reason, job.policy.strategy, job.policy.foreground);
    if (job.standby) {
        LONG rc=0;
        EnablePrivilege(SE_PROF_SINGLE_PROCESS_NAME);
        bool ok=SendMemListCommand(MemCmdPurgeStandbyList,&rc);
        wcscpy(job.message,ok ? L"待机列表已清理" :
            rc==NT_RC_PRIVILEGE_NOT_HELD ? L"待机列表清理需要管理员权限" : L"待机列表清理失败，请查看日志");
        LogLine(L"%ls（NTSTATUS=%08lX，耗时 %llu 毫秒）",job.message,(unsigned long)rc,GetTickCount64()-start);
        job.notify=g_cfg.showBalloon;
        if (ok) job.finished=GetTickCount64();
        return ok;
    }
    OptStats st1;
    RunOptimizePass(false, st1, job.policy);
    if (!st1.valid) return false;

    bool improved = st1.afterPct < st1.beforePct;
    bool didEscalate = false;                 // 供累计统计区分"普通轮"与"升级轮"

    // 第一轮没能压到"期望回落目标"以下时，才升级策略再来一次。
    // 【历史坑】这里原先是 `afterPct >= thresholdPct && afterPct > recoverTargetPct`，
    // 而 thresholdPct(默认 80) 恒大于 recoverTargetPct(默认 65)，后一个条件被前一个
    // 完全覆盖，于是 RecoveryTargetPercent 在逻辑上彻底失效——可它的 ini 注释恰恰写着
    // "决定是否升级策略"。实测 183 轮：升级 0 次触发（清理后占用最大只有 78%，够不到
    // 80% 的门槛），其中 39 轮收在 66%~78%、明明没达到回落目标却拿不到第二次机会。
    if (g_cfg.escalateIfNotEnough &&
        st1.afterPct > g_cfg.recoverTargetPct &&
        job.policy.strategy < STRAT_DEEP && (!job.policy.adaptive || job.policy.strategy >= STRAT_AGGRESSIVE)) {
        LogLine(L"优化后为 %d%%，未降到回落目标 %d%%，升级策略再试一次",
                st1.afterPct, g_cfg.recoverTargetPct);
        didEscalate = true;
        OptStats st2;
        RunOptimizePass(true, st2, job.policy);
        if (!st2.valid) return false;
        st1.partial |= st2.partial;

        st1.trimmed       += st2.trimmed;
        st1.freedMB       += st2.freedMB;
        st1.kernelAllDone  = st1.kernelAllDone || st2.kernelAllDone;
        st1.flushed        = st1.flushed       || st2.flushed;
        st1.standbyPurged  = st1.standbyPurged || st2.standbyPurged;
        st1.afterPct       = st2.afterPct;
        st1.afterAvailMB   = st2.afterAvailMB;
        st1.afterFreeMB    = st2.afterFreeMB;
        st1.afterStandbyMB = st2.afterStandbyMB;
        improved = improved || (st2.afterPct < st2.beforePct);
    }

    g_totalOpts++;
    job.finished = GetTickCount64();
    job.after = st1.afterPct;
    LogLine(L"%ls耗时 %llu 毫秒，%ls", job.reason, job.finished - start,
            st1.partial ? L"部分操作未成功" : L"已执行");

    wchar_t msg[512];
    long long gained = (long long)st1.afterAvailMB - (long long)st1.beforeAvailMB;
    _snwprintf(msg, 511, L"内存优化完成：%d%% → %d%%，可用内存 %+lld MB（处理 %d 个进程）",
               st1.beforePct, st1.afterPct, gained, st1.trimmed);
    msg[511] = L'\0';
    LogLine(L"%s", msg);

    // 累计统计：本轮结束后立刻落盘（失败只记日志，不影响主流程）
    if (LoadStats()) StatsAddRound(gained, didEscalate);

    job.notify = g_cfg.showBalloon && improved;
    wcscpy(job.message, msg);

    return true;
}

// ============================================================================
//  托盘图标（动态绘制，不依赖资源文件）
// ============================================================================
static void IconFillRectPx(DWORD* px, int size, int x0, int y0, int x1, int y1, DWORD rgb)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= size) x1 = size - 1;
    if (y1 >= size) y1 = size - 1;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            px[(size_t)y * size + x] = 0xFF000000u | (rgb & 0x00FFFFFFu);
}

// 以 32x32 虚拟网格绘制，自动缩放到实际尺寸
static void IconFillGrid(DWORD* px, int size, int gx0, int gy0, int gx1, int gy1, DWORD rgb)
{
    int x0 = gx0 * size / 32;
    int y0 = gy0 * size / 32;
    int x1 = (gx1 + 1) * size / 32 - 1;
    int y1 = (gy1 + 1) * size / 32 - 1;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    IconFillRectPx(px, size, x0, y0, x1, y1, rgb);
}

static HBITMAP CreateZeroMaskBitmap(int size)
{
    int stride = ((size + 15) / 16) * 2;                 // WORD 对齐
    std::vector<BYTE> buf((size_t)stride * size, 0);
    return CreateBitmap(size, size, 1, 1, buf.empty() ? NULL : &buf[0]);
}

// ---- 3x5 点阵数字（每行 3 位，自上而下），小尺寸下比系统字体更清晰 ----
static const char* const kDigitRows[10][5] = {
    { "111", "101", "101", "101", "111" },   // 0
    { "010", "110", "010", "010", "111" },   // 1
    { "111", "001", "111", "100", "111" },   // 2
    { "111", "001", "111", "001", "111" },   // 3
    { "101", "101", "111", "001", "001" },   // 4
    { "111", "100", "111", "001", "111" },   // 5
    { "111", "100", "111", "101", "111" },   // 6
    { "111", "001", "001", "001", "001" },   // 7
    { "111", "101", "111", "101", "111" },   // 8
    { "111", "101", "111", "001", "111" },   // 9
};

// 铺满整块图标的圆角底板（四角 1 像素级切角，小尺寸下观感干脆）
static void IconFillRoundTile(DWORD* px, int size, DWORD rgb)
{
    int r = size / 8;
    if (r < 2) r = 2;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            bool cut = false;
            if (x < r         && y < r         && (x + y) < r) cut = true;
            if (x >= size - r && y < r         && ((size - 1 - x) + y) < r) cut = true;
            if (x < r         && y >= size - r && (x + (size - 1 - y)) < r) cut = true;
            if (x >= size - r && y >= size - r &&
                ((size - 1 - x) + (size - 1 - y)) < r) cut = true;
            if (cut) continue;

            px[(size_t)y * size + x] = 0xFF000000u | (rgb & 0x00FFFFFFu);
        }
    }
}

// 画一个放大 s 倍的 3x5 点阵数字
static void IconDrawDigit(DWORD* px, int size, int d, int ox, int oy, int s, DWORD rgb)
{
    if (d < 0 || d > 9) return;
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 3; ++c) {
            if (kDigitRows[d][r][c] != '1') continue;
            int x0 = ox + c * s;
            int y0 = oy + r * s;
            IconFillRectPx(px, size, x0, y0, x0 + s - 1, y0 + s - 1, rgb);
        }
    }
}

// 在图标正中画占用百分比（<100 显示两位，100 显示三位）
static void IconDrawPercent(DWORD* px, int size, int pct, DWORD rgb)
{
    int digits[3] = { 0, 0, 0 };
    int n;
    if (pct >= 100) {
        n = 3;
        digits[0] = 1; digits[1] = 0; digits[2] = 0;
    } else {
        n = 2;
        digits[0] = (pct / 10) % 10;
        digits[1] = pct % 10;
    }

    // 取整数放大倍数，保证横竖都放得下并留出边距；宁可小一号也不要糊
    int byW = (size - 2) / (4 * n - 1);      // n 个数字：n*3s 宽 + (n-1)*s 字距
    int byH = (size - 2) / 5;
    int s = (byW < byH) ? byW : byH;
    if (s < 1) s = 1;

    int dw     = 3 * s;
    int totalW = n * dw + (n - 1) * s;
    int totalH = 5 * s;
    int ox = (size - totalW) / 2;
    int oy = (size - totalH) / 2;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;

    for (int i = 0; i < n; ++i)
        IconDrawDigit(px, size, digits[i], ox + i * (dw + s), oy, s, rgb);
}

// 把图标内容画进一段 32bpp、自上而下的像素缓冲区（不依赖任何绘图库）
static void RenderIconPixels(DWORD* px, int size, int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    ZeroMemory(px, (size_t)size * size * 4);

    // 占用越高颜色越"烫"：绿 -> 橙 -> 红（分界点可在 INI 中调整）
    DWORD body = 0x1F9D55u;                                  // 绿
    if (pct >= g_cfg.iconDangerPct)     body = 0xC62828u;    // 红
    else if (pct >= g_cfg.iconWarnPct)  body = 0xC97A00u;    // 橙

    if (g_cfg.showPercentOnIcon) {
        // 参考 Mem Reduct：整块彩色底板 + 白色百分比数字，一眼可读
        IconFillRoundTile(px, size, body);
        IconDrawPercent(px, size, pct, 0xFFFFFFu);
    } else {
        // 备选样式：内存条图形
        IconFillGrid(px, size, 1, 7, 30, 22, body);
        DWORD chip = 0xF2F4F8u;
        IconFillGrid(px, size, 3,  11, 7,  18, chip);
        IconFillGrid(px, size, 10, 11, 14, 18, chip);
        IconFillGrid(px, size, 17, 11, 21, 18, chip);
        IconFillGrid(px, size, 24, 11, 28, 18, chip);
        if (size >= 24) {
            for (int gx = 3; gx <= 26; gx += 4)
                IconFillGrid(px, size, gx, 23, gx + 1, 24, 0xD4AF37u);
        }
    }
}

static HICON CreateStatusIcon(int size, int pct)
{
    if (size < 8) size = 16;
    if (size > 64) size = 64;

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = size;
    bmi.bmiHeader.biHeight      = -size;                 // top-down
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem    = CreateCompatibleDC(hdcScreen);
    void* bits    = NULL;
    HBITMAP hColor = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    HICON hIcon = NULL;

    if (hColor && bits) {
        RenderIconPixels((DWORD*)bits, size, pct);

        HBITMAP hMask = CreateZeroMaskBitmap(size);
        ICONINFO ii;
        ZeroMemory(&ii, sizeof(ii));
        ii.fIcon    = TRUE;
        ii.hbmColor = hColor;
        ii.hbmMask  = hMask;
        hIcon = CreateIconIndirect(&ii);
        if (hMask) DeleteObject(hMask);
    }

    if (hColor) DeleteObject(hColor);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
    return hIcon;
}

// ---- 图标预览导出（诊断用：没有托盘也能确认观感） ----
static bool WriteBmp32(const std::wstring& path, int w, int h, const DWORD* px)
{
    if (w <= 0 || h <= 0) return false;
    const DWORD imgSize  = (DWORD)w * (DWORD)h * 4;
    const DWORD fileSize = 54 + imgSize;

    BYTE hdr[54];
    ZeroMemory(hdr, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    *(DWORD*)(hdr +  2) = fileSize;
    *(DWORD*)(hdr + 10) = 54;
    *(DWORD*)(hdr + 14) = 40;
    *(int*)  (hdr + 18) = w;
    *(int*)  (hdr + 22) = h;
    *(WORD*) (hdr + 26) = 1;
    *(WORD*) (hdr + 28) = 32;
    *(DWORD*)(hdr + 34) = imgSize;

    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;

    bool ok = false;
    DWORD wr = 0;
    if (WriteFile(f, hdr, 54, &wr, NULL)) {
        // BMP 行序自下而上，我们的缓冲区是自上而下，逐行倒着写
        ok = true;
        for (int y = h - 1; y >= 0 && ok; --y) {
            if (!WriteFile(f, px + (size_t)y * w, (DWORD)w * 4, &wr, NULL)) ok = false;
        }
    }
    CloseHandle(f);
    return ok;
}

// 把所有尺寸 x 各档占用率画成一张放大预览图
static bool ExportIconPreview(const std::wstring& outPath)
{
    static const int kSizes[] = { 16, 20, 24, 32 };
    static const int kPcts[]  = { 12, 45, 68, 88, 97 };
    const int nRows = (int)(sizeof(kSizes) / sizeof(kSizes[0]));
    const int nCols = (int)(sizeof(kPcts)  / sizeof(kPcts[0]));
    const int cell  = 96;                       // 每格 96x96
    const int pad   = 8;
    const int W = nCols * (cell + pad) + pad;
    const int H = nRows * (cell + pad) + pad;

    std::vector<DWORD> canvas((size_t)W * H, 0xFF202020u);   // 深灰底，模拟任务栏

    for (int r = 0; r < nRows; ++r) {
        int sz = kSizes[r];
        for (int c = 0; c < nCols; ++c) {
            std::vector<DWORD> icon((size_t)sz * sz, 0);
            RenderIconPixels(&icon[0], sz, kPcts[c]);

            int ox = pad + c * (cell + pad);
            int oy = pad + r * (cell + pad);
            int scale = cell / sz;               // 最近邻放大，保持像素棱角
            if (scale < 1) scale = 1;
            int drawSize = sz * scale;
            int sx = ox + (cell - drawSize) / 2;
            int sy = oy + (cell - drawSize) / 2;

            for (int y = 0; y < sz; ++y) {
                for (int x = 0; x < sz; ++x) {
                    DWORD v = icon[(size_t)y * sz + x];
                    if ((v >> 24) == 0) continue;
                    for (int dy = 0; dy < scale; ++dy) {
                        for (int dx = 0; dx < scale; ++dx) {
                            int px2 = sx + x * scale + dx;
                            int py2 = sy + y * scale + dy;
                            if (px2 < 0 || py2 < 0 || px2 >= W || py2 >= H) continue;
                            canvas[(size_t)py2 * W + px2] = v;
                        }
                    }
                }
            }
        }
    }
    return WriteBmp32(outPath, W, H, &canvas[0]);
}

// 当前图标上显示的数字，用于避免无谓的重画与跨进程通知
static int g_iconPct = -1;

static void RefreshIcon(int pct, bool force)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (!force && g_iconPct == pct && g_hSmallIcon) return;   // 数字没变就不动

    int cx = GetSystemMetrics(SM_CXSMICON);
    if (cx <= 0) cx = 16;

    HICON newIcon = CreateStatusIcon(cx, pct);
    if (!newIcon) return;

    if (g_hSmallIcon) DestroyIcon(g_hSmallIcon);
    g_hSmallIcon = newIcon;
    g_iconPct    = pct;

    if (g_inTray) {
        NOTIFYICONDATAW nid;
        ZeroMemory(&nid, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd   = g_hWnd;
        nid.uID    = 1;
        nid.uFlags = NIF_ICON | NIF_TIP;
        nid.hIcon  = g_hSmallIcon;

        // 悬停提示里给出更完整的信息
        MemInfo mi = GetMemInfo();
        _snwprintf(nid.szTip, 127, L"MemTuner 内存守护\n已用 %d%%  ·  %.2f / %.2f GB",
                   pct, mi.usedMB / 1024.0, mi.totalMB / 1024.0);
        nid.szTip[127] = L'\0';

        if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
            LogLine(L"托盘刷新失败，准备重新注册，错误码 %lu", GetLastError());
            g_inTray = false;
        }
    }
}

static void ShowTrayBalloon(const wchar_t* text)
{
    if (!g_inTray || !g_cfg.enableTray || !g_cfg.showBalloon) return;

    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd   = g_hWnd;
    nid.uID    = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    nid.uTimeout = 8000;
    wcsncpy(nid.szInfoTitle, L"MemTuner", 63);
    nid.szInfoTitle[63] = L'\0';
    wcsncpy(nid.szInfo, text, 255);
    nid.szInfo[255] = L'\0';
    if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) LogLine(L"托盘提示失败，错误码 %lu", GetLastError());
}

static void AddTrayIcon()
{
    if (!g_cfg.enableTray || g_inTray) return;
    static unsigned failures = 0;
    static ULONGLONG retryAt = 0;
    if (GetTickCount64() < retryAt) return;

    // 没有有效窗口句柄时绝不能注册：Shell_NotifyIcon 会因无法回传消息而失败
    if (!g_hWnd || !IsWindow(g_hWnd)) {
        LogLine(L"托盘图标暂未注册：窗口句柄尚未就绪，稍后自动重试");
        return;
    }

    int cx = GetSystemMetrics(SM_CXSMICON);
    if (cx <= 0) cx = 16;
    if (!g_hSmallIcon) g_hSmallIcon = CreateStatusIcon(cx, g_lastPct < 0 ? 0 : g_lastPct);
    if (!g_hSmallIcon) {
        LogLine(L"托盘图标暂未注册：图标位图创建失败，稍后自动重试");
        return;
    }

    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = g_hWnd;
    nid.uID              = 1;
    nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon            = g_hSmallIcon;
    wcsncpy(nid.szTip, L"MemTuner 内存守护", 127);
    nid.szTip[127] = L'\0';

    bool ok = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    if (!ok && GetLastError() == ERROR_ALREADY_EXISTS)
        ok = Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE;

    if (ok) {
        g_inTray = true;
        failures = 0; retryAt = 0;
        MemInfo mi = GetMemInfo();
        RefreshIcon(mi.loadPct, true);
        LogLine(L"托盘图标已注册（%d×%d 像素）。Windows 11 默认把它收进隐藏图标区，可拖到任务栏常显",
                cx, cx);
    } else {
        if (!failures) LogLine(L"托盘图标注册失败（错误码 %lu），自动重试", GetLastError());
        if (failures < 5) ++failures;
        retryAt = GetTickCount64() + (2000ULL << (failures - 1));
    }
}

static void RemoveTrayIcon()
{
    if (!g_inTray) return;
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd   = g_hWnd;
    nid.uID    = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_inTray = false;
}

// ============================================================================
//  开机自启（HKCU，无需管理员）
// ============================================================================
static bool SetAutoStart(bool on)
{
    HKEY hk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &hk, NULL) != ERROR_SUCCESS)
        return false;

    bool ok = false;
    if (on) {
        std::wstring cmd = L"\"" + g_exePath + L"\" --tray";
        LONG r = RegSetValueExW(hk, RUN_VALUE, 0, REG_SZ,
                                (const BYTE*)cmd.c_str(),
                                (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
        ok = (r == ERROR_SUCCESS);
    } else {
        LONG r = RegDeleteValueW(hk, RUN_VALUE);
        ok = (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(hk);
    return ok;
}

static bool IsAutoStartEnabled()
{
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return false;
    wchar_t buf[1024];
    DWORD cb = sizeof(buf);
    DWORD type = 0;
    LONG r = RegQueryValueExW(hk, RUN_VALUE, NULL, &type, (BYTE*)buf, &cb);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS) return false;
    // 已存在即视为启用（内容可能是旧路径，下次 --install 会刷新）
    return true;
}

// ----------------------------------------------------------------------------
//  任务计划方式的开机启动（以最高权限运行，可执行待机内存清理等特权操作）
//  创建/删除都需要管理员权限，会自动弹出 UAC 提权对话框
// ----------------------------------------------------------------------------
static const wchar_t* TASK_NAME     = L"MemTuner";
static const wchar_t* TASK_FILEPATH = L"C:\\Windows\\System32\\Tasks\\MemTuner";

static bool IsTaskInstalled()
{
    return GetFileAttributesW(TASK_FILEPATH) != INVALID_FILE_ATTRIBUTES;
}

static bool RunSchtasksElevated(const std::wstring& params)
{
    SHELLEXECUTEINFOW sei;
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize       = sizeof(sei);
    sei.fMask        = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb       = L"runas";                 // 触发 UAC 提权
    sei.lpFile       = L"schtasks.exe";
    sei.lpParameters = params.c_str();
    sei.nShow        = SW_HIDE;

    if (!ShellExecuteExW(&sei)) return false;
    WaitForSingleObject(sei.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return code == 0;
}

static bool InstallStartupTask()
{
    // /TR 里需要内嵌引号，用 \" 转义，schtasks 自己的解析器能正确处理
    std::wstring tr = L"/Create /TN \"" + std::wstring(TASK_NAME) +
                      L"\" /SC ONLOGON /RL HIGHEST /F /TR \"\\\"" +
                      g_exePath + L"\\\" --tray\"";
    return RunSchtasksElevated(tr);
}

static bool UninstallStartupTask()
{
    std::wstring tr = L"/Delete /TN \"" + std::wstring(TASK_NAME) + L"\" /F";
    return RunSchtasksElevated(tr);
}

// ============================================================================
//  检测主循环
// ============================================================================
// 把自己的工作集压到最小，常驻占用稳定在 1~2 MB
static void SelfTrimNow()
{
    if (!g_cfg.selfTrim) return;
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}
static HANDLE worker = NULL;
static Job pending{};
static bool closing = false;
static unsigned sampleIndex = 3;
static int recoveryBase = 0;
constexpr UINT_PTR IDT_WORK = 10;

static bool ArmTimer(HWND hwnd, UINT_PTR id, UINT delay, TIMERPROC callback)
{
    if (SetTimer(hwnd, id, delay, callback)) return true;
    LogLine(L"定时器 %llu 创建失败，错误码 %lu", (unsigned long long)id, GetLastError());
    return false;
}

static unsigned __stdcall OptimizeWorker(void*)
{
    return DoOptimize(pending) ? 0 : 1;
}

static bool Fullscreen(HWND window)
{
    wchar_t cls[64]{};
    if (!window || !GetClassNameW(window, cls, 64) || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"Progman") || !wcscmp(cls, L"Shell_TrayWnd")) return false;
    RECT rect{};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!window || window == GetShellWindow() || window == GetDesktopWindow() ||
        !GetWindowRect(window, &rect) ||
        !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    const RECT& m = monitor.rcMonitor;
    return rect.left <= m.left && rect.top <= m.top && rect.right >= m.right && rect.bottom >= m.bottom;
}

// 只保护触发时的前台 PID。轻度策略禁用全局修剪、写回、待机清理及升级。
static bool ProtectGame(PassPolicy& policy, HWND front)
{
    if (!GetWindowThreadProcessId(front,&policy.foreground) || !policy.foreground ||
        !g_cfg.trimWorkingSets) {
        LogLine(L"全屏保护：无法确认前台进程或已关闭工作集修剪，跳过");
        return false;
    }
    policy.strategy=STRAT_GENTLE;
    policy.adaptive=true;
    LogLine(L"全屏保护：仅修剪后台非外壳进程，跳过 PID %lu",policy.foreground);
    return true;
}

static HWND dashboard;
static std::wstring lastAction;
static void StartClean(const wchar_t* reason, bool automatic, bool adaptiveAllowed, bool standby=false)
{
    if (worker || closing) { LogLine(L"%ls跳过：清理中或正在退出", reason); return; }
    if (standby && !IsElevated()) {
        lastAction=L"仅清待机列表需要管理员权限，请从托盘菜单以管理员身份重启。";
        LogLine(L"%ls",lastAction.c_str());
        if (dashboard) InvalidateRect(dashboard,NULL,FALSE);
        return;
    }
    MemInfo mi = GetMemInfo();
    if (!mi.totalMB || (automatic && g_paused)) { LogLine(L"%ls跳过：暂停或读数无效", reason); return; }
    PassPolicy policy{g_cfg.strategy, 0, adaptiveAllowed && g_cfg.AdaptiveCleaning};
    HWND front = GetForegroundWindow();
    bool full = !standby && Fullscreen(front);
    if (automatic && mi.loadPct < g_cfg.EmergencyMemoryPercent) {
        if (g_cfg.DeferWhenFullscreen && full) {
            LogLine(L"%ls跳过：前台全屏", reason);
            return;
        }
        if (g_cfg.ProtectForegroundProcess && front) GetWindowThreadProcessId(front, &policy.foreground);
    }
    if (full && g_cfg.gameGuard) {
        if (!ProtectGame(policy,front)) {
            lastAction=L"全屏保护：无法确认前台进程或已关闭工作集修剪，本轮跳过。";
            return;
        }
    } else if (policy.adaptive && mi.loadPct < 85 && mi.loadPct < g_cfg.EmergencyMemoryPercent) {
        if (mi.loadPct < 60) { LogLine(L"%ls跳过：低于分级下限", reason); return; }
        policy.strategy = (std::min)(policy.strategy, int(mi.loadPct < 75 ? STRAT_GENTLE : STRAT_BALANCED));
    }
    pending = Job{};
    pending.standby = standby;
    lastAction.clear();
    pending.reason = reason;
    pending.policy = policy;
    if (!ArmTimer(g_hWnd, IDT_WORK, 200, NULL)) return;
    lastAction=L"正在清理…";
    worker = (HANDLE)_beginthreadex(NULL, 0, OptimizeWorker, NULL, 0, NULL);
    if (!worker) {
        KillTimer(g_hWnd, IDT_WORK);
        lastAction=L"清理线程创建失败，请查看日志。";
        LogLine(L"清理线程创建失败，errno=%d", errno);
    }
}

static void FinishClean()
{
    if (!worker || WaitForSingleObject(worker, 0) != WAIT_OBJECT_0) return;
    CloseHandle(worker);
    worker = NULL;
    KillTimer(g_hWnd, IDT_WORK);
    if (pending.finished) {
        g_lastOptTick = pending.finished;
        sampleIndex = g_cfg.MonitorRecovery && !pending.standby ? 0 : 3;
        recoveryBase = pending.after;
    }
    lastAction = pending.message[0] ? pending.message : L"清理未完成，请查看日志。";
    if (pending.notify && !closing && !Fullscreen(GetForegroundWindow())) ShowTrayBalloon(pending.message);
    if (dashboard) InvalidateRect(dashboard,NULL,FALSE);
    SelfTrimNow();
    if (closing) DestroyWindow(g_hWnd);
}

static void SampleRecovery()
{
    static const unsigned minutes[] = {1, 5, 10};
    if (worker || sampleIndex >= 3 || !g_cfg.MonitorRecovery) return;
    ULONGLONG elapsed = GetTickCount64() - g_lastOptTick;
    if (elapsed < minutes[sampleIndex] * 60000ULL) return;
    MemInfo mi = GetMemInfo();
    if (!mi.totalMB) return;
    LogLine(L"清理后 %llu 秒：占用 %d%%（变化 %+d 个百分点），可用 %llu MB",
            elapsed / 1000, mi.loadPct, mi.loadPct - recoveryBase, mi.availMB);
    do { ++sampleIndex; } while (sampleIndex < 3 && elapsed >= minutes[sampleIndex] * 60000ULL);
}


// 计算下一次检测该等多久。
// 【为什么不能继续沿用固定周期定时器】冷却（默认 600 秒）恰好是检测周期（默认 300 秒）
// 的 2 倍，而一次优化本身要跑十几秒，于是循环里总有一次检测正好卡在"冷却还差十几秒"上。
// 实测 183 轮：99 次冷却跳过里有 79 次剩余不足 60 秒（中位仅 14 秒），而固定周期会让这次
// 清理再白等整整一个检测间隔，把实际优化周期从配置的 600 秒拖到约 900 秒。
// 这里按"离冷却结束还差多久"安排下一次检测：只可能缩短，不会延长。
static ULONGLONG NextCheckDelayMs(ULONGLONG cooldownLeftMs)
{
    ULONGLONG normal = (ULONGLONG)g_cfg.checkIntervalSec * 1000ULL;
    if (cooldownLeftMs == 0) return normal;      // 不在冷却期内，按正常间隔
    ULONGLONG want = cooldownLeftMs + 1000ULL;   // 冷却结束后再给 1 秒余量
    return want < normal ? want : normal;
}

static void RearmCheckTimer(HWND hWnd, ULONGLONG delayMs)
{
    if (delayMs < 1000ULL) delayMs = 1000ULL;              // 不许忙等
    if (delayMs > 0x7FFFFFFFULL) delayMs = 0x7FFFFFFFULL;  // SetTimer 的上限
    KillTimer(hWnd, IDT_CHECK);
    ArmTimer(hWnd, IDT_CHECK, (UINT)delayMs, NULL);
}

// 返回本轮结束时"离冷却期结束还剩多少毫秒"：0 表示不在冷却期内（已优化或未达阈值）。
static ULONGLONG DoCheck(HWND hWnd)
{
    (void)hWnd;

    // 保险丝：若托盘图标因故未注册成功（资源管理器重启、句柄未就绪等），每轮补一次
    if (g_cfg.enableTray && !g_inTray) AddTrayIcon();

    MemInfo mi = GetMemInfo();
    g_lastPct = mi.loadPct;
    RefreshIcon(mi.loadPct);

    ULONGLONG cooldownLeftMs = 0;

    if (!g_paused && mi.loadPct >= g_cfg.thresholdPct) {
        ULONGLONG now        = GetTickCount64();
        ULONGLONG cooldownMs = (ULONGLONG)g_cfg.cooldownSec * 1000ULL;
        if (g_lastOptTick != 0 && (now - g_lastOptTick) < cooldownMs) {
            cooldownLeftMs = cooldownMs - (now - g_lastOptTick);
            LogLine(L"内存占用 %d%% 已超阈值 %d%%，但仍在冷却期内（剩余约 %llu 秒），本轮跳过",
                    mi.loadPct, g_cfg.thresholdPct, cooldownLeftMs / 1000ULL);
        } else {
            LogLine(L"内存占用 %d%% 达到阈值 %d%%，触发优化", mi.loadPct, g_cfg.thresholdPct);
            StartClean(L"阈值清理", true, true);
        }
    }

    // 本轮工作结束，把自己交还给系统
    if (!worker) SelfTrimNow();
    return cooldownLeftMs;
}

static void OnTimer(HWND hWnd)
{
    g_firstCheckDone = true;
    ULONGLONG leftMs = DoCheck(hWnd);
    // 每轮都重排，而不是让"提前唤醒去接冷却尾巴"把定时器永久留在短周期上
    RearmCheckTimer(hWnd, NextCheckDelayMs(leftMs));
}

// ---------------------------------------------------------------------------
// 开机清理保留原策略，遵守暂停及全屏设置。
static void DoBootClean(HWND hWnd)
{
    KillTimer(hWnd, IDT_BOOT);

    StartClean(L"开机清理", true, false);
    // 开机清理代替了首次检测，之后转入正常间隔
    g_firstCheckDone = true;
    KillTimer(hWnd, IDT_CHECK);
    ArmTimer(hWnd, IDT_CHECK, (UINT)(g_cfg.checkIntervalSec * 1000), NULL);
}

// ---------------------------------------------------------------------------
// 定时检查与阈值检测共享冷却时间，可单独关闭。
static void DoScheduledClean(HWND)
{
    if (!g_cfg.schedCleanEnabled) return;
    MemInfo mi = GetMemInfo();
    if (!mi.totalMB) return;
    if (g_cfg.ScheduledRespectCooldown && g_lastOptTick &&
        GetTickCount64() - g_lastOptTick < g_cfg.cooldownSec * 1000ULL) {
        LogLine(L"定时清理跳过：仍在冷却期");
        return;
    }
    if (mi.loadPct < g_cfg.ScheduledMinMemoryPercent) {
        LogLine(L"定时清理跳过：当前 %d%%，低于 %d%%", mi.loadPct, g_cfg.ScheduledMinMemoryPercent);
        return;
    }
    LogLine(L"定时清理触发（每 %d 分钟）：当前占用 %d%%", g_cfg.schedCleanMin, mi.loadPct);
    StartClean(L"定时清理", true, true);
}
// ============================================================================
//  托盘菜单
// ============================================================================

// 监控窗口只在可见时采样。分页文件取实际分配页，不把提交量当作磁盘占用。

static bool hotkeyActive;
static bool startVisible;

static constexpr int HOTKEY_CLEAN = 71;
static constexpr int ID_APPLY = 3000, ID_THRESHOLD = 3001, ID_INTERVAL = 3002, ID_KEY = 3003, ID_MODE = 3004, ID_GUARD = 3005;

static bool ParseShortcut(std::wstring key, UINT& mods, UINT& vk)
{
    key = ToLowerW(key);
    TrimW(key);
    mods = MOD_NOREPEAT;
    vk = 0;
    size_t cut;
    while ((cut = key.find(L'+')) != std::wstring::npos) {
        auto part = key.substr(0, cut);
        TrimW(part);
        if (part == L"ctrl") mods |= MOD_CONTROL;
        else if (part == L"alt") mods |= MOD_ALT;
        else if (part == L"shift") mods |= MOD_SHIFT;
        else return false;
        key.erase(0, cut + 1);
    }
    TrimW(key);
    if (key.size() == 1 && ((key[0] >= 'a' && key[0] <= 'z') || (key[0] >= '0' && key[0] <= '9')))
        vk = towupper(key[0]);
    else if (key.size() >= 2 && key[0] == 'f') {
        wchar_t* end = nullptr;
        long n = wcstol(key.c_str()+1, &end, 10);
        if (!*end && n >= 1 && n <= 11) vk = VK_F1 + n - 1;
    }
    return vk && (mods & (MOD_CONTROL | MOD_ALT));
}

static void BindShortcut()
{
    if (hotkeyActive && !UnregisterHotKey(g_hWnd, HOTKEY_CLEAN))
        LogLine(L"注销全局热键失败 %lu", GetLastError());
    hotkeyActive = false;
    if (ToLowerW(g_cfg.shortcut) == L"off") return;
    UINT mods, vk;
    if (!ParseShortcut(g_cfg.shortcut, mods, vk)) {
        LogLine(L"热键格式无效：%ls", g_cfg.shortcut.c_str());
        return;
    }
    hotkeyActive = RegisterHotKey(g_hWnd, HOTKEY_CLEAN, mods, vk) != FALSE;
    if (!hotkeyActive) LogLine(L"注册热键 %ls 失败，可能已占用（%lu）", g_cfg.shortcut.c_str(), GetLastError());
}

struct Paging { ULONGLONG used, total; };
static BOOL CALLBACK CountPages(void* ctx, PENUM_PAGE_FILE_INFORMATION info, LPCWSTR)
{
    auto& pages = *static_cast<Paging*>(ctx);
    pages.used += info->TotalInUse;
    pages.total += info->TotalSize;
    return TRUE;
}
struct HeavyProcess { SIZE_T ws; DWORD pid; wchar_t name[MAX_PATH]; };
struct MonitorData {
    MemInfo ram{};
    Paging pages{};
    bool readable = false;
    int count = 0;
    struct Point { double ram, disk; ULONGLONG tick; } history[61]{};
    HeavyProcess top[5]{};
    ULONGLONG nextScan = 0;
};
static MonitorData live;

static void ScanTop()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) { LogLine(L"监控枚举失败 %lu", GetLastError()); return; }
    for (auto& p : live.top) p = {};
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    if (Process32FirstW(snap, &e)) do {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
        if (!h) continue;
        PROCESS_MEMORY_COUNTERS m{};
        BOOL ok = GetProcessMemoryInfo(h, &m, sizeof(m));
        CloseHandle(h);
        if (!ok || m.WorkingSetSize <= live.top[4].ws) continue;
        int i = 4;
        while (i && m.WorkingSetSize > live.top[i-1].ws) {
            live.top[i] = live.top[i-1];
            --i;
        }
        live.top[i].pid = e.th32ProcessID;
        live.top[i].ws = m.WorkingSetSize;
        lstrcpynW(live.top[i].name, e.szExeFile, MAX_PATH);
    } while (Process32NextW(snap, &e));
    else LogLine(L"监控快照读取失败 %lu", GetLastError());
    CloseHandle(snap);
}

static void SampleDashboard(HWND w)
{
    if (IsIconic(w) || (g_cfg.gameGuard && Fullscreen(GetForegroundWindow()))) return;
    auto now = GetTickCount64();
    live.ram = GetMemInfo();
    live.pages = {};
    bool ok = EnumPageFilesW(CountPages, &live.pages) != FALSE;
    static bool failed;
    if (!ok && !failed) LogLine(L"分页文件读取失败 %lu", GetLastError());
    failed = !ok;
    live.readable = ok;
    if (live.count == 61) {
        memmove(live.history, live.history + 1, 60 * sizeof(live.history[0]));
        --live.count;
    }
    live.history[live.count++] = {live.ram.totalMB ? 100.0 * live.ram.usedMB / live.ram.totalMB : -1,
        ok && live.pages.total ? 100.0 * live.pages.used / live.pages.total : -1, now};
    if (!worker && now >= live.nextScan) { ScanTop(); live.nextScan = now + 5000; }
    InvalidateRect(w, NULL, FALSE);
}

static int dpi = 96;
static int Px(int n) { return MulDiv(n, dpi, 96); }
static HFONT fonts[3];
static constexpr COLORREF ink=RGB(22,38,59), muted=RGB(81,100,125),
    teal=RGB(0,118,103), purple=RGB(105,74,196), red=RGB(187,45,62),
    paper=RGB(255,255,255), canvas=RGB(239,244,248), edge=RGB(219,228,236);
static void Panel(HDC dc,int x,int y,int width,int height,COLORREF color,int radius=10)
{
    auto brush=SelectObject(dc,GetStockObject(DC_BRUSH));
    auto pen=SelectObject(dc,GetStockObject(NULL_PEN));
    SetDCBrushColor(dc,color);
    RoundRect(dc,Px(x),Px(y),Px(x+width)+1,Px(y+height)+1,Px(2*radius),Px(2*radius));
    SelectObject(dc,brush);
    SelectObject(dc,pen);
}
static void Box(HDC dc, int x, int y, int width, int height, COLORREF color)
{
    RECT r{Px(x),Px(y),Px(x+width),Px(y+height)};
    SetDCBrushColor(dc,color);
    FillRect(dc,&r,(HBRUSH)GetStockObject(DC_BRUSH));
}
static void Label(HDC dc, int x, int y, int width, const std::wstring& s, COLORREF color=ink,
                  int font=0, UINT align=DT_LEFT)
{
    RECT r{Px(x),Px(y),Px(x+width),Px(y+(font==2?36:22))};
    SelectObject(dc,fonts[font]);
    SetTextColor(dc,color);
    DrawTextW(dc,s.c_str(),-1,&r,DT_SINGLELINE|DT_NOPREFIX|DT_VCENTER|DT_END_ELLIPSIS|align);
}
static void PaintMonitor(HDC dc)
{
    const auto& m = live.ram;
    bool alert = m.loadPct >= 90;
    COLORREF accent = alert ? red : teal;
    Box(dc,0,0,630,618,canvas);
    SetBkMode(dc,TRANSPARENT);
    Box(dc,0,0,630,58,alert?RGB(142,34,53):ink);
    for (int i=0;i<4;++i) {
        const int bars[]={9,17,13,23};
        Panel(dc,21+i*6,40-bars[i],4,bars[i],alert?paper:RGB(83,224,193),2);
    }
    Label(dc,56,17,108,L"MemTuner",paper,1);
    Label(dc,163,18,116,L"实时监控",RGB(201,216,235));
    Label(dc,279,18,330,alert ? L"内存警报   /   90% 以上" :
        worker ? L"正在清理…" : g_paused ? L"自动监控已暂停" :
        IsElevated() ? L"自动监控中    ·    管理员" : L"自动监控中    ·    普通权限",
        alert?paper:RGB(135,238,214),0,DT_RIGHT);
    Panel(dc,18,70,594,195,paper);
    Box(dc,307,85,1,47,edge);
    SYSTEM_INFO sys{};
    GetSystemInfo(&sys);
    for (int j=0;j<2;++j) {
        int x = 36 + j*292;
        COLORREF c = j ? purple : accent;
        Panel(dc,x,88,9,9,c,5);
        Label(dc,x+16,81,122,j?L"分页文件":L"物理内存",c,1);
        double pct = live.count ? (j?live.history[live.count-1].disk:live.history[live.count-1].ram) : -1;
        wchar_t text[96];
        if (pct >= 0) {
            swprintf(text,96,L"%.1f%%",pct);
            Label(dc,x,103,116,text,c,2);
            double scale = sys.dwPageSize / 1073741824.0;
            swprintf(text,96,L"%.2f / %.2f GiB",j?live.pages.used*scale:m.usedMB/1024.,
                     j?live.pages.total*scale:m.totalMB/1024.);
            Label(dc,x+111,112,159,text,muted,0,DT_RIGHT);
        } else Label(dc,x,110,230,j && live.readable ? L"未启用" : L"无法读取",muted);
    }
    for (int i=0;i<=4;++i) {
        Box(dc,36,149+21*i,516,1,edge);
        if (!(i%2)) Label(dc,554,138+21*i,40,std::to_wstring(100-25*i)+L"%",muted,0,DT_RIGHT);
    }
    for (int j=0;j<2 && live.count;++j) {
        HPEN pen = CreatePen(PS_SOLID,Px(2),j?purple:accent);
        HGDIOBJ old = SelectObject(dc,pen);
        bool cont = false;
        for (int i=0;i<live.count;++i) {
            const auto& p = live.history[i];
            auto age = live.history[live.count-1].tick-p.tick;
            double v = j?p.disk:p.ram;
            if (age>60000 || v<0) { cont=false; continue; }
            int x=Px(551-int(age*515/60000)), y=Px(233-int(v*.84));
            if (cont && p.tick-live.history[i-1].tick<3500) LineTo(dc,x,y);
            else MoveToEx(dc,x,y,NULL);
            if (i==live.count-1) {
                auto brush=SelectObject(dc,GetStockObject(DC_BRUSH));
                SetDCBrushColor(dc,j?purple:accent);
                Ellipse(dc,x-Px(3),y-Px(3),x+Px(3),y+Px(3));
                SelectObject(dc,brush);
            }
            cont=true;
        }
        SelectObject(dc,old); DeleteObject(pen);
    }
    Label(dc,36,238,120,L"60 秒前",muted);
    Label(dc,221,238,150,L"30 秒前",muted,0,DT_CENTER);
    Label(dc,432,238,120,L"现在",muted,0,DT_RIGHT);
    Panel(dc,18,275,594,162,paper);
    Label(dc,36,284,262,L"内存占用前五名",ink,1);
    Label(dc,276,284,80,L"PID",muted,0,DT_RIGHT);
    Label(dc,378,284,216,L"工作集  /  MiB",muted,0,DT_RIGHT);
    for (int i=0;i<5;++i) {
        const auto& p=live.top[i];
        if (!p.pid) continue;
        int y=309+24*i;
        Label(dc,36,y,28,L"0"+std::to_wstring(i+1),muted);
        Label(dc,66,y,206,p.name);
        Label(dc,276,y,80,std::to_wstring(p.pid),muted,0,DT_RIGHT);
        Panel(dc,380,y+8,128,6,edge,3);
        Panel(dc,380,y+8,(std::max)(3,int(128.*p.ws/live.top[0].ws)),6,accent,3);
        Label(dc,510,y,84,std::to_wstring(p.ws/1048576),ink,0,DT_RIGHT);
    }
    Panel(dc,18,447,594,87,paper);
    Label(dc,32,460,72,L"触发阈值");
    Label(dc,164,460,20,L"%");
    Label(dc,200,460,80,L"定时间隔");
    Label(dc,340,460,128,L"分钟（0 关闭）");
    Label(dc,32,498,76,L"全局热键");
    Label(dc,22,540,586,lastAction.empty() ? L"热键  "+g_cfg.shortcut+
          (hotkeyActive ? (g_cfg.standbyKey?L"  ·  仅清待机列表":L"  ·  立即优化") :
           ToLowerW(g_cfg.shortcut)==L"off"?L"  ·  已关闭":L"  ·  不可用，请检查配置或按键冲突") : lastAction, muted);
}

static void SyncFields(HWND w)
{
    SetDlgItemTextW(w,ID_KEY,g_cfg.shortcut.c_str());
    CheckDlgButton(w,ID_GUARD,g_cfg.gameGuard?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(w,ID_MODE,g_cfg.standbyKey?BST_CHECKED:BST_UNCHECKED);
    SetDlgItemInt(w, ID_THRESHOLD, g_cfg.thresholdPct, FALSE);
    SetDlgItemInt(w, ID_INTERVAL, g_cfg.schedCleanEnabled ? g_cfg.schedCleanMin : 0, FALSE);
}

static bool SaveSchedule(HWND w)
{
    BOOL a,b;
    UINT threshold=GetDlgItemInt(w,ID_THRESHOLD,&a,FALSE);
    UINT interval=GetDlgItemInt(w,ID_INTERVAL,&b,FALSE);
    if (!a || !b || threshold<10 || threshold>99 || (interval && (interval<5 || interval>1440))) {
        lastAction=L"阈值范围 10–99%，间隔范围 5–1440 分钟，填 0 关闭定时。";
        return false;
    }
    if (worker) { lastAction=L"清理结束后请再次保存。"; return false; }
    wchar_t key[64]{};
    GetDlgItemTextW(w,ID_KEY,key,64);
    std::wstring shortcut=key;
    TrimW(shortcut);
    if (shortcut.empty()) shortcut=L"Off";
    if (ToLowerW(shortcut)!=L"off") {
        UINT mods,vk;
        if (!ParseShortcut(shortcut,mods,vk)) {
            lastAction=L"请用 Ctrl 或 Alt 搭配字母、数字、F1–F11，可加 Shift。填 Off 关闭。";
            return false;
        }
        if (!hotkeyActive || ToLowerW(shortcut)!=ToLowerW(g_cfg.shortcut)) {
            UINT curMod=0,curVk=0;
            if (!hotkeyActive || !ParseShortcut(g_cfg.shortcut,curMod,curVk) || curMod!=mods || curVk!=vk) {
                if (!RegisterHotKey(g_hWnd,72,mods,vk)) {
                    LogLine(L"热键预检失败 %lu",GetLastError());
                    lastAction=L"热键被占用或系统不支持，请更换组合。原设置未更改。";
                    return false;
                }
                UnregisterHotKey(g_hWnd,72);
            }
        }
    }
    auto data=ReadWholeFileA(g_iniPath);
    if (data.empty() || data.size() >= 4*1024*1024 || WToUtf8(Utf8ToW(data)) != data) return false;
    // 只改用户编辑的键，保留现有注释、顺序及其他配置。
    auto replace=[&](const std::string& key,const std::string& value) {
        for (size_t p=0;p<data.size();) {
            auto e=data.find('\n',p);
            auto line=data.substr(p,e-p);
            auto eq=line.find('=');
            auto k=line.substr(0,eq);
            TrimA(k);
            if (eq!=std::string::npos && !_stricmp(k.c_str(),key.c_str())) {
                data.replace(p+eq+1,line.size()-eq-1," "+value+(line.back()=='\r'?"\r":""));
                return;
            }
            if (e==std::string::npos) break;
            p=e+1;
        }
        data+="\r\n"+key+" = "+value+"\r\n";
    };
    replace("CleanHotkey",WToUtf8(shortcut));
    replace("GameGuard",IsDlgButtonChecked(w,ID_GUARD)==BST_CHECKED?"true":"false");
    replace("HotkeyStandbyOnly",IsDlgButtonChecked(w,ID_MODE)==BST_CHECKED?"true":"false");
    replace("MemoryThresholdPercent",std::to_string(threshold));
    replace("ScheduledCleanEnabled",interval?"true":"false");
    if (interval) replace("ScheduledCleanIntervalMinutes",std::to_string(interval));
    auto tmp=g_iniPath+L".tmp";
    if (!WriteWholeFileU8(tmp,L"\ufeff"+Utf8ToW(data)) ||
        !MoveFileExW(tmp.c_str(),g_iniPath.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return false;
    SendMessageW(g_hWnd,WM_COMMAND,IDM_RELOAD_CFG,0);
    return true;
}

static LRESULT CALLBACK MonitorProc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch(msg) {
    case WM_CREATE: {
        live = {};
        lastAction.clear();
        for(int i=0;i<3;++i)
            fonts[i]=CreateFontW(-Px(i==2?26:i==1?16:14),0,0,0,i?600:400,FALSE,FALSE,FALSE,
                DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
        auto child=[&](int id,const wchar_t* name,int x,int y,int width,bool edit=false) {
            HWND h=CreateWindowExW(0,edit?L"EDIT":L"BUTTON",name,
                WS_CHILD|WS_VISIBLE|WS_TABSTOP|(edit?(WS_BORDER|(id==ID_KEY?ES_AUTOHSCROLL:ES_NUMBER|ES_CENTER)):((id==ID_MODE||id==ID_GUARD)?BS_AUTOCHECKBOX:BS_OWNERDRAW)),
                Px(x),Px(y),Px(width),Px(30),w,(HMENU)(INT_PTR)id,g_hInst,NULL);
            if (!h) { LogLine(L"创建监控控件失败 %lu",GetLastError()); return; }
            SendMessageW(h,WM_SETFONT,(WPARAM)fonts[0],TRUE);
        };
        child(ID_THRESHOLD,L"",101,456,56,true);
        child(ID_INTERVAL,L"",269,456,64,true);
        child(ID_GUARD,L"全屏游戏保护",478,456,120);
        child(ID_KEY,L"",101,494,199,true);
        SendDlgItemMessageW(w,ID_KEY,EM_SETLIMITTEXT,40,0);
        child(ID_MODE,L"热键仅清待机列表",316,494,156);
        child(ID_APPLY,L"保存设置",478,494,118);
        child(IDM_OPT_NOW,L"立即优化",18,570,141);
        child(IDM_STANDBY,L"仅清待机列表",169,570,141);
        child(IDM_OPEN_CFG,L"高级配置",320,570,141);
        child(IDM_RELOAD_CFG,L"重载配置",471,570,141);
        SyncFields(w);
        SampleDashboard(w);
        ArmTimer(w,1,1000,NULL);
        return 0;
    }
    case WM_SIZE:
        if (wp==SIZE_MINIMIZED) KillTimer(w,1);
        else if (dashboard) { SampleDashboard(w); ArmTimer(w,1,1000,NULL); }
        return 0;
    case WM_TIMER: SampleDashboard(w); return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetBkColor((HDC)wp,paper);
        SetTextColor((HDC)wp,ink);
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    case WM_DRAWITEM: {
        auto& item=*reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (item.CtlType!=ODT_BUTTON) break;
        HDC dc=item.hDC;
        int saved=SaveDC(dc);
        bool primary=item.CtlID==IDM_OPT_NOW, apply=item.CtlID==ID_APPLY;
        bool down=item.itemState&ODS_SELECTED;
        int width=apply?118:141;
        Box(dc,0,0,width,30,apply?paper:canvas);
        Panel(dc,0,0,width,30,primary?(down?ink:teal):down?edge:apply?RGB(217,245,237):paper,7);
        wchar_t title[64]{};
        GetWindowTextW(item.hwndItem,title,64);
        SetBkMode(dc,TRANSPARENT);
        Label(dc,0,4,width,title,primary?paper:apply?teal:ink,0,DT_CENTER);
        if (item.itemState&ODS_FOCUS) {
            RECT rect=item.rcItem;
            InflateRect(&rect,-3,-3);
            DrawFocusRect(dc,&rect);
        }
        RestoreDC(dc,saved);
        return TRUE;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc=BeginPaint(w,&ps);
        HDC back=CreateCompatibleDC(dc);
        HBITMAP bitmap=CreateCompatibleBitmap(dc,Px(630),Px(618));
        if (back && bitmap) {
            HGDIOBJ old=SelectObject(back,bitmap);
            PaintMonitor(back);
            BitBlt(dc,0,0,Px(630),Px(618),back,0,0,SRCCOPY);
            SelectObject(back,old);
        } else PaintMonitor(dc);
        if (back) DeleteDC(back);
        if (bitmap) DeleteObject(bitmap);
        EndPaint(w,&ps);
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wp)!=BN_CLICKED) break;
        if (LOWORD(wp)==ID_GUARD || LOWORD(wp)==ID_MODE || LOWORD(wp)==ID_KEY) return 0;
        if (LOWORD(wp)==ID_APPLY) {
            lastAction.clear();
            if (SaveSchedule(w)) lastAction=L"设置已生效。关闭监控窗口后继续在托盘运行。";
            else if (lastAction.empty()) {
                lastAction=L"保存失败，请确认程序目录可写。";
                LogLine(L"监控设置写入失败 %lu",GetLastError());
            }
        } else if (LOWORD(wp)!=ID_THRESHOLD && LOWORD(wp)!=ID_INTERVAL)
            SendMessageW(g_hWnd,WM_COMMAND,LOWORD(wp),0);
        InvalidateRect(w,NULL,FALSE);
        return 0;
    case WM_DESTROY:
        KillTimer(w,1);
        dashboard=NULL;
        for (auto& font: fonts) { if(font) DeleteObject(font); font=NULL; }
        if (!worker) SelfTrimNow();
        return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}

static void OpenMonitor()
{
    if (!dashboard) {
        WNDCLASSW wc{};
        wc.lpfnWndProc=MonitorProc;
        wc.hInstance=g_hInst;
        wc.lpszClassName=L"MemTuner.Monitor";
        wc.hCursor=LoadCursorW(NULL,IDC_ARROW);
        wc.hIcon=LoadIconW(NULL,IDI_APPLICATION);
        if (!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) {
            LogLine(L"注册监控窗口失败 %lu",GetLastError()); return;
        }
        HDC dc=GetDC(NULL);
        dpi=GetDeviceCaps(dc,LOGPIXELSX);
        ReleaseDC(NULL,dc);
        RECT area{};
        SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0);
        if (area.bottom-area.top>100)
            dpi=(std::min)(dpi,int((area.bottom-area.top-64)*96/618));
        DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN;
        RECT r{0,0,Px(630),Px(618)};
        AdjustWindowRect(&r,style,FALSE);
        int width=r.right-r.left,height=r.bottom-r.top;
        dashboard=CreateWindowW(wc.lpszClassName,L"MemTuner v" MT_WIDEN(MT_VERSION) L"  ·  " MT_WIDEN(MT_AUTHOR),style,
            (area.left+area.right-width)/2,(area.top+area.bottom-height)/2,
            width,height,NULL,NULL,g_hInst,NULL);
        if (!dashboard) { LogLine(L"创建监控窗口失败 %lu",GetLastError()); return; }
    }
    ShowWindow(dashboard,SW_RESTORE);
    SetForegroundWindow(dashboard);
}


static void ShowTrayMenu(HWND hWnd)
{
    POINT pt;
    GetCursorPos(&pt);

    MemInfo mi = GetMemInfo();
    std::wstring stText = FormatMemStatus(mi);

    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | MF_DISABLED, IDM_STATUS, stText.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m,MF_STRING,IDM_MONITOR,L"实时监控与设置");
    AppendMenuW(m,MF_STRING,IDM_STANDBY,L"仅清待机列表（管理员）");
    AppendMenuW(m, MF_STRING, IDM_OPT_NOW, L"立即执行内存优化");
    if (!IsElevated())
        AppendMenuW(m, MF_STRING, IDM_ELEVATE, L"以管理员权限重启（解锁深度清理）");
    AppendMenuW(m, MF_STRING | (g_paused ? MF_CHECKED : 0), IDM_PAUSE,
                g_paused ? L"恢复自动监控" : L"暂停自动监控");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (IsAutoStartEnabled() ? MF_CHECKED : 0),
                IDM_AUTOSTART, L"开机自动启动");
    AppendMenuW(m, MF_STRING | (IsTaskInstalled() ? MF_CHECKED : 0),
                IDM_TASKSTART, L"开机自动启动（计划任务方式）");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_OPEN_CFG, L"打开配置文件");
    AppendMenuW(m, MF_STRING, IDM_RELOAD_CFG, L"重新加载配置");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"关于 MemTuner");
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"退出");

    SetForegroundWindow(hWnd);
    TrackPopupMenu(m, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_LEFTBUTTON,
                   pt.x, pt.y, 0, hWnd, NULL);
    PostMessage(hWnd, WM_NULL, 0, 0);
    DestroyMenu(m);

    SelfTrimNow();
}

static void OpenConfigFile()
{
    if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES)
        WriteWholeFileU8(g_iniPath, kDefaultIniText);
    ShellExecuteW(NULL, L"open", L"notepad.exe", g_iniPath.c_str(), NULL, SW_SHOWNORMAL);
}

static void ShowAbout(HWND hWnd)
{
    MemInfo mi = GetMemInfo();
    wchar_t buf[1024];
    _snwprintf(buf, 1023,
        MT_CREDIT
        MT_WIDEN(MT_COPYRIGHT) L"\n"
        L"请从官方 Releases 下载并核对 SHA-256。谨防冒名收费。\n"
        L"\n"
        L"当前状态：%s\n"
        L"检测间隔：每 %d 秒\n"
        L"触发阈值：%d%%\n"
        L"回落目标：%d%%\n"
        L"优化策略：%s\n"
        L"已执行优化：%d 次\n"
        L"管理员权限：%s\n"
        L"\n"
        L"配置文件：%s\n"
        L"日志文件：%s\n"
        L"\n"
        L"本程序完全离线运行，不发起任何网络连接。",
        FormatMemStatus(mi).c_str(),
        g_cfg.checkIntervalSec,
        g_cfg.thresholdPct,
        g_cfg.recoverTargetPct,
        g_cfg.strategyText.c_str(),
        g_totalOpts.load(),
        IsElevated() ? L"是" : L"否（部分功能受限）",
        g_iniPath.c_str(),
        g_logPath.c_str());
    buf[1023] = L'\0';

    MessageBoxW(hWnd, buf, L"关于 MemTuner v" MT_WIDEN(MT_VERSION), MB_OK | MB_ICONINFORMATION);
}

// ============================================================================
//  窗口过程
// ============================================================================
static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
        // 【重要】Windows 是在 CreateWindowExW 返回“之前”同步派发 WM_CREATE 的，
        // 所以此时全局 g_hWnd 仍是 NULL。托盘图标必须以有效窗口句柄注册，
        // 否则 Shell_NotifyIcon 会静默失败、图标永远不出现。这里先把它补上。
        g_hWnd = hWnd;
        BindShortcut();
        g_firstCheckDone = false;
        if (g_cfg.bootCleanEnabled) {
            // 启动后先安排一次"开机清理"；首次常规检测排在它之后，避免刚清完又立刻优化
            int d = g_cfg.bootCleanDelaySec;
            if (d < 5) d = 5;
            ArmTimer(hWnd, IDT_BOOT,  (UINT)d * 1000, NULL);
            ArmTimer(hWnd, IDT_CHECK, (UINT)(d * 1000 + 5000), NULL);
        } else {
            ArmTimer(hWnd, IDT_CHECK, (UINT)(g_cfg.firstDelaySec * 1000 + 1000), NULL);
        }
        // 定时自动清理：与检测、开机清理各用各的定时器，互不干扰
        if (g_cfg.schedCleanEnabled)
            ArmTimer(hWnd, IDT_SCHED, (UINT)g_cfg.schedCleanMin * 60000U, NULL);
        // 图标数字的独立刷新节奏：检测间隔可能是 5 分钟，但图标要一直是"实时"的
        ArmTimer(hWnd, IDT_ICON, (UINT)(g_cfg.iconRefreshSec * 1000), NULL);
        AddTrayIcon();
        {
            MemInfo mi = GetMemInfo();
            g_lastPct = mi.loadPct;
            RefreshIcon(mi.loadPct);
        }
        // 常驻期间保持极小的内存足迹
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        LogLine(L"MemTuner 已启动。间隔 %d 秒 / 阈值 %d%% / 策略 %s / 管理员权限 %s",
                g_cfg.checkIntervalSec, g_cfg.thresholdPct,
                g_cfg.strategyText.c_str(), IsElevated() ? L"是" : L"否");
        if (g_cfg.bootCleanEnabled)
            LogLine(L"开机清理已启用：将在启动 %d 秒后自动执行一次完整内存优化",
                    g_cfg.bootCleanDelaySec);
        else
            LogLine(L"开机清理未启用");
        if (g_cfg.schedCleanEnabled)
            LogLine(L"定时自动清理已启用：每 %d 分钟检查一次", g_cfg.schedCleanMin);
        else
            LogLine(L"定时自动清理未启用");
        LogLine(L"累计统计：%ls（%ls）", FormatStatsTotal().c_str(),
                FormatStatsToday().c_str());
        if (g_iniSupplemented > 0)
            LogLine(L"配置文件已自动补充 %d 个新增配置项", g_iniSupplemented);
        return 0;

    case WM_TIMER:
        if (wParam == IDT_WORK) { FinishClean(); return 0; }
        if (closing) return 0;
        SampleRecovery();
        if (wParam == IDT_CHECK) {
            OnTimer(hWnd);
        } else if (wParam == IDT_ICON) {
            // 只刷图标上的数字，不做任何优化动作，开销可忽略
            if (g_inTray) RefreshIcon(GetMemInfo().loadPct);
            else AddTrayIcon();
        } else if (wParam == IDT_BOOT) {
            DoBootClean(hWnd);
        } else if (wParam == IDT_SCHED) {
            DoScheduledClean(hWnd);
        }
        return 0;

    case WM_HOTKEY:
        if (wParam==HOTKEY_CLEAN && hotkeyActive)
            StartClean(L"全局热键",false,false,g_cfg.standbyKey);
        return 0;
    case WM_TRAYICON:
        if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
            ShowTrayMenu(hWnd);
        } else if (LOWORD(lParam)==WM_LBUTTONUP) OpenMonitor();
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case IDM_MONITOR: OpenMonitor(); break;
        case IDM_STANDBY: StartClean(L"手动待机清理",false,false,true); break;
        case IDM_OPT_NOW:
            StartClean(L"手动清理", false, false);
            break;

        case IDM_ELEVATE:
            // 先退出自己再用管理员权限拉起，避免两个实例并存
            if (worker) { ShowTrayBalloon(L"正在清理，请完成后重试"); return 0; }
            if (ElevateSelf(L"--tray")) {
                LogLine(L"已请求以管理员权限重新启动");
                DestroyWindow(hWnd);
            } else {
                ShowTrayBalloon(L"提权被取消，仍以普通权限运行");
            }
            break;

        case IDM_PAUSE:
            g_paused = !g_paused;
            LogLine(L"自动监控已%s", g_paused ? L"暂停" : L"恢复");
            ShowTrayBalloon(g_paused ? L"已暂停自动监控" : L"已恢复自动监控");
            break;

        case IDM_OPEN_CFG:
            OpenConfigFile();
            break;

        case IDM_RELOAD_CFG:
            if (worker) { ShowTrayBalloon(L"正在清理，请完成后重试"); return 0; }
            LoadConfig();
            BindShortcut();
            lastAction.clear();
            if (dashboard) SyncFields(dashboard);
            KillTimer(hWnd, IDT_CHECK);
            g_firstCheckDone = true;
            ArmTimer(hWnd, IDT_CHECK, (UINT)(g_cfg.checkIntervalSec * 1000), NULL);
            // 图标相关设置（是否显示数字、刷新频率、配色分界）同样即时生效
            KillTimer(hWnd, IDT_ICON);
            ArmTimer(hWnd, IDT_ICON, (UINT)(g_cfg.iconRefreshSec * 1000), NULL);
            // 开机清理属于"启动时的一次性动作"：重载配置只处理取消挂起的情况
            if (!g_cfg.bootCleanEnabled) KillTimer(hWnd, IDT_BOOT);
            // 定时清理是周期性的：重载配置后按新间隔重新装配；关掉就撤掉定时器
            KillTimer(hWnd, IDT_SCHED);
            if (g_cfg.schedCleanEnabled)
                ArmTimer(hWnd, IDT_SCHED, (UINT)g_cfg.schedCleanMin * 60000U, NULL);
            if (!g_cfg.enableTray) RemoveTrayIcon(); else AddTrayIcon();
            RefreshIcon(GetMemInfo().loadPct, true);
            LogLine(L"配置已重新加载：间隔 %d 秒 / 阈值 %d%% / 策略 %s / 定时清理 %s",
                    g_cfg.checkIntervalSec, g_cfg.thresholdPct, g_cfg.strategyText.c_str(),
                    g_cfg.schedCleanEnabled ? L"已启用" : L"未启用");
            ShowTrayBalloon(L"配置已重新加载");
            break;

        case IDM_AUTOSTART:
            if (IsAutoStartEnabled()) {
                SetAutoStart(false);
            } else {
                SetAutoStart(true);
            }
            break;

        case IDM_TASKSTART:
            if (IsTaskInstalled()) {
                if (UninstallStartupTask())
                    ShowTrayBalloon(L"已移除计划任务方式的开机启动");
                else
                    ShowTrayBalloon(L"移除失败（可能取消了 UAC 授权）");
            } else {
                if (InstallStartupTask())
                    ShowTrayBalloon(L"已创建计划任务：开机后自动以最高权限启动");
                else
                    ShowTrayBalloon(L"创建失败（需要管理员授权）");
            }
            break;

        case IDM_ABOUT:
            ShowAbout(hWnd);
            break;

        case IDM_EXIT:
            PostMessageW(hWnd, WM_CLOSE, 0, 0);
            break;
        }
        return 0;

    case WM_CLOSE:
        if (worker) { closing = true; return 0; }
        DestroyWindow(hWnd);
        return 0;
    case WM_ENDSESSION:
    case WM_QUERYENDSESSION:
        LogLine(L"系统会话结束，MemTuner 退出");
        return TRUE;

    case WM_DESTROY:
        if (hotkeyActive) UnregisterHotKey(hWnd,HOTKEY_CLEAN);
        if (dashboard) DestroyWindow(dashboard);
        if (worker) { WaitForSingleObject(worker, INFINITE); CloseHandle(worker); worker = NULL; }
        KillTimer(hWnd, IDT_CHECK);
        KillTimer(hWnd, IDT_ICON);
        KillTimer(hWnd, IDT_BOOT);
        KillTimer(hWnd, IDT_SCHED);
        RemoveTrayIcon();
        PostQuitMessage(0);
        return 0;
    }

    if (msg == g_wmTaskbarCreated && g_wmTaskbarCreated != 0) {
        g_inTray = false;
        AddTrayIcon();
        return 0;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ============================================================================
//  控制台辅助
// ============================================================================
// 按控制台当前代码页输出宽字符（中文系统默认 GBK，避免乱码）
static void ConWriteW(const wchar_t* text)
{
    if (!text || !*text) return;
    UINT cp = GetConsoleOutputCP();
    if (cp == 0) cp = GetACP();
    int need = WideCharToMultiByte(cp, 0, text, -1, NULL, 0, NULL, NULL);
    if (need <= 1) return;
    std::string buf((size_t)need, '\0');
    int got = WideCharToMultiByte(cp, 0, text, -1, &buf[0], need, NULL, NULL);
    if (got > 0) fwrite(buf.data(), 1, (size_t)got - 1, stdout);
}

static void ConPrintf(const wchar_t* fmt, ...)
{
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 2047, fmt, ap);
    va_end(ap);
    buf[2047] = L'\0';
    ConWriteW(buf);
}

// GUI 子系统程序默认没有控制台，这里为命令行模式临时接一个：
//   1) 若标准输出已被父进程重定向（管道/文件），直接复用，不创建窗口
//   2) 否则尝试附着到父进程控制台（从 cmd / PowerShell 运行时）
//   3) 都不行才新建一个控制台窗口，并在结束时等待按键，避免闪退看不到结果
static void ConsoleAttach()
{
    g_ownConsole = false;

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut && hOut != INVALID_HANDLE_VALUE) {
        DWORD t = GetFileType(hOut);
        if (t == FILE_TYPE_PIPE || t == FILE_TYPE_DISK) {
            return;                       // 已重定向，CRT 可直接写入
        }
    }

    FILE* f;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        g_ownConsole = false;
        f = freopen("CONOUT$", "w", stdout);
        f = freopen("CONOUT$", "w", stderr);
        f = freopen("CONIN$",  "r", stdin);
        (void)f;
    } else if (AllocConsole()) {
        g_ownConsole = true;
        f = freopen("CONOUT$", "w", stdout);
        f = freopen("CONOUT$", "w", stderr);
        f = freopen("CONIN$",  "r", stdin);
        (void)f;
    }
}

// machineOut=true 用于机器可读输出：不补空行、也不等待按键——
// 否则会破坏「单行 JSON」契约，还可能把脚本调用挂住（g_ownConsole 时会等回车）。
static void ConsoleDetach(bool machineOut = false)
{
    if (!machineOut) {
        ConPrintf(L"\n");
        fflush(stdout);
        if (g_ownConsole) {
            ConPrintf(L"按回车键关闭此窗口…");
            fflush(stdout);
            int ch = getchar();
            (void)ch;
        }
    }
    if (g_ownConsole) FreeConsole();
}

static void PrintHelp()
{
    ConPrintf(MT_CREDIT L"轻量内存守护进程（完全离线，无任何网络请求）\n\n");
    ConPrintf(L"用法: MemTuner.exe [选项]\n\n");
    ConPrintf(L"  (无参数)      打开实时监控，关闭窗口后留在托盘\n");
    ConPrintf(L"  --tray        仅在后台运行，供开机启动项调用\n");
    ConPrintf(L"  --once        立即检测一次，超阈值则执行一轮优化后退出\n");
    ConPrintf(L"  --status      只显示当前内存占用情况后退出\n");
    ConPrintf(L"  --json        机器可读输出：单行 UTF-8 JSON（等价于 --status --json）\n");
    ConPrintf(L"  --install     设置开机自动启动（写入当前用户注册表，无需管理员）\n");
    ConPrintf(L"  --uninstall   取消开机自动启动\n");
    ConPrintf(L"  --install-task   用计划任务方式设置开机自启，以管理员权限运行\n");
    ConPrintf(L"                   （效果更彻底，需在弹出的 UAC 窗口确认）\n");
    ConPrintf(L"  --uninstall-task 删除上述计划任务\n");
    ConPrintf(L"  --elevate     以管理员权限重新启动自己（解锁待机列表等深度清理）\n");
    ConPrintf(L"  --stop        停止正在后台运行的本程序\n");
    ConPrintf(L"                （若常驻实例为管理员权限，本命令也需以管理员身份运行）\n");
    ConPrintf(L"  --dump-icon X 把托盘图标的各尺寸/各档占用率画成预览图 X.bmp（诊断用）\n");
    ConPrintf(L"  --help        显示本帮助\n\n");
    ConPrintf(L"配置文件: 与本程序同目录的 MemTuner.ini（首次运行自动生成）\n");
}

// ============================================================================
//  机器可读输出（--status --json）
// ============================================================================
// 为什么单独做一套：脚本与看板需要**稳定的字段名**，而人读输出会随文案调整。
// 输出单行 JSON；被重定向到文件/管道时按 UTF-8 原样写（脚本可直接解析），
// 直接显示在控制台时才转成本地代码页（否则中文路径会乱码）。
// 注：WToUtf8 失败时会返回空串，此时该字段会静默变成 ""。
// 这里输出的都是本进程自己算出来的路径/策略名，实际不会失败；保留说明以免误判。
static std::string JsonEscW(const std::wstring& w)
{
    std::string u = WToUtf8(w);
    std::string out;
    out.reserve(u.size() + 8);
    for (size_t i = 0; i < u.size(); ++i) {
        unsigned char c = (unsigned char)u[i];
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (c < 0x20) { char b[8]; sprintf(b, "\\u%04x", (int)c); out += b; }
            else out += (char)c;
        }
    }
    return out;
}

static std::string JsonNum(long long v)
{
    char b[32];
    sprintf(b, "%lld", v);
    return std::string(b);
}

static std::string JsonBool(bool v) { return v ? "true" : "false"; }

// 标准输出是否被重定向到文件/管道。ConsoleAttach 里也有同样的判断，
// 抽出来避免两处逻辑各自漂移。
static bool IsStdoutRedirected()
{
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!hOut || hOut == INVALID_HANDLE_VALUE) return false;
    DWORD t = GetFileType(hOut);
    return (t == FILE_TYPE_PIPE || t == FILE_TYPE_DISK);
}

// 输出 UTF-8 文本：重定向时按原始字节写（脚本可直接解析）；
// 控制台则先转宽字符、再走原有的代码页转换，避免中文乱码。
// 失败要记日志并返回 false —— 机器可读输出的写失败不能静默（AGENTS §4 不变量 5）。
static bool ConPrintUtf8(const std::string& utf8)
{
    if (utf8.empty()) return true;

    if (IsStdoutRedirected()) {
        size_t wrote = fwrite(utf8.data(), 1, utf8.size(), stdout);
        fflush(stdout);
        if (wrote != utf8.size()) {
            LogLine(L"--json 输出写入失败：期望 %llu 字节，实际 %llu 字节（错误码 %lu）",
                    (unsigned long long)utf8.size(), (unsigned long long)wrote,
                    (unsigned long)GetLastError());
            return false;
        }
        return true;
    }

    std::wstring w = Utf8ToW(utf8);
    if (w.empty()) {
        // 转码失败时回退为原始字节：控制台可能显示乱码，但数据不能丢
        LogLine(L"--json 输出转码失败（错误码 %lu），已回退为原始 UTF-8 字节",
                (unsigned long)GetLastError());
        fwrite(utf8.data(), 1, utf8.size(), stdout);
        fflush(stdout);
        return true;
    }
    ConWriteW(w.c_str());
    return true;
}

// 本地时间 + 时区偏移，输出 ISO 8601（如 2026-11-08T21:13:24+08:00）。
// 不带偏移的话，跨时区的看板无法对齐时间序列。
static void IsoLocalTime(wchar_t* out, int cch)
{
    SYSTEMTIME st;
    GetLocalTime(&st);

    TIME_ZONE_INFORMATION tz;
    ZeroMemory(&tz, sizeof(tz));
    DWORD tzr = GetTimeZoneInformation(&tz);
    int biasMin = (int)tz.Bias;            // Bias = "UTC = 本地 + Bias"（分钟）
    if (tzr == TIME_ZONE_ID_DAYLIGHT) biasMin += (int)tz.DaylightBias;
    else                              biasMin += (int)tz.StandardBias;
    int offMin = -biasMin;                 // 换算成本地相对 UTC 的偏移
    wchar_t sign = offMin < 0 ? L'-' : L'+';
    int absOff = offMin < 0 ? -offMin : offMin;

    _snwprintf(out, (size_t)cch - 1, L"%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               sign, absOff / 60, absOff % 60);
    out[cch - 1] = L'\0';
}

// 机器可读状态。返回 false 表示输出失败（调用方据此给非 0 退出码）。
static bool PrintStatusJson()
{
    MemInfo mi = GetMemInfo();
    int resident = ResidentElevation();

    wchar_t ts[40];
    IsoLocalTime(ts, 40);

    wchar_t today[16];
    StatsToday(today, 16);
    int todayRounds = -1;                 // -1 = 今天尚无记录
    long long todayFreed = 0;
    for (int i = 0; i < g_stats.dayCount; ++i) {
        if (g_stats.days[i].day == today) {
            todayRounds = (int)g_stats.days[i].rounds;
            todayFreed  = g_stats.days[i].freedMB;
            break;
        }
    }

    std::string j;
    j.reserve(1024);
    j += "{\"schema\":\"memtuner-status/1\"";
    j += ",\"version\":\"" MT_VERSION "\",\"developer\":\"" MT_AUTHOR "\",\"homepage\":\"" MT_HOME "\"";
    j += ",\"time\":\"" + JsonEscW(ts) + "\"";

    // 拿不到物理内存信息时整段置 null：机器可读契约里 0 会被当成真实数据
    if (mi.totalMB == 0) {
        j += ",\"memory\":null";
    } else {
        j += ",\"memory\":{\"totalMB\":" + JsonNum((long long)mi.totalMB)
           + ",\"availMB\":"             + JsonNum((long long)mi.availMB)
           + ",\"usedMB\":"              + JsonNum((long long)mi.usedMB)
           + ",\"loadPct\":"             + JsonNum(mi.loadPct) + "}";
    }

    j += ",\"config\":{\"thresholdPct\":"  + JsonNum(g_cfg.thresholdPct)
       + ",\"recoverTargetPct\":"          + JsonNum(g_cfg.recoverTargetPct)
       + ",\"checkIntervalSec\":"          + JsonNum(g_cfg.checkIntervalSec)
       + ",\"cooldownSec\":"               + JsonNum(g_cfg.cooldownSec)
       + ",\"strategy\":\"" + JsonEscW(g_cfg.strategyText) + "\""
       + ",\"bootClean\":"                 + JsonBool(g_cfg.bootCleanEnabled)
       + ",\"bootCleanDelaySec\":"         + JsonNum(g_cfg.bootCleanDelaySec)
       + ",\"scheduledClean\":"            + JsonBool(g_cfg.schedCleanEnabled)
       + ",\"cleanHotkey\":\"" + JsonEscW(g_cfg.shortcut) + "\""
       + ",\"hotkeyStandbyOnly\":" + JsonBool(g_cfg.standbyKey)
       + ",\"autoInstallOnFirstRun\":" + JsonBool(g_cfg.autoInstallRunKey)
       + ",\"scheduledCleanMin\":"         + JsonNum(g_cfg.schedCleanMin)
       + ",\"scheduledRespectCooldown\":" + JsonBool(g_cfg.ScheduledRespectCooldown)
       + ",\"scheduledMinMemoryPercent\":" + JsonNum(g_cfg.ScheduledMinMemoryPercent)
       + ",\"adaptiveCleaning\":" + JsonBool(g_cfg.AdaptiveCleaning)
       + ",\"protectForegroundProcess\":" + JsonBool(g_cfg.ProtectForegroundProcess)
       + ",\"gameGuard\":" + JsonBool(g_cfg.gameGuard)
       + ",\"deferWhenFullscreen\":" + JsonBool(g_cfg.DeferWhenFullscreen)
       + ",\"emergencyMemoryPercent\":" + JsonNum(g_cfg.EmergencyMemoryPercent)
       + ",\"monitorRecovery\":" + JsonBool(g_cfg.MonitorRecovery)
       + ",\"escalateTopUp\":"             + JsonBool(g_cfg.escalateTopUp)
       + ",\"escalateTopUpSettleSec\":"    + JsonNum(g_cfg.escalateTopUpSettleSec)
       + ",\"persistStats\":"              + JsonBool(g_cfg.persistStats)
       + ",\"showPercentOnIcon\":"         + JsonBool(g_cfg.showPercentOnIcon)
       + ",\"iconRefreshSec\":"            + JsonNum(g_cfg.iconRefreshSec)
       + ",\"iconWarnPct\":"               + JsonNum(g_cfg.iconWarnPct)
       + ",\"iconDangerPct\":"             + JsonNum(g_cfg.iconDangerPct) + "}";

    j += ",\"runtime\":{\"elevated\":"     + JsonBool(IsElevated())
       + ",\"residentElevated\":" + (resident < 0 ? std::string("null") : JsonBool(resident != 0))
       + ",\"autoStartReg\":"              + JsonBool(IsAutoStartEnabled())
       + ",\"autoStartTask\":"             + JsonBool(IsTaskInstalled()) + "}";

    j += ",\"stats\":{\"rounds\":"         + JsonNum((long long)g_stats.totalRounds)
       + ",\"freedMB\":"                   + JsonNum(g_stats.totalFreedMB)
       + ",\"maxFreedMB\":"                + JsonNum(g_stats.maxFreedMB)
       + ",\"escalated\":"                 + JsonNum((long long)g_stats.totalEscalated)
       + ",\"firstDay\":";
    if (g_stats.firstDay.empty()) j += "null";
    else                          j += "\"" + JsonEscW(g_stats.firstDay) + "\"";
    // 今天没有记录时输出 null，而不是 -1：schema v1 一旦被看板消费，
    // 负数轮次会被当成真实统计。
    j += ",\"todayRounds\":";
    if (todayRounds < 0) j += "null";
    else                 j += JsonNum(todayRounds);
    j += ",\"todayFreedMB\":";
    if (todayRounds < 0) j += "null";
    else                 j += JsonNum(todayFreed);
    j += "}";

    j += ",\"paths\":{\"exe\":\""  + JsonEscW(g_exePath)
       + "\",\"ini\":\""           + JsonEscW(g_iniPath)
       + "\",\"log\":\""           + JsonEscW(g_logPath)
       + "\",\"stats\":\""         + JsonEscW(g_statsPath) + "\"}";

    j += "}\n";                        // 脚本需要行尾换行
    return ConPrintUtf8(j);
}

// ============================================================================
//  入口
// ============================================================================
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrevInst, LPWSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInst;
    (void)nCmdShow;
    (void)lpCmdLine;

    // 【重要】先声明本进程按 DPI 感知。
    // 否则在 125%/150% 缩放的系统上，GetSystemMetrics(SM_CXSMICON) 只会返回 16，
    // 我们按 16x16 画的图标会被外壳拉伸到 20x20 显示，数字立刻发虚。
    SetProcessDPIAware();

    g_hInst = hInst;
    InitPaths();

    // 解析命令行
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool optOnce = false, optStatus = false, optInstall = false;
    bool optUninstall = false, optStop = false, optHelp = false, optTray = false;
    bool optInstallTask = false, optUninstallTask = false, optDumpIcon = false;
    bool optElevate = false;
    bool optJson = false;          // --json：机器可读输出（配合 --status，单独用等价于 --status --json）
    std::wstring dumpIconPath;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring a = ToLowerW(argv[i]);
            if (a == L"--once" || a == L"-o")             optOnce = true;
            else if (a == L"--status" || a == L"-s")      optStatus = true;
            else if (a == L"--json")                      optJson = true;
            else if (a == L"--install")                   optInstall = true;
            else if (a == L"--uninstall")                 optUninstall = true;
            else if (a == L"--install-task")              optInstallTask = true;
            else if (a == L"--uninstall-task")            optUninstallTask = true;
            else if (a == L"--elevate")                   optElevate = true;
            else if (a == L"--stop")                      optStop = true;
            else if (a == L"--help" || a == L"-h" || a == L"/?") optHelp = true;
            else if (a == L"--tray")                      optTray = true;
            else if (a == L"--dump-icon") {
                optDumpIcon = true;
                if (i + 1 < argc) dumpIconPath = argv[++i];
            }
        }
    }
    startVisible = !optTray;
    if (optJson) {
        if (optOnce || optInstall || optUninstall || optStop || optInstallTask ||
            optUninstallTask || optElevate || optDumpIcon || optTray || optHelp) {
            ConsoleAttach();
            fprintf(stderr, "--json only supports --status\n");
            ConsoleDetach(true);
            if (argv) LocalFree(argv);
            return 2;
        }
        optStatus = true;
    }

    // ---------------- 帮助 ----------------
    if (optHelp) {
        ConsoleAttach();
        PrintHelp();
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    // ---------------- 停止后台实例 ----------------
    if (optStop) {
        ConsoleAttach();
        HWND h = FindWindowW(WND_CLASS, NULL);
        if (h) {
            // PostMessageW 在这里不可信：目标实例权限更高时，UIPI 会静默丢弃消息，
            // 而函数仍然返回成功。所以发完消息必须实测窗口是否真的消失，
            // 否则会重演"打印了正在关闭、进程其实没动"的假成功（实测踩到过）。
            bool higherKnown = false;
            bool targetHigher = IsWindowOwnerHigherIntegrity(h, &higherKnown);

            PostMessageW(h, WM_CLOSE, 0, 0);

            if (WaitWindowGone(h, 3000, 200)) {
                ConPrintf(L"已发送退出指令，MemTuner 已退出。\n");
            } else if (targetHigher) {
                ConPrintf(L"未能停止 MemTuner：正在运行的实例权限高于当前进程，\n"
                          L"  窗口消息被系统（UIPI）丢弃，它不会响应本次退出请求。\n"
                          L"  请改用：右键托盘图标 →「退出」，\n"
                          L"  或以管理员身份运行本命令（右键 → 以管理员身份运行）。\n");
            } else {
                ConPrintf(L"已发送退出指令，但 3 秒内未检测到 MemTuner 退出。\n"
                          L"  若目标实例权限高于当前进程，退出请求会被系统丢弃；\n"
                          L"  请改用托盘菜单「退出」，或以管理员身份运行本命令。\n");
            }
        } else {
            ConPrintf(L"未发现正在运行的 MemTuner 实例。\n");
        }
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    // ---------------- 以管理员权限重新启动 ----------------
    if (optElevate) {
        // 把除 --elevate 之外的参数原样带给提权后的新实例，
        // 例如 `--elevate --once` 即"以管理员权限做一次优化"
        std::wstring pass;
        for (int i = 1; i < argc; ++i) {
            std::wstring a = ToLowerW(argv[i]);
            if (a == L"--elevate") continue;
            if (!pass.empty()) pass += L" ";
            pass += argv[i];
        }
        if (pass.empty()) pass = L"--tray";

        ConsoleAttach();
        if (IsElevated()) {
            ConPrintf(L"当前已经以管理员权限运行，无需再次提权。\n");
        } else if (ElevateSelf(pass.c_str())) {
            ConPrintf(L"已用管理员权限启动新实例（请在 UAC 窗口点“是”确认），当前实例退出。\n");
        } else {
            ConPrintf(L"提权被取消或失败（未在 UAC 窗口点“是”）。\n");
        }
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    // ---------------- 读取配置 ----------------
    LoadConfig();
    LoadStats();          // 累计统计（失败只记日志，不影响后续流程）

    // ---------------- 导出托盘图标预览（诊断用，不需要托盘） ----------------
    if (optDumpIcon) {
        ConsoleAttach();
        if (dumpIconPath.empty()) {
            ConPrintf(L"用法: MemTuner.exe --dump-icon <输出文件.bmp>\n");
        } else {
            ConPrintf(ExportIconPreview(dumpIconPath)
                          ? L"图标预览已导出: %ls\n"
                          : L"导出失败，请检查路径是否可写。\n",
                      dumpIconPath.c_str());
        }
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    // ---------------- 取消开机自启 ----------------
    if (optUninstall) {
        ConsoleAttach();
        ConPrintf(SetAutoStart(false) ? L"已取消开机自动启动。\n"
                                      : L"取消开机自动启动失败。\n");
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    // ---------------- 设置开机自启 ----------------
    if (optInstall) {
        ConsoleAttach();
        if (SetAutoStart(true))
            ConPrintf(L"已设置开机自动启动。\n启动命令: \"%ls\" --tray\n", g_exePath.c_str());
        else
            ConPrintf(L"设置开机自动启动失败（错误码 %lu）。\n", (unsigned long)GetLastError());
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    // ---------------- 任务计划方式的自启动 ----------------
    if (optInstallTask || optUninstallTask) {
        ConsoleAttach();
        if (optInstallTask) {
            ConPrintf(L"正在创建计划任务（会弹出 UAC 授权窗口）…\n");
            fflush(stdout);
            if (InstallStartupTask())
                ConPrintf(L"已创建计划任务 \"MemTuner\"：登录后自动以最高权限启动。\n"
                          L"注意：可同时用 --uninstall 移除注册表方式的自启，避免重复启动。\n");
            else
                ConPrintf(L"创建失败：可能未授予管理员权限。\n");
        } else {
            if (UninstallStartupTask())
                ConPrintf(L"已删除计划任务 \"MemTuner\"。\n");
            else
                ConPrintf(L"删除失败：任务不存在或未授予管理员权限。\n");
        }
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    // ---------------- 只查看状态 ----------------
    if (optStatus) {
        ConsoleAttach();
        if (optJson) {                       // 机器可读：单行 JSON，输出后直接退出
            bool ok = PrintStatusJson();
            ConsoleDetach(true);             // 不补空行、不等按键
            if (argv) LocalFree(argv);
            return ok ? 0 : 3;               // 3 = 机器可读输出失败，便于脚本区分
        }
        MemInfo mi = GetMemInfo();
        ConPrintf(L"MemTuner 状态\n" MT_CREDIT);
        int resident = ResidentElevation();
        ConPrintf(L"  常驻管理员权限 : %ls\n", resident < 0 ? L"未运行或未知" : resident ? L"是" : L"否");
        ConPrintf(L"  物理内存总量 : %.2f GB\n", mi.totalMB / 1024.0);
        ConPrintf(L"  当前可用     : %.2f GB\n", mi.availMB / 1024.0);
        ConPrintf(L"  当前已用     : %.2f GB\n", mi.usedMB / 1024.0);
        ConPrintf(L"  使用率       : %d%%  (阈值 %d%%)\n", mi.loadPct, g_cfg.thresholdPct);
        ConPrintf(L"  检测间隔     : %d 秒\n", g_cfg.checkIntervalSec);
        ConPrintf(L"  回落目标     : %d%%   冷却 %d 秒\n", g_cfg.recoverTargetPct, g_cfg.cooldownSec);
        ConPrintf(L"  优化策略     : %ls\n", g_cfg.strategyText.c_str());
        ConPrintf(L"  托盘图标     : %ls（每 %d 秒刷新；%d%% 转橙 / %d%% 转红）\n",
                  g_cfg.showPercentOnIcon ? L"显示占用百分比数字" : L"内存条图形",
                  g_cfg.iconRefreshSec, g_cfg.iconWarnPct, g_cfg.iconDangerPct);
        ConPrintf(L"  管理员权限   : %ls\n", IsElevated()
                      ? L"是（可执行全部清理）"
                      : L"否（内核级清空工作集 / 待机列表清理将被跳过）");
        ConPrintf(L"  开机清理     : %ls\n", g_cfg.bootCleanEnabled
                      ? L"已启用" : L"未启用");
        if (g_cfg.bootCleanEnabled)
            ConPrintf(L"                 启动后 %d 秒自动执行一次完整清理\n",
                      g_cfg.bootCleanDelaySec);
        ConPrintf(L"  游戏保护     : %ls\n",g_cfg.gameGuard?L"开启":L"关闭");
        ConPrintf(L"  全局热键     : %ls (%ls)\n",g_cfg.shortcut.c_str(),g_cfg.standbyKey?L"仅待机":L"常规优化");
        ConPrintf(L"  定时最低占用 %d%%，遵守冷却 %d，分级 %d，前台保护 %d，全屏推迟 %d，紧急 %d%%，回涨监测 %d\n",
                  g_cfg.ScheduledMinMemoryPercent, g_cfg.ScheduledRespectCooldown, g_cfg.AdaptiveCleaning,
                  g_cfg.ProtectForegroundProcess, g_cfg.DeferWhenFullscreen, g_cfg.EmergencyMemoryPercent, g_cfg.MonitorRecovery);
        ConPrintf(L"  定时清理     : %ls\n", g_cfg.schedCleanEnabled
                      ? L"已启用" : L"未启用");
        if (g_cfg.schedCleanEnabled)
            ConPrintf(L"                 每 %d 分钟检查一次\n",
                      g_cfg.schedCleanMin);
        ConPrintf(L"  升级补刀     : %ls\n", g_cfg.escalateTopUp
                      ? L"已启用" : L"未启用");
        if (g_cfg.escalateTopUp)
            ConPrintf(L"                 升级轮结束后静置 %d 秒，再写回 + 清待机\n",
                      g_cfg.escalateTopUpSettleSec);
        ConPrintf(L"  开机自启     : %ls（注册表）%ls\n",
                  IsAutoStartEnabled() ? L"已启用" : L"未启用",
                  IsTaskInstalled() ? L"  + 已安装计划任务（管理员权限）" : L"");
        ConPrintf(L"  累计统计     : %ls\n", FormatStatsTotal().c_str());
        ConPrintf(L"                 %ls\n", FormatStatsToday().c_str());
        ConPrintf(L"  配置文件     : %ls\n", g_iniPath.c_str());
        ConPrintf(L"  日志文件     : %ls\n", g_logPath.c_str());
        ConsoleDetach();
        if (argv) LocalFree(argv);
        return 0;
    }

    if (argv) LocalFree(argv);

    // ---------------- 单次检测 ----------------
    if (optOnce) {
        ConsoleAttach();
        MemInfo before = GetMemInfo();
        SYSTEMTIME st;
        GetLocalTime(&st);
        ConPrintf(L"检测时间: %04d-%02d-%02d %02d:%02d:%02d\n",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        ConPrintf(L"当前内存使用率: %d%%  (可用 %.2f GB / 共 %.2f GB)\n",
                  before.loadPct, before.availMB / 1024.0, before.totalMB / 1024.0);
        if (before.loadPct < g_cfg.thresholdPct) {
            ConPrintf(L"未达到阈值 %d%%，无需优化。\n", g_cfg.thresholdPct);
        } else {
            ConPrintf(L"已达到阈值 %d%%，开始执行优化…\n", g_cfg.thresholdPct);
            fflush(stdout);
            Job once{};
            once.policy.strategy = g_cfg.strategy;
            once.reason = L"命令行清理";
            HWND front=GetForegroundWindow();
            if ((g_cfg.gameGuard && Fullscreen(front) && !ProtectGame(once.policy,front)) ||
                !DoOptimize(once)) {
                ConPrintf(L"清理未执行或未完成，请检查日志。\n");
                ConsoleDetach();
                return 1;
            }
            MemInfo after = GetMemInfo();
            ConPrintf(L"优化完成: %d%% -> %d%%  (可用 %.2f GB)\n",
                      before.loadPct, after.loadPct, after.availMB / 1024.0);
        }
        ConsoleDetach();
        return 0;
    }

    // ---------------- 单实例检查 ----------------
    HANDLE hMutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
    DWORD mutexError = GetLastError();
    if (!hMutex || mutexError == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        if (!hMutex && !FindWindowW(WND_CLASS,NULL)) {
            LogLine(L"无法建立单实例互斥锁 %lu", mutexError);
            return 1;
        }
        if (optTray) return 0;                     // 开机自启场景静默退出
        HWND existing=FindWindowW(WND_CLASS,NULL);
        if (!existing || !PostMessageW(existing,WM_COMMAND,IDM_MONITOR,0))
            MessageBoxW(NULL,L"已有实例在运行，请单击托盘图标打开监控。",APP_NAME,MB_OK);
        return 0;
    }

    // ---------------- 首次运行：自动安装开机启动 ----------------
    // 若已用"计划任务方式"配置过开机启动（那是最高权限的、清理更彻底），
    // 就不要再写注册表项：两个入口同时存在会让启动顺序与日志变得混乱。
    if (g_cfg.autoInstallRunKey && !IsAutoStartEnabled() && !IsTaskInstalled()) {
        if (SetAutoStart(true))
            LogLine(L"已自动设置开机自启动（可在托盘菜单中关闭）");
    } else if (g_cfg.autoInstallRunKey && IsTaskInstalled() && IsAutoStartEnabled()) {
        LogLine(L"检测到计划任务与注册表自启同时存在，建议在托盘菜单中关闭其中一个");
    }

    // ---------------- 创建隐藏窗口 ----------------
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = WND_CLASS;
    wc.hIcon         = LoadIconW(NULL, IDI_APPLICATION);
    if (!RegisterClassExW(&wc)) {
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    g_hWnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                             WND_CLASS, APP_NAME, WS_POPUP,
                             0, 0, 0, 0, NULL, NULL, hInst, NULL);
    if (!g_hWnd) {
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    if (startVisible) OpenMonitor();
    // 主消息循环
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (dashboard && (msg.hwnd==dashboard || IsChild(dashboard,msg.hwnd)) && IsDialogMessageW(dashboard,&msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_hSmallIcon) DestroyIcon(g_hSmallIcon);
    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return 0;
}

#endif // RC_INVOKED
