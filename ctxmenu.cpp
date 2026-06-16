// ctxmenu.cpp : Show and execute shell context menu for a specified file/folder.
// - Shows the Explorer context menu (including shell extensions)
// - Lets you use keyboard immediately (Up/Down/Enter/Esc) after showing the menu
//
// Build (MSVC):
//   cl /EHsc /std:c++17 ctxmenu.cpp /link ole32.lib shell32.lib user32.lib /SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup
//
// Build (MinGW-w64):
//   g++ -std=c++17 -municode -mwindows ctxmenu.cpp -lole32 -lshell32 -luser32 -luuid -o ctxmenu.exe

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <objbase.h>

#include <iostream>
#include <string>
#include <unordered_set>

static IContextMenu2* g_pcm2 = nullptr;
static IContextMenu3* g_pcm3 = nullptr;

static void ReleaseMenuInterfaces() {
    if (g_pcm3) { g_pcm3->Release(); g_pcm3 = nullptr; }
    if (g_pcm2) { g_pcm2->Release(); g_pcm2 = nullptr; }
}

static std::wstring HrToWString(HRESULT hr) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, hr, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                   (LPWSTR)&buf, 0, nullptr);
    std::wstring s = buf ? buf : L"(no message)";
    if (buf) LocalFree(buf);
    return s;
}

// Window proc to forward menu messages to IContextMenu2/3
static LRESULT CALLBACK MenuHostWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_pcm3) {
        LRESULT result = 0;
        if (SUCCEEDED(g_pcm3->HandleMenuMsg2(msg, wParam, lParam, &result))) {
            return result;
        }
    } else if (g_pcm2) {
        switch (msg) {
        case WM_INITMENUPOPUP:
        case WM_DRAWITEM:
        case WM_MEASUREITEM:
            g_pcm2->HandleMenuMsg(msg, wParam, lParam);
            return 0;
        default:
            break;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static HWND CreateHiddenHostWindow(HINSTANCE hInst) {
    const wchar_t CLASS_NAME[] = L"CtxMenuHostWindowClass";

    // RegisterClassW returns 0 if already registered; that's fine.
    WNDCLASSW wc{};
    wc.lpfnWndProc   = MenuHostWndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = CLASS_NAME;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    // WS_EX_TOOLWINDOW: helps avoid Alt+Tab presence and can improve behavior in some environments
    HWND hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        CLASS_NAME, L"",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, hInst, nullptr);

    return hwnd;
}

static void PrepareForImmediateKeyboardMenu(HWND hwndOwner) {
    // Key point:
    // Menus don't have an HWND to SetFocus(). Keyboard input is routed based on the active/foreground owner.
    // On some setups, SetForegroundWindow is restricted if another thread owns the foreground.
    // AttachThreadInput temporarily shares input queues to make activation/foreground changes effective.

    HWND hwndFG = GetForegroundWindow();
    DWORD fgThread = hwndFG ? GetWindowThreadProcessId(hwndFG, nullptr) : 0;
    DWORD myThread = GetCurrentThreadId();

    if (fgThread && fgThread != myThread) {
        AttachThreadInput(myThread, fgThread, TRUE);
    }

    // Bring our owner window to a state where the popup menu receives keyboard immediately
    SetActiveWindow(hwndOwner);
    SetForegroundWindow(hwndOwner);
    BringWindowToTop(hwndOwner);
    SetFocus(hwndOwner);

    // Optional "insurance" (usually not necessary; enable if your environment steals foreground):
    // SetWindowPos(hwndOwner, HWND_TOPMOST,   0,0,0,0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    // SetWindowPos(hwndOwner, HWND_NOTOPMOST, 0,0,0,0, SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);

    if (fgThread && fgThread != myThread) {
        AttachThreadInput(myThread, fgThread, FALSE);
    }
}

static bool ShowContextMenuForPath(const std::wstring& path) {
    HRESULT hr;

    // Parse path to PIDL
    PIDLIST_ABSOLUTE pidl = nullptr;
    SFGAOF sfgao = 0;
    hr = SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, &sfgao);
    if (FAILED(hr) || !pidl) {
        std::wcerr << L"SHParseDisplayName failed: " << HrToWString(hr) << L"\n";
        return false;
    }

    // Bind to parent folder and get child PIDL
    IShellFolder* psfParent = nullptr;
    PCUITEMID_CHILD pidlChild = nullptr;
    hr = SHBindToParent(pidl, IID_PPV_ARGS(&psfParent), &pidlChild);
    if (FAILED(hr) || !psfParent || !pidlChild) {
        std::wcerr << L"SHBindToParent failed: " << HrToWString(hr) << L"\n";
        CoTaskMemFree(pidl);
        return false;
    }

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    HWND hwndHost = CreateHiddenHostWindow(hInst);
    if (!hwndHost) {
        std::wcerr << L"CreateHiddenHostWindow failed.\n";
        psfParent->Release();
        CoTaskMemFree(pidl);
        return false;
    }

    // Get IContextMenu
    IContextMenu* pcm = nullptr;
    hr = psfParent->GetUIObjectOf(hwndHost, 1, &pidlChild, IID_IContextMenu, nullptr, (void**)&pcm);
    if (FAILED(hr) || !pcm) {
        std::wcerr << L"GetUIObjectOf(IContextMenu) failed: " << HrToWString(hr) << L"\n";
        DestroyWindow(hwndHost);
        psfParent->Release();
        CoTaskMemFree(pidl);
        return false;
    }

    // Optional: query IContextMenu2/3 for message forwarding
    ReleaseMenuInterfaces();
    pcm->QueryInterface(IID_PPV_ARGS(&g_pcm3));
    if (!g_pcm3) pcm->QueryInterface(IID_PPV_ARGS(&g_pcm2));

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) {
        std::wcerr << L"CreatePopupMenu failed.\n";
        ReleaseMenuInterfaces();
        pcm->Release();
        DestroyWindow(hwndHost);
        psfParent->Release();
        CoTaskMemFree(pidl);
        return false;
    }

    const UINT idCmdFirst = 1;
    const UINT idCmdLast  = 0x7FFF;

    hr = pcm->QueryContextMenu(hMenu, 0, idCmdFirst, idCmdLast, CMF_NORMAL);
    if (FAILED(hr)) {
        std::wcerr << L"QueryContextMenu failed: " << HrToWString(hr) << L"\n";
        DestroyMenu(hMenu);
        ReleaseMenuInterfaces();
        pcm->Release();
        DestroyWindow(hwndHost);
        psfParent->Release();
        CoTaskMemFree(pidl);
        return false;
    }

    // Show menu at cursor
    POINT pt{};
    GetCursorPos(&pt);

    // **Important**: prepare so the popup menu is keyboard-ready immediately
    PrepareForImmediateKeyboardMenu(hwndHost);

    UINT cmd = TrackPopupMenuEx(
        hMenu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON, // add TPM_NOANIMATION if you like
        pt.x, pt.y,
        hwndHost,
        nullptr);

    // Required trick: post a benign message to avoid menu "sticking"
    PostMessageW(hwndHost, WM_NULL, 0, 0);

    // Snapshot all visible top-level windows before invoking, so we can detect
    // new windows that the command opens (Properties runs in explorer.exe on
    // Windows 11, so we can't rely on owner/process matching).
    std::unordered_set<HWND> before;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        if (IsWindowVisible(h))
            reinterpret_cast<std::unordered_set<HWND>*>(lp)->insert(h);
        return TRUE;
    }, (LPARAM)&before);

    bool ok = true;
    if (cmd >= idCmdFirst && cmd <= idCmdLast) {
        // Invoke chosen command
        CMINVOKECOMMANDINFOEX info{};
        info.cbSize = sizeof(info);
        info.fMask  = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        info.hwnd   = hwndHost;
        info.lpVerb  = MAKEINTRESOURCEA(cmd - idCmdFirst);
        info.lpVerbW = MAKEINTRESOURCEW(cmd - idCmdFirst);
        info.nShow  = SW_SHOWNORMAL;
        info.ptInvoke = pt;

        hr = pcm->InvokeCommand((LPCMINVOKECOMMANDINFO)&info);
        if (FAILED(hr)) {
            std::wcerr << L"InvokeCommand failed: " << HrToWString(hr) << L"\n";
            ok = false;
        }

        // Watch for new visible top-level windows that appeared after InvokeCommand.
        // Give up to 2 seconds for them to appear; once seen, wait until they close.
        if (ok) {
            auto newWindowCount = [&]() -> int {
                struct Ctx { std::unordered_set<HWND>* before; int count; };
                Ctx ctx = { &before, 0 };
                EnumWindows([](HWND h, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<Ctx*>(lp);
                    if (IsWindowVisible(h) && c->before->find(h) == c->before->end())
                        c->count++;
                    return TRUE;
                }, (LPARAM)&ctx);
                return ctx.count;
            };

            const DWORD deadline = GetTickCount() + 2000;
            bool dialogAppeared = false;
            SetTimer(hwndHost, 1, 100, nullptr);
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0)) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
                if (msg.message == WM_TIMER && msg.hwnd == hwndHost) {
                    int n = newWindowCount();
                    if (n > 0) {
                        dialogAppeared = true;
                    } else if (dialogAppeared || GetTickCount() >= deadline) {
                        PostQuitMessage(0);
                    }
                }
            }
            KillTimer(hwndHost, 1);
        }
    }

    DestroyMenu(hMenu);
    ReleaseMenuInterfaces();
    pcm->Release();
    DestroyWindow(hwndHost);
    psfParent->Release();
    CoTaskMemFree(pidl);

    return ok;
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 2) {
        std::wcerr << L"�g����: ctxmenu.exe \"C:\\path\\to\\file_or_folder\"\n";
        return 2;
    }

    // Resolve to full path (optional)
    wchar_t full[MAX_PATH];
    DWORD n = GetFullPathNameW(argv[1], MAX_PATH, full, nullptr);
    std::wstring path = (n > 0 && n < MAX_PATH) ? full : argv[1];

    // Initialize COM (STA is typical for shell UI)
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) {
        std::wcerr << L"CoInitializeEx failed: " << HrToWString(hr) << L"\n";
        return 1;
    }

    bool ok = ShowContextMenuForPath(path);

    CoUninitialize();
    return ok ? 0 : 1;
}
