// SUSA Toolbox standalone updater.
// Pure Win32 + C++17, no Qt, static CRT (/MT).
// Contract:
//   SusaUpdater.exe --root <dir> --package <zip> --tag <ver> --wait-pid <pid> [--relaunch <exe>]
// Exit: 0 ok / 2 wait timeout / 3 extract|verify failed / 4 copy failed (rolled back) / 5 bad args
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
    ::FreeConsole();

    LogF(L"==== SUSA Toolbox updater start ====");
    LogF(L"root=%s", root.c_str());
    LogF(L"package=%s", pkg.c_str());
    LogF(L"tag=%s", tag.c_str());
    LogF(L"wait-pid=%lu (%s)", pid, hasPid ? L"given" : L"absent, skip wait");
    LogF(L"relaunch=%s", relaunch.c_str());
    LogF(L"exe=%s", logPath.c_str());

    if (!Exists(pkg)) {
        LogF(L"package missing: %s", pkg.c_str());
        LogF(L"exit code 5");
        return 5;
    }

    // ---- 1. wait for the main process to exit
    if (hasPid && pid != 0) {
        HANDLE hp = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!hp) {
            LogF(L"wait: OpenProcess(%lu) failed err=%lu (already exited?), continue", pid, ::GetLastError());
        } else {
            DWORD r = ::WaitForSingleObject(hp, 120000);
            ::CloseHandle(hp);
            if (r == WAIT_OBJECT_0) {
                LogF(L"wait: pid %lu exited", pid);
            } else if (r == WAIT_TIMEOUT) {
                LogF(L"wait timeout (120s) on pid %lu", pid);
                LogF(L"exit code 2");
                return 2;
            } else {
                LogF(L"wait: WaitForSingleObject failed err=%lu", ::GetLastError());
                LogF(L"exit code 2");
                return 2;
            }
        }
    }

    // ---- 2. stage dir
    std::wstring stage = Join(updDir, std::wstring(L"_stage-") + tag);
    if (!DeleteTree(stage)) {
        LogF(L"cannot clean stale stage dir: %s", stage.c_str());
        LogF(L"exit code 3");
        return 3;
    }
    if (!::CreateDirectoryW(stage.c_str(), nullptr)) {
        LogF(L"cannot create stage dir %s err=%lu", stage.c_str(), ::GetLastError());
        LogF(L"exit code 3");
        return 3;
    }
    LogF(L"stage dir: %s", stage.c_str());

    // ---- 3. extract with bsdtar
    std::wstring cmd = L"\"" + TarExe() + L"\" -xf \"" + pkg + L"\" -C \"" + stage + L"\"";
    LogF(L"extract: %s", cmd.c_str());
    DWORD rc = RunAndWait(cmd);
    if (rc != 0) {
        LogF(L"extract failed (tar exit=%lu)", rc);
        DeleteTree(stage);
        LogF(L"exit code 3");
        return 3;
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
            LogF(L"exit code 3");
            return 3;
        }
        src = found;
        LogF(L"package root: %s", src.c_str());
    }

    std::vector<std::wstring> files;
    EnumFiles(src, L"", files);
    LogF(L"extracted %zu file(s)", files.size());

    // ---- 5. backup every file that will be overwritten
    std::wstring backup = Join(updDir, std::wstring(L"backup-") + ts);
    EnsureDir(backup);
    std::vector<std::wstring> backed;
    for (const auto& rel : files) {
        std::wstring dst = Join(root, rel);
        if (!Exists(dst)) continue;
        if (!CopyOne(dst, Join(backup, rel))) {
            LogF(L"backup copy failed: %s err=%lu", rel.c_str(), ::GetLastError());
            DeleteTree(stage);
            DeleteTree(backup);
            LogF(L"exit code 4");
            return 4;
        }
        backed.push_back(rel);
    }
    LogF(L"backup dir: %s (%zu file(s) saved)", backup.c_str(), backed.size());

    // ---- 6. copy stage -> root
    wchar_t self[MAX_PATH * 4];
    DWORD selfLen = ::GetModuleFileNameW(nullptr, self, _countof(self));
    std::wstring selfPath = selfLen ? std::wstring(self, selfLen) : std::wstring();
    int copied = 0;
    std::wstring failedRel;
    for (const auto& rel : files) {
        std::wstring dst = Join(root, rel);
        if (!selfPath.empty() && _wcsicmp(dst.c_str(), selfPath.c_str()) == 0) {
            LogF(L"skip running updater itself: %s", rel.c_str());
            continue;
        }
        if (!CopyOne(Join(src, rel), dst)) {
            failedRel = rel;
            LogF(L"copy failed: %s -> %s err=%lu", rel.c_str(), dst.c_str(), ::GetLastError());
            break;
        }
        ++copied;
    }

    if (!failedRel.empty()) {
        LogF(L"copy aborted after %d file(s), rolling back", copied);
        int restored = 0;
        for (const auto& rel : backed) {
            if (CopyOne(Join(backup, rel), Join(root, rel))) ++restored;
        }
        LogF(L"rolled back (%d/%zu file(s) restored from %s)", restored, backed.size(), backup.c_str());
        DeleteTree(stage);
        LogF(L"exit code 4");
        return 4;
    }
    LogF(L"copied %d file(s) into root", copied);

    // ---- 7. done
    DeleteTree(stage);
    LogF(L"stage dir removed");
    if (!Exists(Join(root, relaunch))) LogF(L"warning: relaunch target not found: %s", relaunch.c_str());
    LogF(L"done");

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

    LogF(L"exit code 0");
    return 0;
}
