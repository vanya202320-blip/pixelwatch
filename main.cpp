// language: C++, file: main.cpp, target: Windows 10/11, MSVC
// PixelWatch — утилита захвата и сравнения цвета в выбранной области экрана.

#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <vector>
#include <atomic>
#include <random>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <string>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#pragma comment(linker, "/manifestuac:level='requireAdministrator'")
#pragma comment(linker, "/manifestuac:uiAccess='false'")

struct Preset { const wchar_t* name; int r, g, b; };
static const Preset PRESETS[] = {
    { L"Counter Blox — T",       255,   0,   0 },
    { L"Counter Blox — CT",        0, 150, 255 },
    { L"Blox Strike — T",        255,  80,  80 },
    { L"Blox Strike — CT",       100, 150, 255 },
    { L"Valorant — враг",        255,   0,   0 },
    { L"CS2 — T",                255, 170,  60 },
    { L"CS2 — CT",                 0, 190, 255 },
    { L"Свой цвет (калибровка)",  -1,  -1,  -1 },
};
static const int PRESET_COUNT = sizeof(PRESETS) / sizeof(PRESETS[0]);

static std::atomic<bool>   g_enabled{false};
static std::atomic<bool>   g_picking{false};
static std::atomic<bool>   g_calib_done{false};
static std::atomic<HWND>   g_target_hwnd{nullptr};
static std::atomic<int>    g_tr{255}, g_tg{0}, g_tb{0};
static std::atomic<float>  g_th{0.f}, g_ts{0.f}, g_tv{0.f};
static std::atomic<int>    g_status{0};
static std::atomic<bool>   g_running{true};

static const int   SCAN_SIZE       = 12;
static const int   DELAY_MIN       = 140;
static const int   DELAY_MAX       = 190;
static const int   HOLD_MIN        = 35;
static const int   HOLD_MAX        = 60;
static const int   COOLDOWN_MIN    = 220;
static const int   COOLDOWN_MAX    = 400;
static const int   REQUIRED_FRAMES = 2;
static const float MISS_CHANCE     = 0.08f;
static const int   TOL_HSV         = 22;

inline void rgb_to_hsv(int r, int g, int b, float& h, float& s, float& v) {
    float R = r / 255.f, G = g / 255.f, B = b / 255.f;
    float mx = std::max({ R, G, B });
    float mn = std::min({ R, G, B });
    float d = mx - mn;
    v = mx;
    s = (mx <= 0.0001f) ? 0.f : d / mx;
    if (d < 0.0001f) { h = 0.f; return; }
    if (mx == R) h = 60.f * fmodf((G - B) / d, 6.f);
    else if (mx == G) h = 60.f * ((B - R) / d + 2.f);
    else h = 60.f * ((R - G) / d + 4.f);
    if (h < 0.f) h += 360.f;
}

inline bool match_hsv(int r, int g, int b) {
    float h, s, v;
    rgb_to_hsv(r, g, b, h, s, v);
    float th = g_th.load(), ts = g_ts.load(), tv = g_tv.load();
    float dh = fabsf(h - th);
    if (dh > 180.f) dh = 360.f - dh;
    float ds = fabsf(s - ts) * 100.f;
    float dv = fabsf(v - tv) * 100.f;
    return dh <= (float)TOL_HSV && ds <= (float)TOL_HSV && dv <= (float)TOL_HSV;
}

struct ScreenCap {
    HDC hdc = nullptr, mem = nullptr;
    HBITMAP bmp = nullptr;
    BITMAPINFO bmi{};
    unsigned int* px = nullptr;
    int w = 0, h = 0;

    bool init(int W, int H) {
        w = W; h = H;
        hdc = GetDC(nullptr);
        mem = CreateCompatibleDC(hdc);
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bmp = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp || !bits) return false;
        SelectObject(mem, bmp);
        px = (unsigned int*)bits;
        return true;
    }

    bool grab(int x, int y) {
        if (!hdc || !mem) return false;
        return BitBlt(mem, 0, 0, w, h, hdc, x, y, SRCCOPY) != 0;
    }

    ~ScreenCap() {
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        if (hdc) ReleaseDC(nullptr, hdc);
    }
};

static void calibrate_at(POINT pt) {
    const int sample = 7;
    ScreenCap cap;
    if (!cap.init(sample, sample)) { g_status.store(4); return; }
    if (!cap.grab(pt.x - sample / 2, pt.y - sample / 2)) { g_status.store(4); return; }

    struct Bin { int count = 0; long long r = 0, g = 0, b = 0; };
    std::vector<Bin> hist(36 * 10 * 10);
    for (int i = 0; i < sample * sample; ++i) {
        unsigned int p = cap.px[i];
        int r = p & 0xFF, g = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
        float h, s, v;
        rgb_to_hsv(r, g, b, h, s, v);
        int bh = std::min(35, (int)(h / 10.f));
        int bs = std::min(9, (int)(s * 10.f));
        int bv = std::min(9, (int)(v * 10.f));
        Bin& bin = hist[bh * 100 + bs * 10 + bv];
        bin.count++;
        bin.r += r; bin.g += g; bin.b += b;
    }
    auto best = std::max_element(hist.begin(), hist.end(),
        [](const Bin& a, const Bin& b) { return a.count < b.count; });
    if (best->count == 0) { g_status.store(4); return; }

    int r = (int)(best->r / best->count);
    int g = (int)(best->g / best->count);
    int b = (int)(best->b / best->count);
    float h, s, v;
    rgb_to_hsv(r, g, b, h, s, v);
    g_tr.store(r); g_tg.store(g); g_tb.store(b);
    g_th.store(h); g_ts.store(s); g_tv.store(v);
    g_calib_done.store(true);
    g_status.store(0);
}

static void send_click(int hold_ms) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    SendInput(1, &in, sizeof(INPUT));
    std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
    in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &in, sizeof(INPUT));
}

static bool strafe_blocked() {
    return (GetAsyncKeyState('A') & 0x8000) || (GetAsyncKeyState('D') & 0x8000) ||
           (GetAsyncKeyState('W') & 0x8000) || (GetAsyncKeyState('S') & 0x8000);
}

static void bot_loop() {
    ScreenCap cap;
    cap.init(SCAN_SIZE, SCAN_SIZE);
    std::mt19937 rng((unsigned)std::chrono::steady_clock::now().time_since_epoch().count());
    auto rnd = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng); };
    std::uniform_real_distribution<float> rndf(0.f, 1.f);

    int streak = 0;
    auto last_click = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    bool pending = false;
    auto pending_at = std::chrono::steady_clock::now();

    while (g_running.load()) {
        if (!g_enabled.load() || g_picking.load() || !g_calib_done.load()) {
            streak = 0; pending = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }
        HWND tgt = g_target_hwnd.load();
        if (!tgt || !IsWindow(tgt)) {
            streak = 0; pending = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }
        if (GetForegroundWindow() != tgt) {
            streak = 0; pending = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        if (strafe_blocked()) {
            streak = 0; pending = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
            streak = 0; pending = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }

        RECT rc{};
        GetClientRect(tgt, &rc);
        POINT tl{ rc.left, rc.top };
        ClientToScreen(tgt, &tl);
        int cx = tl.x + (rc.right - rc.left) / 2;
        int cy = tl.y + (rc.bottom - rc.top) / 2;

        auto now = std::chrono::steady_clock::now();

        auto detect = [&]() -> bool {
            if (!cap.grab(cx - SCAN_SIZE / 2, cy - SCAN_SIZE / 2)) return false;
            for (int i = 0; i < SCAN_SIZE * SCAN_SIZE; ++i) {
                unsigned int p = cap.px[i];
                if (match_hsv(p & 0xFF, (p >> 8) & 0xFF, (p >> 16) & 0xFF)) return true;
            }
            return false;
        };

        if (pending) {
            if (now >= pending_at) {
                pending = false;
                if (!g_enabled.load() || g_picking.load()) { streak = 0; continue; }
                if (!IsWindow(tgt) || GetForegroundWindow() != tgt) { streak = 0; continue; }
                if (detect()) {
                    send_click(rnd(HOLD_MIN, HOLD_MAX));
                    last_click = std::chrono::steady_clock::now();
                }
                streak = 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }

        bool on = detect();
        streak = on ? streak + 1 : 0;
        auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_click).count();
        int cooldown = rnd(COOLDOWN_MIN, COOLDOWN_MAX);

        if (streak >= REQUIRED_FRAMES && since >= cooldown) {
            if (rndf(rng) < MISS_CHANCE) {
                last_click = now;
                streak = 0;
                continue;
            }
            pending = true;
            pending_at = now + std::chrono::milliseconds(rnd(DELAY_MIN, DELAY_MAX));
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
}

#define ID_TRAY_SHOW   40001
#define ID_TRAY_TOGGLE 40002
#define ID_TRAY_EXIT   40003
#define WM_TRAY_CB     (WM_APP + 1)

static void tray_add(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY_CB;
    nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"PixelWatch");
    Shell_NotifyIconW(NIM_ADD, &nid);
}

static void tray_remove(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

static void tray_menu(HWND hwnd) {
    POINT pt; GetCursorPos(&pt);
    HMENU h = CreatePopupMenu();
    AppendMenuW(h, MF_STRING, ID_TRAY_SHOW, L"Открыть");
    AppendMenuW(h, MF_STRING, ID_TRAY_TOGGLE, g_enabled.load() ? L"Выключить" : L"Включить");
    AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(h, MF_STRING, ID_TRAY_EXIT, L"Выход");
    SetForegroundWindow(hwnd);
    TrackPopupMenu(h, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(h);
}

static HWND g_main_hwnd = nullptr;
static HWND g_combo_target = nullptr;
static HWND g_combo_preset = nullptr;
static HWND g_btn_toggle = nullptr;
static HWND g_btn_calib = nullptr;
static HWND g_lbl_status = nullptr;
static HWND g_lbl_color = nullptr;

static std::vector<std::pair<HWND, std::wstring>> g_windows;

static BOOL CALLBACK enum_windows_cb(HWND hwnd, LPARAM) {
    if (!IsWindowVisible(hwnd)) return TRUE;
    int n = GetWindowTextLengthW(hwnd);
    if (n == 0) return TRUE;
    wchar_t title[256]{};
    GetWindowTextW(hwnd, title, 256);
    g_windows.push_back({ hwnd, title });
    return TRUE;
}

static void refresh_windows() {
    g_windows.clear();
    EnumWindows(enum_windows_cb, 0);
    SendMessageW(g_combo_target, CB_RESETCONTENT, 0, 0);
    for (auto& w : g_windows) {
        std::wstring line = w.second;
        if (line.size() > 60) line = line.substr(0, 57) + L"...";
        SendMessageW(g_combo_target, CB_ADDSTRING, 0, (LPARAM)line.c_str());
    }
    if (!g_windows.empty()) SendMessageW(g_combo_target, CB_SETCURSEL, 0, 0);
}

static void apply_preset(int idx) {
    if (idx < 0 || idx >= PRESET_COUNT) return;
    const Preset& p = PRESETS[idx];
    if (p.r < 0) {
        g_calib_done.store(false);
        SetWindowTextW(g_lbl_color, L"нажми Калибровать (F9)");
        return;
    }
    float h, s, v;
    rgb_to_hsv(p.r, p.g, p.b, h, s, v);
    g_tr.store(p.r); g_tg.store(p.g); g_tb.store(p.b);
    g_th.store(h); g_ts.store(s); g_tv.store(v);
    g_calib_done.store(true);
    wchar_t buf[128];
    swprintf(buf, 128, L"RGB(%d,%d,%d) HSV(%.0f,%.0f,%.0f)",
        p.r, p.g, p.b, h, s * 100, v * 100);
    SetWindowTextW(g_lbl_color, buf);
}

static void update_status_label() {
    const wchar_t* txt = L"Готов";
    if (g_picking.load()) txt = L"Кликни по врагу в игре... (F9 — отмена)";
    else if (g_status.load() == 4) txt = L"Калибровка не удалась";
    else if (g_enabled.load()) txt = L"Активен";
    SetWindowTextW(g_lbl_status, txt);
    SetWindowTextW(g_btn_toggle, g_enabled.load() ? L"Выключить (F8)" : L"Включить (F8)");
}

static bool prev_f8 = false, prev_f9 = false, prev_f10 = false;
static bool prev_lmb = false;

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_main_hwnd = hwnd;

        CreateWindowW(L"STATIC", L"Окно игры:", WS_VISIBLE | WS_CHILD, 14, 12, 90, 18, hwnd, nullptr, nullptr, nullptr);
        g_combo_target = CreateWindowW(L"COMBOBOX", L"", WS_VISIBLE | WS_CHILD | CBS_DROPDOWNLIST | WS_VSCROLL,
            14, 32, 310, 200, hwnd, (HMENU)100, nullptr, nullptr);
        CreateWindowW(L"BUTTON", L"↻", WS_VISIBLE | WS_CHILD, 330, 32, 32, 24, hwnd, (HMENU)101, nullptr, nullptr);

        CreateWindowW(L"STATIC", L"Пресет (игра / сторона):", WS_VISIBLE | WS_CHILD, 14, 66, 200, 18, hwnd, nullptr, nullptr, nullptr);
        g_combo_preset = CreateWindowW(L"COMBOBOX", L"", WS_VISIBLE | WS_CHILD | CBS_DROPDOWNLIST | WS_VSCROLL,
            14, 86, 348, 220, hwnd, (HMENU)102, nullptr, nullptr);
        for (int i = 0; i < PRESET_COUNT; ++i)
            SendMessageW(g_combo_preset, CB_ADDSTRING, 0, (LPARAM)PRESETS[i].name);
        SendMessageW(g_combo_preset, CB_SETCURSEL, 0, 0);

        g_btn_toggle = CreateWindowW(L"BUTTON", L"Включить (F8)", WS_VISIBLE | WS_CHILD, 14, 122, 165, 30, hwnd, (HMENU)103, nullptr, nullptr);
        g_btn_calib  = CreateWindowW(L"BUTTON", L"Калибровать (F9)", WS_VISIBLE | WS_CHILD, 189, 122, 173, 30, hwnd, (HMENU)104, nullptr, nullptr);

        CreateWindowW(L"STATIC", L"Цвет:", WS_VISIBLE | WS_CHILD, 14, 162, 40, 18, hwnd, nullptr, nullptr, nullptr);
        g_lbl_color = CreateWindowW(L"STATIC", L"", WS_VISIBLE | WS_CHILD, 56, 162, 310, 18, hwnd, nullptr, nullptr, nullptr);

        g_lbl_status = CreateWindowW(L"STATIC", L"Готов", WS_VISIBLE | WS_CHILD, 14, 188, 348, 18, hwnd, nullptr, nullptr, nullptr);

        refresh_windows();
        apply_preset(0);
        SetTimer(hwnd, 1, 30, nullptr);
        break;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == 101) {
            refresh_windows();
        } else if (id == 102 && HIWORD(wp) == CBN_SELCHANGE) {
            int idx = (int)SendMessageW(g_combo_preset, CB_GETCURSEL, 0, 0);
            apply_preset(idx);
        } else if (id == 103) {
            g_enabled.store(!g_enabled.load());
            update_status_label();
        } else if (id == 104) {
            g_picking.store(!g_picking.load());
            g_status.store(0);
            update_status_label();
        } else if (id == 100 && HIWORD(wp) == CBN_SELCHANGE) {
            int sel = (int)SendMessageW(g_combo_target, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)g_windows.size())
                g_target_hwnd.store(g_windows[sel].first);
        }
        break;
    }
    case WM_TIMER: {
        if (wp != 1) break;

        bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (f8 && !prev_f8) g_enabled.store(!g_enabled.load());
        prev_f8 = f8;

        bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        if (f9 && !prev_f9) { g_picking.store(!g_picking.load()); g_status.store(0); }
        prev_f9 = f9;

        bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (f10 && !prev_f10) PostQuitMessage(0);
        prev_f10 = f10;

        bool lmb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (g_picking.load() && lmb && !prev_lmb) {
            POINT pt; GetCursorPos(&pt);
            calibrate_at(pt);
            g_picking.store(false);
        }
        prev_lmb = lmb;

        update_status_label();
        break;
    }
    case WM_TRAY_CB: {
        if (lp == WM_RBUTTONUP) tray_menu(hwnd);
        else if (lp == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd, SW_SHOW);
            SetForegroundWindow(hwnd);
        }
        break;
    }
    case WM_CLOSE: {
        static bool tray_mode = false;
        if (!tray_mode) {
            tray_mode = true;
            tray_add(hwnd);
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DESTROY: {
        tray_remove(hwnd);
        g_running.store(false);
        PostQuitMessage(0);
        break;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int show) {
    SetProcessDPIAware();
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"PixelWatchClass";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName, L"PixelWatch",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 400, 250, nullptr, nullptr, hInst, nullptr);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    std::thread(bot_loop).detach();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_running.store(false);
    return 0;
}
