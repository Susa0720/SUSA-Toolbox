// SUSA Toolbox standalone updater.
// Pure Win32 + C++17, no Qt, static CRT (/MT).
// Contract:
//   SusaUpdater.exe --root <dir> --package <zip> --tag <ver> --wait-pid <pid> [--relaunch <exe>]
// Exit: 0 ok / 2 wait timeout / 3 extract|verify failed / 4 copy failed (rolled back) / 5 bad args
//
// 带窗口：全程显示状态与进度条。窗口不允许中途关闭（关掉会留下半个安装）。
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <bcrypt.h>
#include <shlobj.h>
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
//
// B 方案：400×210 无边框圆角卡片。
//   顶部   [SUSA]  正在更新到 0.1.0-alpha.4
//   中部   准备 ─ 解压 ─ 备份 ─ 复制 ─ 重启（圆点 + 连线，走过的打勾）
//   下部   进度条 + 动作明细 + 百分比
//   底部   状态点 + 一句结果提示

struct UiTheme {
    COLORREF panel, txt, txtHi, dim, line, acc, run, plate, plateTxt, track;
};

static HWND          g_wnd = nullptr;
static HFONT         g_fontTitle = nullptr;
static HFONT         g_fontBody = nullptr;
static HFONT         g_fontSmall = nullptr;
static HFONT         g_fontBadge = nullptr;
static HFONT         g_fontBrand = nullptr;
static HFONT         g_fontNum   = nullptr;
static UiTheme       g_th = {};
static int           g_pct = -1;          // -1 = 不确定态（跑马灯）
static int           g_marquee = 0;
static int           g_step = 0;          // 0 准备 1 解压 2 备份 3 复制 4 重启
static int           g_failed = -1;       // >=0 = 停在哪一步失败
static bool          g_finished = false;
static std::wstring  g_title = L"正在更新";
static std::wstring  g_detail;
static std::wstring  g_footer = L"安装完成后自动重启";
static bool          g_done = false;

#define ID_TIMER_MARQUEE 1
#define UI_W 400
#define UI_H 216
#define UI_PAD 22

static const wchar_t* kStepNames[5] = { L"准备", L"解压", L"备份", L"复制", L"重启" };

// 跟随系统浅色/深色
static void LoadUiTheme()
{
    DWORD light = 1, sz = sizeof(light), type = 0;
    HKEY k = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        0, KEY_READ, &k) == ERROR_SUCCESS) {
        ::RegQueryValueExW(k, L"AppsUseLightTheme", nullptr, &type, (BYTE*)&light, &sz);
        ::RegCloseKey(k);
    }
    if (light != 0) {
        g_th.panel    = RGB(245, 244, 242);
        g_th.txt      = RGB(43, 43, 49);
        g_th.txtHi    = RGB(23, 23, 26);
        g_th.dim      = RGB(141, 137, 131);
        g_th.line     = RGB(226, 224, 220);
        g_th.acc      = RGB(217, 58, 63);
        g_th.run      = RGB(46, 139, 87);
        g_th.plate    = RGB(24, 23, 26);
        g_th.plateTxt = RGB(245, 244, 242);
        g_th.track    = RGB(236, 234, 230);
    } else {
        g_th.panel    = RGB(24, 23, 26);
        g_th.txt      = RGB(232, 232, 234);
        g_th.txtHi    = RGB(255, 255, 255);
        g_th.dim      = RGB(138, 135, 146);
        g_th.line     = RGB(58, 57, 62);
        g_th.acc      = RGB(229, 72, 77);
        g_th.run      = RGB(63, 185, 80);
        g_th.plate    = RGB(245, 244, 242);
        g_th.plateTxt = RGB(24, 23, 26);
        g_th.track    = RGB(40, 39, 45);
    }
}

// 设计稿按 96dpi 画；高分屏上按实际 DPI 放大，不然窗口被系统拉伸、内容缩在左上角。
static int g_dpi = 96;
static inline int S(int v) { return ::MulDiv(v, g_dpi, 96); }

static void FillRoundRect(HDC dc, const RECT& r, int rad, COLORREF col)
{
    if (r.right <= r.left || r.bottom <= r.top) return;
    HBRUSH b = ::CreateSolidBrush(col);
    HPEN   p = ::CreatePen(PS_SOLID, 1, col);
    HGDIOBJ ob = ::SelectObject(dc, b);
    HGDIOBJ op = ::SelectObject(dc, p);
    ::RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    ::SelectObject(dc, ob);
    ::SelectObject(dc, op);
    ::DeleteObject(b);
    ::DeleteObject(p);
}

static void CircleDot(HDC dc, int cx, int cy, int rad, COLORREF fill, COLORREF stroke, int sw)
{
    HBRUSH b = ::CreateSolidBrush(fill);
    HPEN   p = ::CreatePen(PS_SOLID, sw, stroke);
    HGDIOBJ ob = ::SelectObject(dc, b);
    HGDIOBJ op = ::SelectObject(dc, p);
    ::Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    ::SelectObject(dc, ob);
    ::SelectObject(dc, op);
    ::DeleteObject(b);
    ::DeleteObject(p);
}

static void DrawCheck(HDC dc, int cx, int cy, COLORREF col)
{
    HPEN p = ::CreatePen(PS_SOLID, 2, col);
    HGDIOBJ op = ::SelectObject(dc, p);
    ::MoveToEx(dc, cx - 3, cy, nullptr);
    ::LineTo(dc, cx - 1, cy + 3);
    ::LineTo(dc, cx + 4, cy - 3);
    ::SelectObject(dc, op);
    ::DeleteObject(p);
}

static void DrawCross(HDC dc, int cx, int cy, COLORREF col)
{
    HPEN p = ::CreatePen(PS_SOLID, 2, col);
    HGDIOBJ op = ::SelectObject(dc, p);
    ::MoveToEx(dc, cx - 3, cy - 3, nullptr);
    ::LineTo(dc, cx + 3, cy + 3);
    ::MoveToEx(dc, cx + 3, cy - 3, nullptr);
    ::LineTo(dc, cx - 3, cy + 3);
    ::SelectObject(dc, op);
    ::DeleteObject(p);
}

static void UiPaint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = ::BeginPaint(hwnd, &ps);
    RECT rc;
    ::GetClientRect(hwnd, &rc);

    HBRUSH bg = ::CreateSolidBrush(g_th.panel);
    ::FillRect(dc, &rc, bg);
    ::DeleteObject(bg);
    ::SetBkMode(dc, TRANSPARENT);

    const int right = rc.right - UI_PAD;

    // ── 品牌行：[SUSA] Toolbox
    RECT badge = { UI_PAD, 16, UI_PAD + 52, 36 };
    FillRoundRect(dc, badge, 5, g_th.plate);
    ::SelectObject(dc, g_fontBadge);
    ::SetTextColor(dc, g_th.plateTxt);
    RECT bt = badge;
    ::DrawTextW(dc, L"SUSA", -1, &bt, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOCLIP);

    ::SelectObject(dc, g_fontBrand);
    ::SetTextColor(dc, g_th.txtHi);
    RECT tb = { badge.right + 7, 16, right, 36 };
    ::DrawTextW(dc, L"Toolbox", -1, &tb, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOCLIP);

    // ── 标题行
    ::SelectObject(dc, g_fontBody);
    ::SetTextColor(dc, g_th.dim);
    RECT tt = { UI_PAD, 46, right, 64 };
    ::DrawTextW(dc, g_title.c_str(), -1, &tt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    // ── 步骤指示
    const int dotY = 94;
    const int dotR = 8;
    const int gap = (right - UI_PAD) / 4;

    for (int i = 0; i < 5; ++i) {
        const int cx = UI_PAD + gap * i;

        if (i < 4) {
            const int nx = UI_PAD + gap * (i + 1);
            bool segDone = g_finished || (g_failed < 0 ? (i < g_step) : (i < g_failed));
            RECT ln = { cx + dotR + 6, dotY - 1, nx - dotR - 6, dotY + 1 };
            if (ln.right > ln.left) {
                HBRUSH b = ::CreateSolidBrush(segDone ? g_th.acc : g_th.line);
                ::FillRect(dc, &ln, b);
                ::DeleteObject(b);
            }
        }

        const bool done    = g_finished || (g_failed < 0 ? (i < g_step) : (i < g_failed));
        const bool current = (g_failed < 0) && (i == g_step) && !g_finished;
        const bool bad     = (g_failed == i);

        if (done) {
            CircleDot(dc, cx, dotY, dotR, g_th.acc, g_th.acc, 1);
            DrawCheck(dc, cx, dotY, g_th.panel);
        } else if (bad) {
            CircleDot(dc, cx, dotY, dotR, g_th.acc, g_th.acc, 1);
            DrawCross(dc, cx, dotY, g_th.panel);
        } else if (current) {
            wchar_t num[8];
            _snwprintf_s(num, _countof(num), _TRUNCATE, L"%d", i + 1);
            CircleDot(dc, cx, dotY, dotR, g_th.panel, g_th.acc, 2);
            ::SelectObject(dc, g_fontSmall);
            ::SetTextColor(dc, g_th.acc);
            RECT nr = { cx - 12, dotY - 10, cx + 12, dotY + 10 };
            ::DrawTextW(dc, num, -1, &nr, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOCLIP);
        } else {
            wchar_t num[8];
            _snwprintf_s(num, _countof(num), _TRUNCATE, L"%d", i + 1);
            CircleDot(dc, cx, dotY, dotR, g_th.panel, g_th.line, 2);
            ::SelectObject(dc, g_fontSmall);
            ::SetTextColor(dc, g_th.dim);
            RECT nr = { cx - 12, dotY - 10, cx + 12, dotY + 10 };
            ::DrawTextW(dc, num, -1, &nr, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOCLIP);
        }

        ::SelectObject(dc, g_fontSmall);
        ::SetTextColor(dc, (done || current) ? g_th.txtHi : g_th.dim);
        RECT lr = { cx - gap / 2 + 4, dotY + 15, cx + gap / 2 - 4, dotY + 33 };
        ::DrawTextW(dc, kStepNames[i], -1, &lr, DT_CENTER | DT_SINGLELINE | DT_TOP | DT_END_ELLIPSIS);
    }

    // ── 进度条
    RECT track = { UI_PAD, 144, right, 150 };
    FillRoundRect(dc, track, 3, g_th.track);
    RECT fill = track;
    if (g_finished || g_failed >= 0) {
        // 完成/失败都画满：一个是绿，一个是红，颜色自己说明结果
    } else if (g_pct >= 0) {
        int w = (track.right - track.left) * (g_pct > 100 ? 100 : g_pct) / 100;
        fill.right = fill.left + w;
    } else {
        int span = track.right - track.left;
        int bw = span * 30 / 100;
        int x = (span - bw) * g_marquee / 100;
        fill.left += x;
        fill.right = fill.left + bw;
    }
    if (fill.right - fill.left >= 6) {
        FillRoundRect(dc, fill, 3, (g_failed >= 0) ? g_th.acc : (g_finished ? g_th.run : g_th.acc));
    }

    // ── 动作明细 + 百分比
    ::SelectObject(dc, g_fontBody);
    ::SetTextColor(dc, g_th.txt);
    RECT dr = { UI_PAD, 158, right - 58, 178 };
    ::DrawTextW(dc, g_detail.c_str(), -1, &dr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    if (g_pct >= 0 || g_finished || g_failed >= 0) {
        wchar_t pb[16];
        int shown = g_failed >= 0 ? 0 : (g_finished ? 100 : (g_pct > 100 ? 100 : g_pct));
        if (g_failed >= 0) _snwprintf_s(pb, _countof(pb), _TRUNCATE, L"失败");
        else               _snwprintf_s(pb, _countof(pb), _TRUNCATE, L"%d%%", shown);
        ::SelectObject(dc, g_fontBody);
        ::SetTextColor(dc, g_th.txtHi);
        RECT pr = { right - 54, 158, right, 178 };
        ::DrawTextW(dc, pb, -1, &pr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOCLIP);
    }

    // ── 底部状态
    const int stY = 194;
    COLORREF dotCol = (g_failed >= 0) ? g_th.acc : g_th.run;
    CircleDot(dc, UI_PAD + 3, stY, 3, dotCol, dotCol, 1);
    ::SelectObject(dc, g_fontSmall);
    ::SetTextColor(dc, g_th.dim);
    RECT fr = { UI_PAD + 13, stY - 10, right, stY + 10 };
    ::DrawTextW(dc, g_footer.c_str(), -1, &fr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    ::EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK UiProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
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
    case WM_NCHITTEST:
        return HTCAPTION;            // 无边框：整块可拖
    case WM_NCLBUTTONDBLCLK:
        return 0;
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

static void UiPump()
{
    MSG msg;
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
}

static void UiInit()
{
    LoadUiTheme();

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = UiProc;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"SusaUpdaterWnd";
    ::RegisterClassExW(&wc);

    int sw = ::GetSystemMetrics(SM_CXSCREEN), sh = ::GetSystemMetrics(SM_CYSCREEN);
    g_wnd = ::CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"SUSA Toolbox 更新",
                              WS_POPUP | WS_SYSMENU,
                              (sw - UI_W) / 2, (sh - UI_H) / 2, UI_W, UI_H,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_wnd) return;

    // 圆角：直径 26 ≈ 半径 13，和工具箱窗口的 12 差半个像素
    HRGN rgn = ::CreateRoundRectRgn(0, 0, UI_W + 1, UI_H + 1, 26, 26);
    ::SetWindowRgn(g_wnd, rgn, TRUE);

    g_fontTitle = ::CreateFontW(-S(19), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontBody  = ::CreateFontW(-S(17), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontSmall = ::CreateFontW(-S(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontBadge = ::CreateFontW(-S(17), 0, 0, 0, FW_HEAVY, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Microsoft YaHei UI");

    ::ShowWindow(g_wnd, SW_SHOWNORMAL);
    ::UpdateWindow(g_wnd);
    ::SetTimer(g_wnd, ID_TIMER_MARQUEE, 40, nullptr);
    UiPump();
}

// step 决定五个圆点走到哪；pct < 0 表示不确定态
static void UiSet(int step, int pct, const wchar_t* detail)
{
    if (step >= 0 && step < 5) g_step = step;
    g_pct = pct;
    if (detail) g_detail = detail;
    if (!g_wnd) return;
    ::InvalidateRect(g_wnd, nullptr, FALSE);
    ::UpdateWindow(g_wnd);
    UiPump();
}

static void UiTitle(const std::wstring& t)
{
    g_title = t;
    if (g_wnd) ::InvalidateRect(g_wnd, nullptr, FALSE);
}

// 成功收尾
static void UiDone(const std::wstring& footer)
{
    g_finished = true;
    g_failed = -1;
    g_pct = 100;
    g_step = 4;
    g_detail = L"已安装新版本";
    g_footer = footer;
    if (g_wnd) {
        ::InvalidateRect(g_wnd, nullptr, FALSE);
        ::UpdateWindow(g_wnd);
        UiPump();
    }
}

// 失败收尾：停在哪一步就红叉在哪一步
static void UiFail(int step, const wchar_t* reason, const std::wstring& footer)
{
    g_failed = (step >= 0 && step < 5) ? step : g_step;
    g_finished = false;
    g_detail = reason ? reason : L"";
    g_footer = footer;
    if (g_wnd) {
        ::InvalidateRect(g_wnd, nullptr, FALSE);
        ::UpdateWindow(g_wnd);
        UiPump();
    }
}

static void UiSleep(int ms)
{
    // 分段泵消息，别让窗口变成白块
    const int step = 25;
    for (int t = 0; t < ms; t += step) {
        ::Sleep(step);
        UiPump();
    }
}

static void UiClose()
{
    g_done = true;
    if (g_wnd) {
        ::KillTimer(g_wnd, ID_TIMER_MARQUEE);
        ::DestroyWindow(g_wnd);
        g_wnd = nullptr;
        UiPump();
    }
    if (g_fontTitle) { ::DeleteObject(g_fontTitle); g_fontTitle = nullptr; }
    if (g_fontBody)  { ::DeleteObject(g_fontBody);  g_fontBody  = nullptr; }
    if (g_fontSmall) { ::DeleteObject(g_fontSmall); g_fontSmall = nullptr; }
    if (g_fontBadge) { ::DeleteObject(g_fontBadge); g_fontBadge = nullptr; }
    if (g_fontBrand) { ::DeleteObject(g_fontBrand); g_fontBrand = nullptr; }
    if (g_fontNum)   { ::DeleteObject(g_fontNum);   g_fontNum   = nullptr; }
}


// ---------------------------------------------------------------- v2 helpers

// 从包名解析版本：...\SUSA-Toolbox-0.1.0-alpha.4-win64.zip -> 0.1.0-alpha.4
static std::wstring VersionFromPackage(const std::wstring& pkg)
{
    std::wstring n = pkg;
    size_t s = n.find_last_of(L"\\/");
    if (s != std::wstring::npos) n = n.substr(s + 1);
    size_t dot = n.find_last_of(L'.');
    if (dot != std::wstring::npos) n = n.substr(0, dot);

    const std::wstring pre = L"SUSA-Toolbox-";
    if (n.size() > pre.size() && NormPath(n.substr(0, pre.size())) == NormPath(pre))
        n = n.substr(pre.size());
    const std::wstring suf = L"-win64";
    if (n.size() > suf.size() && NormPath(n.substr(n.size() - suf.size())) == NormPath(suf))
        n = n.substr(0, n.size() - suf.size());

    for (size_t i = 0; i < n.size(); ++i)
        if (n[i] >= L'0' && n[i] <= L'9') return n;
    return std::wstring();
}

static std::wstring WithV(const std::wstring& v)
{
    if (v.empty()) return v;
    if (v[0] == L'v' || v[0] == L'V') return v;
    return L"v" + v;
}

struct Version { int a = 0, b = 0, c = 0; int kind = 9; int build = 0; bool ok = false; };

// 0.1.0-alpha.4 / v0.1.0 / 0.1.0-beta.2 ：kind 1=alpha 2=beta 3=rc 9=正式
static Version ParseVer(const std::wstring& s)
{
    Version v;
    if (s.empty()) return v;
    size_t i = (s[0] == L'v' || s[0] == L'V') ? 1 : 0;
    int* dst[3] = { &v.a, &v.b, &v.c };
    int part = 0;
    bool anyNum = false;
    while (i < s.size() && part < 3) {
        wchar_t ch = s[i];
        if (ch >= L'0' && ch <= L'9') { *dst[part] = *dst[part] * 10 + (int)(ch - L'0'); anyNum = true; ++i; }
        else if (ch == L'.') { ++part; ++i; }
        else break;
    }
    if (!anyNum) return v;
    std::wstring tail = (i < s.size()) ? s.substr(i) : std::wstring();
    if (tail.find(L"alpha") != std::wstring::npos) v.kind = 1;
    else if (tail.find(L"beta") != std::wstring::npos) v.kind = 2;
    else if (tail.find(L"rc") != std::wstring::npos) v.kind = 3;
    size_t p = tail.find_last_of(L"0123456789");
    if (p != std::wstring::npos) {
        size_t q = p;
        while (q > 0 && tail[q - 1] >= L'0' && tail[q - 1] <= L'9') --q;
        v.build = (int)wcstoul(tail.substr(q, p - q + 1).c_str(), nullptr, 10);
    }
    v.ok = true;
    return v;
}

// true = 包比当前旧，应当拦下；任一方解析不出来就放行
static bool IsDowngrade(const std::wstring& pkgVer, const std::wstring& curVer)
{
    Version p = ParseVer(pkgVer), c = ParseVer(curVer);
    if (!p.ok || !c.ok) return false;
    if (p.a != c.a) return p.a < c.a;
    if (p.b != c.b) return p.b < c.b;
    if (p.c != c.c) return p.c < c.c;
    if (p.kind != c.kind) return p.kind < c.kind;
    return p.build < c.build;
}

static bool Sha256File(const std::wstring& path, std::wstring& outHex)
{
    outHex.clear();
    HANDLE f = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    std::vector<UCHAR> obj;
    DWORD cbObj = 0, cbHash = 0, got = 0;
    bool ok = false;

    if (BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
        BCRYPT_SUCCESS(::BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&cbObj, sizeof(cbObj), &got, 0)) &&
        BCRYPT_SUCCESS(::BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (PUCHAR)&cbHash, sizeof(cbHash), &got, 0))) {
        obj.resize(cbObj ? cbObj : 1);
        if (BCRYPT_SUCCESS(::BCryptCreateHash(alg, &h, obj.data(), cbObj, nullptr, 0, 0))) {
            std::vector<UCHAR> buf(1 << 16);
            DWORD rd = 0;
            bool readOk = true;
            for (;;) {
                if (!::ReadFile(f, buf.data(), (DWORD)buf.size(), &rd, nullptr)) { readOk = false; break; }
                if (rd == 0) break;
                if (!BCRYPT_SUCCESS(::BCryptHashData(h, buf.data(), rd, 0))) { readOk = false; break; }
            }
            if (readOk) {
                std::vector<UCHAR> dig(cbHash);
                if (BCRYPT_SUCCESS(::BCryptFinishHash(h, dig.data(), cbHash, 0))) {
                    static const wchar_t* hexd = L"0123456789abcdef";
                    outHex.reserve((size_t)cbHash * 2);
                    for (DWORD i = 0; i < cbHash; ++i) {
                        outHex.push_back(hexd[dig[i] >> 4]);
                        outHex.push_back(hexd[dig[i] & 0x0F]);
                    }
                    ok = true;
                }
            }
            ::BCryptDestroyHash(h);
        }
    }
    if (alg) ::BCryptCloseAlgorithmProvider(alg, 0);
    ::CloseHandle(f);
    return ok;
}

static unsigned long long FreeBytesAt(const std::wstring& dir)
{
    ULARGE_INTEGER avail;
    avail.QuadPart = 0;
    if (::GetDiskFreeSpaceExW(dir.c_str(), &avail, nullptr, nullptr)) return avail.QuadPart;
    return 0;
}

static bool CanWriteDir(const std::wstring& dir)
{
    std::wstring probe = Join(dir, L".susa-write-probe.tmp");
    HANDLE h = ::CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    ::CloseHandle(h);
    return true;
}

// 用户数据区：这三个目录一律不覆盖（包里只有空目录，真内容归用户）
static bool IsUserArea(const std::wstring& rel)
{
    std::wstring n = NormPath(rel);
    return n == L"data" || n.rfind(L"data/", 0) == 0 ||
           n == L"tools" || n.rfind(L"tools/", 0) == 0 ||
           n == L"updates" || n.rfind(L"updates/", 0) == 0;
}

// manifest.txt 每行 "<sha256>  <相对路径>"；返回 false 表示校验失败
static bool VerifyManifest(const std::wstring& src, std::wstring& badRel)
{
    badRel.clear();
    std::wstring mf = Join(src, L"manifest.txt");
    HANDLE f = ::CreateFileW(mf.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { LogF(L"manifest.txt absent, skip content verify"); return true; }

    LARGE_INTEGER sz{};
    ::GetFileSizeEx(f, &sz);
    if (sz.QuadPart <= 0 || sz.QuadPart > (16 << 20)) { ::CloseHandle(f); LogF(L"manifest.txt odd size, skip verify"); return true; }
    std::string raw((size_t)sz.QuadPart, '\0');
    DWORD rd = 0;
    ::ReadFile(f, &raw[0], (DWORD)raw.size(), &rd, nullptr);
    ::CloseHandle(f);
    raw.resize(rd);

    int wlen = ::MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), nullptr, 0);
    std::wstring text((size_t)(wlen > 0 ? wlen : 0), L'\0');
    if (wlen > 0) ::MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), &text[0], wlen);

    int checked = 0, missing = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find(L'\n', pos);
        if (eol == std::wstring::npos) eol = text.size();
        std::wstring line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
        if (line.size() < 66) continue;

        std::wstring want = line.substr(0, 64);
        std::wstring rel = line.substr(64);
        size_t p = rel.find_first_not_of(L" ");
        if (p == std::wstring::npos) continue;
        rel = rel.substr(p);
        for (size_t i = 0; i < rel.size(); ++i) if (rel[i] == L'/') rel[i] = L'\\';

        std::wstring full = Join(src, rel);
        if (!Exists(full)) { ++missing; badRel = rel; LogF(L"manifest: missing file %s", rel.c_str()); break; }

        std::wstring got;
        if (!Sha256File(full, got)) { ++missing; badRel = rel; LogF(L"manifest: cannot hash %s", rel.c_str()); break; }
        if (NormPath(got) != NormPath(want)) {
            badRel = rel;
            LogF(L"manifest: hash mismatch %s (want %s got %s)", rel.c_str(), want.c_str(), got.c_str());
            break;
        }
        ++checked;
    }
    LogF(L"manifest verified %d file(s)%s", checked, badRel.empty() ? L"" : L" (FAILED)");
    return badRel.empty();
}

// updates\*.log 只留最近 keep 份（含本次这份）
static void TrimLogs(const std::wstring& updDir, size_t keep)
{
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd{};
    HANDLE h = ::FindFirstFileW((updDir + L"\\updater-*.log").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        names.push_back(fd.cFileName);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    if (names.size() <= keep) return;
    for (size_t i = 0; i < names.size(); ++i)
        for (size_t j = i + 1; j < names.size(); ++j)
            if (NormPath(names[j]) > NormPath(names[i])) { std::wstring t = names[i]; names[i] = names[j]; names[j] = t; }
    for (size_t i = keep; i < names.size(); ++i) {
        ::DeleteFileW(Join(updDir, names[i]).c_str());
        LogF(L"removed old log: %s", names[i].c_str());
    }
}
// ---------------------------------------------------------------- main flow

int wmain(int argc, wchar_t** argv) {
    // 同一时间只允许一个更新器（避免连点两次、或两个实例互相踩文件）
    HANDLE one = ::CreateMutexW(nullptr, TRUE, L"Global\\SusaToolboxUpdater");
    if (one && ::GetLastError() == ERROR_ALREADY_EXISTS) {
        ::CloseHandle(one);
        return 6;
    }

    std::wstring root, pkg, tag, cur, relaunch = L"SUSA Toolbox.exe";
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
        } else if (a == L"--current") {
            if (!take(cur)) return 5;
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
    // 版号以包名为准（用户看到的就是下载下来的那个文件）；包名解析不出来才退回 --tag
    std::wstring pkgVer = VersionFromPackage(pkg);
    if (pkgVer.empty()) pkgVer = tag;
    std::wstring shownVer = WithV(pkgVer);
    LogF(L"version shown=%s (package=%s tag=%s current=%s)",
         shownVer.c_str(), pkgVer.c_str(), tag.c_str(), cur.c_str());
    UiTitle(std::wstring(L"正在更新到 ") + shownVer);
    UiSet(0, -1, L"正在等待工具箱退出…");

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
        UiTitle(L"更新失败，已回滚");
        UiFail(g_step, msg, L"旧版本保持原样，正在重新打开");
        UiSleep(2600);
        UiClose();
        restartApp();     // 失败也要把程序带回来，否则用户看到的是「程序没了」
        return code;
    };

    if (!Exists(pkg)) {
        LogF(L"package missing: %s", pkg.c_str());
        return failWith(5, L"更新包不见了");
    }

    // ---- 0. 预检：写权限、磁盘空间、降级保护（都在动文件之前）
    if (!CanWriteDir(root)) {
        LogF(L"preflight: root not writable: %s", root.c_str());
        UiSet(0, -1, L"没有写入权限");
        return failWith(5, L"没有写入权限，请用管理员身份运行");
    }
    {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        unsigned long long pkgSize = 0;
        if (::GetFileAttributesExW(pkg.c_str(), GetFileExInfoStandard, &fa))
            pkgSize = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        // 峰值用量：包本身 + 解压一份 + 备份一份，再留 64MB 余量
        unsigned long long need = pkgSize * 3 + (64ull << 20);
        unsigned long long freeB = FreeBytesAt(root);
        LogF(L"preflight: free=%llu MB, need=%llu MB", freeB >> 20, need >> 20);
        if (freeB != 0 && freeB < need) {
            UiSet(0, -1, L"磁盘空间不足");
            return failWith(3, L"磁盘空间不够，先清点空间再更新");
        }
    }
    if (!cur.empty() && !pkgVer.empty() && IsDowngrade(pkgVer, cur)) {
        LogF(L"preflight: downgrade refused (%s -> %s)", cur.c_str(), pkgVer.c_str());
        UiSet(0, -1, L"这是旧版本，已停止");
        return failWith(5, L"这个包比当前版本还老，已停止更新");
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
    UiSet(0, -1, L"正在清理旧文件…");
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
    UiSet(1, -1, L"正在解压更新包…");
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

    // ---- 4b. 包完整性：拿 manifest.txt 逐个核对，坏一个就停（此时还没动过任何文件）
    {
        std::wstring bad;
        if (!VerifyManifest(src, bad)) {
            DeleteTree(stage);
            return failWith(3, L"更新包内容不完整，请重新下载");
        }
    }

    // 自己正在运行的这份 exe：任何时候都拷不动（共享冲突），必须跳过
    wchar_t selfBuf[MAX_PATH * 4];
    DWORD selfLen = ::GetModuleFileNameW(nullptr, selfBuf, _countof(selfBuf));
    std::wstring selfPath = selfLen ? std::wstring(selfBuf, selfLen) : std::wstring();
    if (!selfPath.empty()) LogF(L"self=%s", selfPath.c_str());

    // ---- 5. backup every file that will be overwritten
    std::wstring backup = Join(updDir, std::wstring(L"backup-") + ts);
    EnsureDir(backup);
    std::vector<std::wstring> backed;
    std::vector<std::wstring> created;   // 原来不存在的新增文件：失败回滚时要删掉，否则留一堆孤儿
    for (int i = 0; i < total; ++i) {
        const std::wstring& rel = files[(size_t)i];
        if (IsUserArea(rel)) { LogF(L"skip user data: %s", rel.c_str()); continue; }
        std::wstring dst = Join(root, rel);
        if (!Exists(dst)) { created.push_back(rel); continue; }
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
            UiSet(2, 5 + 30 * (i + 1) / (total ? total : 1), det);
        }
    }
    LogF(L"backup dir: %s (%zu file(s) saved)", backup.c_str(), backed.size());

    // ---- 6. copy stage -> root
    int copied = 0;
    int skippedSelf = 0;
    int skippedUser = 0;
    std::wstring newUpdater;      // 新版更新器，退出时替换自己
    std::wstring failedRel;
    for (int i = 0; i < total; ++i) {
        const std::wstring& rel = files[(size_t)i];
        if (IsUserArea(rel)) { ++skippedUser; continue; }
        std::wstring dst = Join(root, rel);
        if (SamePath(dst, selfPath)) {
            // 正在运行的这份自己拷不动：先把新版放进 updates\，走的时候再换上去
            std::wstring staged = Join(updDir, L"SusaUpdater.new.exe");
            if (CopyOne(Join(src, rel), staged)) {
                newUpdater = staged;
                LogF(L"updater staged: %s", staged.c_str());
            } else {
                LogF(L"updater stage failed err=%lu", ::GetLastError());
            }
            ++skippedSelf;
        } else if (!CopyOne(Join(src, rel), dst)) {
            DWORD err = ::GetLastError();
            // err=32/5：杀软、索引服务、资源管理器预览短暂占用，退避重试三次
            bool retried = false;
            for (int t = 0; t < 3 && !retried; ++t) {
                ::Sleep(300);
                UiPump();
                retried = CopyOne(Join(src, rel), dst);
            }
            if (!retried) {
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
            UiSet(3, 35 + 60 * (i + 1) / (total ? total : 1), det);
        }
    }
    if (skippedUser) LogF(L"skipped %d user-data path(s)", skippedUser);

    if (!failedRel.empty()) {
        LogF(L"copy aborted after %d file(s), rolling back", copied);
        UiSet(3, -1, L"安装出错，正在回滚…");
        int restored = 0;
        for (size_t i = 0; i < backed.size(); ++i) {
            if (CopyOne(Join(backup, backed[i]), Join(root, backed[i]))) ++restored;
            if ((i % 8) == 0) UiPump();
        }
        int removed = 0;
        for (size_t i = 0; i < created.size(); ++i) {
            if (::DeleteFileW(Join(root, created[i]).c_str())) ++removed;
            if ((i % 16) == 0) UiPump();
        }
        LogF(L"rolled back (%d/%zu file(s) restored from %s, %d/%zu new file(s) removed)",
             restored, backed.size(), backup.c_str(), removed, created.size());
        DeleteTree(stage);
        return failWith(4, L"写入文件失败，已回滚");
    }
    LogF(L"copied %d file(s) into root (skipped self: %d)", copied, skippedSelf);

    // ---- 7. done
    DeleteTree(stage);
    LogF(L"stage dir removed");    if (!Exists(Join(root, relaunch))) LogF(L"warning: relaunch target not found: %s", relaunch.c_str());

    // 更新器自更新：自己拷不动自己，排到下次开机由系统替换；主程序启动时也会补一次
    if (!newUpdater.empty()) {
        if (::MoveFileExW(newUpdater.c_str(), selfPath.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_DELAY_UNTIL_REBOOT)) {
            LogF(L"updater scheduled for replacement on reboot");
        } else {
            LogF(L"updater replacement not scheduled err=%lu (kept at %s)",
                 ::GetLastError(), newUpdater.c_str());
        }
    }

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

    UiTitle(std::wstring(L"更新完成 ") + shownVer);
    UiDone(L"正在重启工具箱…");
    LogF(L"done");
    UiSleep(2000);
    UiClose();
    restartApp();
    TrimLogs(updDir, 10);
    LogF(L"exit code 0");
    return 0;
}
