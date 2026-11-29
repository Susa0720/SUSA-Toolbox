// SUSA Toolbox standalone updater.
// Pure Win32 + C++17, no Qt, static CRT (/MT).
// Contract:
//   SusaUpdater.exe --root <dir> --package <zip> --tag <ver> --wait-pid <pid> [--relaunch <exe>]
// Exit: 0 ok / 2 wait timeout / 3 extract|verify failed / 4 copy failed (rolled back) / 5 bad args
//
// 带窗口：全程显示状态与进度条。窗口不允许中途关闭（关掉会留下半个安装）。
#include <windows.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <cstdarg>
#include <cstdio>

static HANDLE g_log = INVALID_HANDLE_VALUE;

// ---------------------------------------------------------------- utilities

static std::string U8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static void LogF(const wchar_t* fmt, ...) {
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    wchar_t line[2300];
    _snwprintf_s(line, _countof(line), _TRUNCATE,
                 L"[%04d-%02d-%02d %02d:%02d:%02d] %s\r\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, buf);
    if (g_log != INVALID_HANDLE_VALUE) {
        std::string u = U8(line);
        DWORD wr = 0;
        ::WriteFile(g_log, u.data(), (DWORD)u.size(), &wr, nullptr);
        ::FlushFileBuffers(g_log);
    }
}

static std::wstring Join(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

// 统一成反斜杠、去掉尾部斜杠、小写 —— 用来比对「是不是同一个文件」。
// 以前直接 _wcsicmp，--root 里的正斜杠与 GetModuleFileNameW 的反斜杠不相等，
// 于是「跳过正在运行的自己」失效，CopyFile 撞 err=32 导致整轮回滚。
static std::wstring NormPath(const std::wstring& p) {
    std::wstring s = p;
    for (auto& c : s) {
        if (c == L'/') c = L'\\';
        else c = (wchar_t)::CharLowerW((LPWSTR)(UINT_PTR)c);
    }
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}

static bool SamePath(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    return NormPath(a) == NormPath(b);
}

static bool Exists(const std::wstring& p) {
    return ::GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static bool IsDir(const std::wstring& p) {
    DWORD a = ::GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static void EnsureDir(const std::wstring& d) {
    if (d.empty() || IsDir(d)) return;
    size_t p = d.find_last_of(L'\\');
    if (p != std::wstring::npos && p > 2) EnsureDir(d.substr(0, p));
    ::CreateDirectoryW(d.c_str(), nullptr);
}

// shell-based recursive delete: shortest correct way without a lot of code
static bool DeleteTree(const std::wstring& p) {
    if (!Exists(p)) return true;
    std::wstring buf = p;
    buf.push_back(L'\0');
    SHFILEOPSTRUCTW op = {};
    op.wFunc = FO_DELETE;
    op.pFrom = buf.c_str();
    op.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    int rc = ::SHFileOperationW(&op);
    if (rc != 0) LogF(L"delete '%s' failed rc=%d", p.c_str(), rc);
    return rc == 0;
}

// relative paths (backslash separated, no leading slash) of every file under base\rel
static void EnumFiles(const std::wstring& base, const std::wstring& rel, std::vector<std::wstring>& out) {
    std::wstring pat = Join(base, rel.empty() ? L"*" : Join(rel, L"*"));
    WIN32_FIND_DATAW fd;
    HANDLE h = ::FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring r = rel.empty() ? std::wstring(fd.cFileName) : rel + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            EnumFiles(base, r, out);
        else
            out.push_back(r);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
}

static bool CopyOne(const std::wstring& src, const std::wstring& dst) {
    size_t p = dst.find_last_of(L'\\');
    if (p != std::wstring::npos && p > 2) EnsureDir(dst.substr(0, p));
    return ::CopyFileW(src.c_str(), dst.c_str(), FALSE) != 0;
}

static DWORD RunAndWait(const std::wstring& cmdline) {
    std::wstring cl = cmdline;
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!::CreateProcessW(nullptr, &cl[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return (DWORD)-1;
    ::WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = (DWORD)-1;
    ::GetExitCodeProcess(pi.hProcess, &code);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return code;
}

static std::wstring TarExe() {
    wchar_t sys[MAX_PATH + 1];
    UINT n = ::GetSystemDirectoryW(sys, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring t = Join(std::wstring(sys), L"tar.exe");
        if (Exists(t)) return t;
    }
    return L"tar.exe";
}

// ---------------------------------------------------------------- UI

static HWND          g_wnd = nullptr;
static HFONT         g_font = nullptr;
static HFONT         g_fontSmall = nullptr;
static int           g_pct = -1;          // -1 = 不确定态（跑马灯）
static int           g_marquee = 0;
static std::wstring  g_stage = L"正在准备…";
static std::wstring  g_detail;
static bool          g_done = false;

#define ID_TIMER_MARQUEE 1

static void UiPaint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = ::BeginPaint(hwnd, &ps);
    RECT rc;
    ::GetClientRect(hwnd, &rc);

    // 背景
    HBRUSH bg = ::CreateSolidBrush(RGB(250, 250, 252));
    ::FillRect(dc, &rc, bg);
    ::DeleteObject(bg);

    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, RGB(28, 30, 36));

    // 标题行
    HGDIOBJ old = ::SelectObject(dc, g_font);
    RECT rt = { 24, 24, rc.right - 24, 52 };
    ::DrawTextW(dc, g_stage.c_str(), -1, &rt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    // 明细行
    ::SelectObject(dc, g_fontSmall);
    ::SetTextColor(dc, RGB(120, 124, 134));
    RECT rd = { 24, 52, rc.right - 24, 76 };
    ::DrawTextW(dc, g_detail.c_str(), -1, &rd, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    // 进度条外框 + 填充
    RECT bar = { 24, 92, rc.right - 24, 104 };
    HBRUSH frameBr = ::CreateSolidBrush(RGB(226, 228, 234));
    ::FillRect(dc, &bar, frameBr);
    ::DeleteObject(frameBr);

    RECT fill = bar;
    ::InflateRect(&fill, -2, -2);
    if (g_pct >= 0) {
        int w = (fill.right - fill.left) * (g_pct > 100 ? 100 : g_pct) / 100;
        fill.right = fill.left + w;
    } else {
        // 跑马灯：一段 30% 宽的块在里头来回滑
        int span = fill.right - fill.left;
        int bw = span * 30 / 100;
        int x = (span - bw) * g_marquee / 100;
        fill.left += x;
        fill.right = fill.left + bw;
    }
    if (fill.right > fill.left) {
        HBRUSH fg = ::CreateSolidBrush(g_done ? RGB(64, 160, 96) : RGB(120, 140, 240));
        ::FillRect(dc, &fill, fg);
        ::DeleteObject(fg);
    }

    ::SelectObject(dc, old);
    ::EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK UiProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        UiPaint(hwnd);
        return 0;
    case WM_TIMER:
        if (wp == ID_TIMER_MARQUEE) {
            g_marquee = (g_marquee + 8) % 100;
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        // 更新过程中关窗会留下半个安装，这里只降到底层提示，不真的关
        if (!g_done) ::MessageBeep(MB_ICONWARNING);
        else ::DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

static void UiPump() {
    MSG msg;
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
}

static void UiInit() {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = UiProc;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"SusaUpdaterWnd";
    ::RegisterClassExW(&wc);

    const int w = 440, h = 136;
    int sw = ::GetSystemMetrics(SM_CXSCREEN), sh = ::GetSystemMetrics(SM_CYSCREEN);
    g_wnd = ::CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"SUSA Toolbox 更新",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                              (sw - w) / 2, (sh - h) / 2, w, h,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_wnd) return;

    g_font = ::CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontSmall = ::CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Microsoft YaHei UI");

    ::ShowWindow(g_wnd, SW_SHOWNORMAL);
    ::UpdateWindow(g_wnd);
    ::SetTimer(g_wnd, ID_TIMER_MARQUEE, 40, nullptr);
    UiPump();
}

// pct < 0 表示不确定态
static void UiSet(int pct, const wchar_t* stage, const wchar_t* detail) {
    g_pct = pct;
    if (stage) g_stage = stage;
    if (detail) g_detail = detail;
    if (!g_wnd) return;
    ::InvalidateRect(g_wnd, nullptr, FALSE);
    ::UpdateWindow(g_wnd);
    UiPump();
}

static void UiSleep(int ms) {
    // 分段泵消息，别让窗口变成白块
    const int step = 25;
    for (int t = 0; t < ms; t += step) {
        ::Sleep(step);
        UiPump();
    }
}

static void UiClose() {
    g_done = true;
    if (g_wnd) {
        ::KillTimer(g_wnd, ID_TIMER_MARQUEE);
        ::DestroyWindow(g_wnd);
        g_wnd = nullptr;
        UiPump();
    }
    if (g_font) { ::DeleteObject(g_font); g_font = nullptr; }
    if (g_fontSmall) { ::DeleteObject(g_fontSmall); g_fontSmall = nullptr; }
}

// ---------------------------------------------------------------- main flow

int wmain(int argc, wchar_t** argv) {
    std::wstring root, pkg, tag, relaunch = L"SUSA Toolbox.exe";
    DWORD pid = 0;
    bool hasPid = false;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto take = [&](std::wstring& dst) -> bool {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };
        std::wstring v;
        if (a == L"--root") {
            if (!take(root)) return 5;
        } else if (a == L"--package") {
            if (!take(pkg)) return 5;
        } else if (a == L"--tag") {
            if (!take(tag)) return 5;
        } else if (a == L"--wait-pid") {
            if (!take(v)) return 5;
            pid = (DWORD)wcstoul(v.c_str(), nullptr, 10);
            hasPid = true;
        } else if (a == L"--relaunch") {
            if (!take(v)) return 5;
            if (!v.empty()) relaunch = v;
        }
    }

    if (root.empty() || pkg.empty() || tag.empty()) return 5;
    while (root.size() > 3 && (root.back() == L'\\' || root.back() == L'/')) root.pop_back();
    if (!IsDir(root)) return 5;

    std::wstring updDir = Join(root, L"updates");
    EnsureDir(updDir);

    SYSTEMTIME st;
    ::GetLocalTime(&st);
    wchar_t ts[32];
    _snwprintf_s(ts, _countof(ts), _TRUNCATE, L"%04d%02d%02d-%02d%02d%02d",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring logPath = Join(updDir, std::wstring(L"updater-") + ts + L".log");
    g_log = ::CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_log != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        const char bom[3] = {(char)0xEF, (char)0xBB, (char)0xBF};
        ::WriteFile(g_log, bom, 3, &wr, nullptr);
    }

    LogF(L"==== SUSA Toolbox updater start ====");
    LogF(L"root=%s", root.c_str());
    LogF(L"package=%s", pkg.c_str());
    LogF(L"tag=%s", tag.c_str());
    LogF(L"wait-pid=%lu (%s)", pid, hasPid ? L"given" : L"absent, skip wait");
    LogF(L"relaunch=%s", relaunch.c_str());
    LogF(L"exe=%s", logPath.c_str());

    UiInit();
    UiSet(-1, L"正在等待工具箱退出…", tag.c_str());

    auto restartApp = [&]() {
        std::wstring app = Join(root, relaunch);
        std::wstring appBuf = L"\"" + app + L"\"";
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        if (::CreateProcessW(app.c_str(), &appBuf[0], nullptr, nullptr, FALSE, 0, nullptr,
                             root.c_str(), &si, &pi)) {
            LogF(L"relaunched pid=%lu", pi.dwProcessId);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
        } else {
            LogF(L"relaunch failed err=%lu", ::GetLastError());
        }
    };

    auto failWith = [&](int code, const wchar_t* msg) -> int {
        LogF(L"exit code %d", code);
        UiSet(100, msg, L"已回滚，工具箱内容没有被改动");
        UiSleep(2600);
        UiClose();
        restartApp();     // 失败也要把程序带回来，否则用户看到的是「程序没了」
        return code;
    };

    if (!Exists(pkg)) {
        LogF(L"package missing: %s", pkg.c_str());
        return failWith(5, L"更新包不见了");
    }

    // ---- 1. wait for the main process to exit
    if (hasPid && pid != 0) {
        HANDLE hp = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!hp) {
            LogF(L"wait: OpenProcess(%lu) failed err=%lu (already exited?), continue", pid, ::GetLastError());
        } else {
            DWORD r = WAIT_TIMEOUT;
            for (int i = 0; i < 1200; ++i) {        // 120s，每 100ms 泵一次窗口消息
                r = ::WaitForSingleObject(hp, 100);
                if (r == WAIT_OBJECT_0) break;
                UiPump();
            }
            ::CloseHandle(hp);
            if (r == WAIT_OBJECT_0) {
                LogF(L"wait: pid %lu exited", pid);
            } else if (r == WAIT_TIMEOUT) {
                LogF(L"wait timeout (120s) on pid %lu", pid);
                return failWith(2, L"等工具箱关闭超时");
            } else {
                LogF(L"wait: WaitForSingleObject failed err=%lu", ::GetLastError());
                return failWith(2, L"等待工具箱关闭失败");
            }
        }
    }

    // ---- 2. stage dir
    UiSet(-1, L"正在清理旧文件…", tag.c_str());
    std::wstring stage = Join(updDir, std::wstring(L"_stage-") + tag);
    if (!DeleteTree(stage)) {
        LogF(L"cannot clean stale stage dir: %s", stage.c_str());
        return failWith(3, L"旧的临时目录删不掉");
    }
    if (!::CreateDirectoryW(stage.c_str(), nullptr)) {
        LogF(L"cannot create stage dir %s err=%lu", stage.c_str(), ::GetLastError());
        return failWith(3, L"临时目录建不出来");
    }
    LogF(L"stage dir: %s", stage.c_str());

    // ---- 3. extract with bsdtar
    UiSet(-1, L"正在解压更新包…", tag.c_str());
    std::wstring cmd = L"\"" + TarExe() + L"\" -xf \"" + pkg + L"\" -C \"" + stage + L"\"";
    LogF(L"extract: %s", cmd.c_str());
    DWORD rc = RunAndWait(cmd);
    if (rc != 0) {
        LogF(L"extract failed (tar exit=%lu)", rc);
        DeleteTree(stage);
        return failWith(3, L"更新包解压失败");
    }

    // ---- 4. verify package tree
    // 包结构兼容两种：平铺（根就是 exe）与带一层顶层目录（SUSA-Toolbox-<版本>\）
    std::wstring src = stage;
    if (!Exists(Join(src, L"SUSA Toolbox.exe"))) {
        std::wstring found;
        WIN32_FIND_DATAW fd{};
        HANDLE h = ::FindFirstFileW((stage + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                std::wstring cand = Join(stage, fd.cFileName);
                if (Exists(Join(cand, L"SUSA Toolbox.exe"))) { found = cand; break; }
            } while (::FindNextFileW(h, &fd));
            ::FindClose(h);
        }
        if (found.empty()) {
            LogF(L"extract verify failed: missing 'SUSA Toolbox.exe' in package");
            DeleteTree(stage);
            return failWith(3, L"包里找不到 SUSA Toolbox.exe");
        }
        src = found;
        LogF(L"package root: %s", src.c_str());
    }

    std::vector<std::wstring> files;
    EnumFiles(src, L"", files);
    LogF(L"extracted %zu file(s)", files.size());
    const int total = (int)files.size();

    // 自己正在运行的这份 exe：任何时候都拷不动（共享冲突），必须跳过
    wchar_t selfBuf[MAX_PATH * 4];
    DWORD selfLen = ::GetModuleFileNameW(nullptr, selfBuf, _countof(selfBuf));
    std::wstring selfPath = selfLen ? std::wstring(selfBuf, selfLen) : std::wstring();
    if (!selfPath.empty()) LogF(L"self=%s", selfPath.c_str());

    // ---- 5. backup every file that will be overwritten
    std::wstring backup = Join(updDir, std::wstring(L"backup-") + ts);
    EnsureDir(backup);
    std::vector<std::wstring> backed;
    for (int i = 0; i < total; ++i) {
        const std::wstring& rel = files[(size_t)i];
        std::wstring dst = Join(root, rel);
        if (!Exists(dst)) continue;
        if (!CopyOne(dst, Join(backup, rel))) {
            LogF(L"backup copy failed: %s err=%lu", rel.c_str(), ::GetLastError());
            DeleteTree(stage);
            DeleteTree(backup);
            return failWith(4, L"备份原文件失败");
        }
        backed.push_back(rel);
        if ((i % 4) == 0) {
            wchar_t det[64];
            _snwprintf_s(det, _countof(det), _TRUNCATE, L"%d / %d", i + 1, total);
            UiSet(5 + 30 * (i + 1) / (total ? total : 1), L"正在备份原文件…", det);
        }
    }
    LogF(L"backup dir: %s (%zu file(s) saved)", backup.c_str(), backed.size());

    // ---- 6. copy stage -> root
    int copied = 0;
    int skippedSelf = 0;
    std::wstring failedRel;
    for (int i = 0; i < total; ++i) {
        const std::wstring& rel = files[(size_t)i];
        std::wstring dst = Join(root, rel);
        if (SamePath(dst, selfPath)) {
            LogF(L"skip running updater itself: %s", rel.c_str());
            ++skippedSelf;
        } else if (!CopyOne(Join(src, rel), dst)) {
            DWORD err = ::GetLastError();
            // err=32/5：多半是杀软或索引服务短暂占用，等一下再试一次
            ::Sleep(150);
            if (!CopyOne(Join(src, rel), dst)) {
                failedRel = rel;
                LogF(L"copy failed: %s -> %s err=%lu", rel.c_str(), dst.c_str(), err);
                break;
            }
            ++copied;
        } else {
            ++copied;
        }
        if ((i % 3) == 0) {
            wchar_t det[64];
            _snwprintf_s(det, _countof(det), _TRUNCATE, L"%d / %d", i + 1, total);
            UiSet(35 + 60 * (i + 1) / (total ? total : 1), L"正在安装新版本…", det);
        }
    }

    if (!failedRel.empty()) {
        LogF(L"copy aborted after %d file(s), rolling back", copied);
        UiSet(-1, L"安装出错，正在回滚…", failedRel.c_str());
        int restored = 0;
        for (size_t i = 0; i < backed.size(); ++i) {
            if (CopyOne(Join(backup, backed[i]), Join(root, backed[i]))) ++restored;
            if ((i % 8) == 0) UiPump();
        }
        LogF(L"rolled back (%d/%zu file(s) restored from %s)", restored, backed.size(), backup.c_str());
        DeleteTree(stage);
        return failWith(4, L"写入文件失败，已回滚");
    }
    LogF(L"copied %d file(s) into root (skipped self: %d)", copied, skippedSelf);

    // ---- 7. done
    DeleteTree(stage);
    LogF(L"stage dir removed");
    if (!Exists(Join(root, relaunch))) LogF(L"warning: relaunch target not found: %s", relaunch.c_str());

    // 清掉旧备份，只留最近一份（每份 74 个文件，攒起来很占地方）
    {
        std::vector<std::wstring> olds;
        WIN32_FIND_DATAW fd{};
        HANDLE h = ::FindFirstFileW((updDir + L"\\backup-*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                std::wstring full = Join(updDir, fd.cFileName);
                if (NormPath(full) != NormPath(backup)) olds.push_back(full);
            } while (::FindNextFileW(h, &fd));
            ::FindClose(h);
        }
        // 目录名里是时间戳，降序后留第一个（即最新），其余删掉
        for (size_t i = 0; i < olds.size(); ++i)
            for (size_t j = i + 1; j < olds.size(); ++j)
                if (NormPath(olds[j]) > NormPath(olds[i])) { std::wstring t = olds[i]; olds[i] = olds[j]; olds[j] = t; }
        for (size_t i = 1; i < olds.size(); ++i) {
            DeleteTree(olds[i]);
            LogF(L"removed old backup: %s", olds[i].c_str());
        }
    }

    UiSet(100, L"更新完成，正在重启…", tag.c_str());
    LogF(L"done");
    UiSleep(700);
    UiClose();
    restartApp();
    LogF(L"exit code 0");
    return 0;
}
