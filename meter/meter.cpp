// Standalone read-only meter for the custom Defender Sixaxis interface.
// cl /EHsc /W4 /std:c++17 /DUNICODE /D_UNICODE /MT /O2 meter.cpp user32.lib gdi32.lib hid.lib setupapi.lib /Fe:DefenderMeter.exe /link /subsystem:windows
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "defender.hpp"
#include <algorithm>
#include <deque>
#include <string>

namespace {
constexpr int width = 610, height = 636, resetId = 100, nextId = 101;
constexpr COLORREF paper = RGB(245,248,251), ink = RGB(24,41,62),
    secondary = RGB(72,94,118), line = RGB(216,226,236), white = RGB(255,255,255),
    accent = RGB(0,115,94), blue = RGB(38,93,168), amber = RGB(154,80,10);
constexpr const wchar_t* names[] = { L"Right",L"Left",L"Up",L"Down",
    L"Triangle",L"Circle",L"Cross (X)",L"Square",L"L1",L"R1",L"L2",L"R2" };
constexpr int order[] = {7,6,5,4,8,9,10,11,2,3,1,0};
constexpr int sizes[] = {14,15,16,25};
HFONT fonts[4]{};
UINT dpi = 96;
HWND resetButton = nullptr, nextButton = nullptr;

// Silence alone is normal. Distinguish a stalled receiver from a link that
// keeps delivering reports but repeatedly encounters USB errors.
struct UsbHealth {
    bool sampled = false, tracking = false, warning = false;
    bool unstable = false;
    uint16_t completed = 0;
    uint8_t errors = 0;
    ULONGLONG first = 0, last = 0;
    struct Transfers {
        ULONGLONG at;
        unsigned good, bad;
    };
    std::deque<Transfers> recent;
    ULONGLONG sampledAt = 0;
    unsigned good = 0, bad = 0;

    bool alert() const { return warning || unstable; }

    void observe(const rf::State& state, ULONGLONG now) {
        // Rolling two-second window. Count completed and failed USB reads,
        // not quiet timeouts or repeated meter polls of the same report.
        while (!recent.empty() && now - recent.front().at > 2000) {
            good -= recent.front().good;
            bad -= recent.front().bad;
            recent.pop_front();
        }
        if (sampled && now - sampledAt <= 2000) {
            unsigned ok = static_cast<uint16_t>(state.completed - completed);
            unsigned failed = static_cast<uint8_t>(state.errors - errors);
            if (ok || failed) {
                recent.push_back({now, ok, failed});
                good += ok;
                bad += failed;
            }
        }
        sampledAt = now;
        unstable = good > 0 && bad >= 6 && bad * 20 > good + bad;

        // Both counters wrap. The first sample (including historical errors)
        // is just a baseline. Allow for the driver's capped retry backoff.
        if (tracking && now - last > 1700) tracking = false;
        if (!sampled || state.completed != completed) {
            sampled = true;
            tracking = false;
        } else if (state.errors != errors) {
            if (!tracking) {
                tracking = true;
                first = now;
            }
            last = now;
        }
        // Preserve a driver-confirmed stall even if USB retries go silent.
        warning = state.stalled || (tracking && last - first >= 2000);
        completed = state.completed;
        errors = state.errors;
    }
};

// Offline checks, before creating the reader or a window. Return zero on
// success and a distinct status for each failure.
int selftest() {
    uint8_t packet[50]{};
    packet[2] = 0x3f;
    packet[33] = 0x34;
    packet[34] = 0x12;
    packet[38] = 250;
    rf::State s{};
    if (!rf::decode(packet, sizeof(packet), s) || s.completed != 0x1234 || s.errors != 250) return 1;
    UsbHealth usb;
    usb.observe(s, 0);
    usb.observe(s, 60000);
    if (usb.alert() || usb.tracking) return 2; // Idle with old errors
    ++s.errors;
    usb.observe(s, 61000);
    usb.observe(s, 65000);
    if (usb.alert() || usb.tracking) return 3; // Isolated failure
    s.completed = 65535;
    usb.observe(s, 66000);
    for (int i = 0; i < 5; ++i) {
        ++s.errors; // Includes 255 -> 0
        usb.observe(s, 67000 + 500 * i);
        if (usb.warning != (i == 4)) return 4;
    }
    ++s.completed; // Wrap is progress, even with another error
    ++s.errors;
    usb.observe(s, 69015);
    if (usb.warning || usb.tracking) return 5;
    for (int i = 0; i < 6; ++i) {
        ++s.errors;
        ++s.completed;
        usb.observe(s, 70000 + 500 * i);
        if (usb.warning) return 6;
    }
    usb = {};
    usb.observe(s, 80000);
    if (usb.alert() || usb.tracking) return 7; // New pad
    s.completed = 65530;
    s.errors = 253;
    usb = {};
    usb.observe(s, 0);
    for (int i = 1; i <= 6; ++i) {
        s.completed = static_cast<uint16_t>(s.completed + 4);
        ++s.errors;
        usb.observe(s, 125 * i); // Both counters wrap with ongoing input
        if (usb.warning || usb.unstable != (i == 6)) return 8;
    }
    for (int i = 1; i <= 125; ++i) {
        ++s.completed; // Stable input resumes
        usb.observe(s, 750 + 16 * i);
    }
    if (usb.alert()) return 9;
    usb = {};
    usb.observe(s, 0);
    s.completed = static_cast<uint16_t>(s.completed + 114);
    s.errors = static_cast<uint8_t>(s.errors + 6);
    usb.observe(s, 1800);
    if (usb.alert()) return 10; // Exactly 5% is below the warning threshold
    ++s.errors;
    usb.observe(s, 1850);
    if (!usb.unstable) return 11;
    usb = {};
    usb.observe(s, 1900);
    if (usb.alert()) return 12; // Do not inherit the previous pad's errors
    for (int i = 1; i <= 12; ++i) {
        ++s.errors;
        usb.observe(s, 1900 + 200 * i);
        if (usb.unstable || usb.warning != (i >= 11)) return 13;
    }
    usb.observe(s, 10000);
    if (usb.alert()) return 14;
    for (int history : {0, 0x20, 0x40, 0x80, 0xe1}) {
        usb = {};
        packet[36] = static_cast<uint8_t>(history | 0x10);
        if (!rf::decode(packet, sizeof(packet), s)) return 15;
        usb.observe(s, 0);
        if (!usb.warning) return 16; // Already stalled when the meter opens
        usb.observe(s, 60000);
        if (!usb.warning) return 17; // No new errors or completions
        packet[36] = static_cast<uint8_t>(history);
        if (!rf::decode(packet, sizeof(packet), s)) return 18;
        usb.observe(s, 60015);
        if (usb.alert()) return 19; // Ignore historical port result alone
        ++s.completed;
        usb.observe(s, 60030);
        if (usb.alert()) return 20;
    }
    return 0;
}

struct View {
    bool found = false, valid = false;
    UsbHealth usb;
    std::wstring product;
    unsigned down = 0, value[12]{}, levels[12]{}, sticks[4]{};

    bool update(rf::Reader& reader) {
        bool dirty = found != reader.connected() || valid != reader.valid() ||
                     product != reader.product();
        const bool wasWarning = usb.warning, wasUnstable = usb.unstable;
        if (dirty || (!reader.valid() && usb.sampled)) usb = {};
        if (reader.valid()) usb.observe(reader.state(), GetTickCount64());
        dirty |= usb.warning != wasWarning || usb.unstable != wasUnstable;
        if (dirty) {
            found = reader.connected();
            valid = reader.valid();
            product = reader.product();
        }
        unsigned next = valid ? reader.state().down : 0;
        dirty |= next != down;
        down = next;
        for (int i=0; i<12; ++i) {
            unsigned v = valid ? reader.state().pressure[i] : 0;
            unsigned n = valid ? reader.levels(i) : 0;
            dirty |= value[i] != v || levels[i] != n;
            value[i] = v;
            levels[i] = n;
        }
        for (int i = 0; i < 4; ++i) {
            unsigned v = valid ? reader.state().sticks[i] : 128;
            dirty |= sticks[i] != v;
            sticks[i] = v;
        }
        return dirty;
    }
} view;

int px(int n) { return MulDiv(n, dpi, 96); }
RECT box(int x, int y, int w, int h) {
    return {px(x), px(y), px(x+w), px(y+h)};
}
void fill(HDC dc, RECT r, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
void roundBox(HDC dc, RECT r, COLORREF bg, COLORREF edge, int d) {
    auto oldPen = SelectObject(dc, GetStockObject(DC_PEN));
    auto oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCPenColor(dc, edge);
    SetDCBrushColor(dc, bg);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, px(d), px(d));
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
}
void label(HDC dc, RECT r, const std::wstring& text, int font, COLORREF color,
           UINT align = DT_LEFT) {
    auto oldFont = SelectObject(dc, fonts[font]);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), -1, &r, align | DT_VCENTER | DT_SINGLELINE |
              DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, oldFont);
}
void paint(HDC dc, RECT bounds) {
    fill(dc, bounds, paper);
    label(dc, box(24,14,560,35), L"Defender pressure meter", 3, ink);
    std::wstring connection =
        !view.found ? L"Waiting for the Defender pressure driver" :
        !view.valid ? L"Receiver found. Waiting for a pressure report." :
        view.product;
    COLORREF dot = view.valid && !view.usb.alert() ? accent : amber;
    roundBox(dc, box(26,59,9,9), dot, dot, 9);
    label(dc, box(44,50,540,26), connection, 1, secondary);
    label(dc, box(25,82,565,25), view.usb.warning ?
        L"USB read errors. Plug directly into the PC or try another port." :
        view.usb.unstable ? L"Unstable USB connection. Try a port directly on the PC." :
        view.found ?
        L"Slowly press Square from light to firm. Release and repeat with Cross (X)." :
        L"Connect the USB receiver and switch the Defender to analog DirectInput.",
        view.usb.alert() ? 2 : 1, view.usb.alert() ? amber : ink);

    roundBox(dc, box(22,119,566,400), white, line, 16);
    label(dc, box(39,122,102,30), L"Button", 0, secondary);
    label(dc, box(136,122,62,30), L"Held", 0, secondary, DT_CENTER);
    label(dc, box(215,122,252,30), L"Pressure   /   0\u2013255", 0, secondary);
    label(dc, box(475,122,92,30), L"Levels", 0, secondary, DT_RIGHT);
    fill(dc, box(23,154,564,1), line);
    for (int k=0; k<12; ++k) {
        int i = order[k], y = 156 + k*29 + (k/4)*6;
        if (k==4 || k==8) fill(dc, box(39,y-4,530,1), line);
        bool held = (view.down & (1u << i)) != 0;
        unsigned raw = view.value[i], n = view.levels[i];
        COLORREF color = k < 4 ? accent : blue;
        label(dc, box(39,y,100,29), names[i], 2, ink);
        label(dc, box(136,y,62,29), held ? L"Yes" : L"\u2014", 1,
              held ? color : secondary, DT_CENTER);
        RECT bar = box(215,y+11,203,8);
        fill(dc, bar, RGB(229,236,243));
        if (raw) {
            bar.right = bar.left + std::max(1, MulDiv(int(bar.right - bar.left), int(raw), 255));
            fill(dc, bar, color);
        }
        label(dc, box(424,y,44,29), view.valid ? std::to_wstring(raw) : L"\u2014",
              2, raw ? color : secondary, DT_RIGHT);
        label(dc, box(475,y,92,29), view.valid ? std::to_wstring(n) : L"\u2014",
              2, n >= 3 ? color : secondary, DT_RIGHT);
    }
    int best = 7;
    for (int i : {6,5,4}) if (view.levels[i] > view.levels[best]) best = i;
    std::wstring result;
    unsigned count = view.levels[best];
    if (view.usb.warning) {
        result = L"Input stalled. Readings may be out of date.";
    } else if (view.usb.unstable) {
        result = L"Input continues, but some USB reads failed.";
    } else if (count >= 3) {
        result = std::wstring(names[best]) + L" sent " + std::to_wstring(count) +
                 L" distinct pressure levels.";
    } else if (count) {
        result = L"Try a slower squeeze on the same face button.";
    } else {
        result = L"Waiting for variable face button pressure.";
    }
    label(dc, box(25,532,421,27), result, 2, view.usb.alert() ? amber : count >= 3 ? accent : ink);
    label(dc, box(25,562,421,23), L"Each distinct nonzero value counts as one level.", 0, secondary);
    std::wstring axes = L"Move either stick to check that this pad is sending input.";
    if (view.valid) {
        axes = L"Left stick   " + std::to_wstring(view.sticks[0]) + L", " + std::to_wstring(view.sticks[1])
            + L"        Right stick   " + std::to_wstring(view.sticks[2]) + L", " + std::to_wstring(view.sticks[3]);
    }
    label(dc, box(25,591,420,24), axes, 0, secondary);
}

void layout(HWND w, UINT scale, int x, int y) {
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (GetMonitorInfoW(MonitorFromPoint({x,y}, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto& r = monitor.rcWork;
        UINT fit = UINT(std::min((r.bottom-r.top)*96/(height+68),
                                 (r.right-r.left)*96/(width+32)));
        scale = std::max(72u, std::min(fit, scale));
    }
    dpi = scale;
    for (int i=0; i<4; ++i) {
        if (fonts[i]) DeleteObject(fonts[i]);
        fonts[i] = CreateFontW(-px(sizes[i]),0,0,0,i<2?FW_NORMAL:FW_SEMIBOLD,
            FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    }
    RECT frame = box(0,0,width,height);
    AdjustWindowRectExForDpi(&frame, DWORD(GetWindowLongPtrW(w,GWL_STYLE)), FALSE, 0, GetDpiForWindow(w));
    if (monitor.rcWork.right > monitor.rcWork.left) {
        const auto& r = monitor.rcWork;
        x = std::max(r.left, std::min(LONG(x), r.right-frame.right+frame.left));
        y = std::max(r.top, std::min(LONG(y), r.bottom-frame.bottom+frame.top));
    }
    SetWindowPos(w,nullptr,x,y,frame.right-frame.left,frame.bottom-frame.top,
                 SWP_NOZORDER|SWP_NOACTIVATE);
    MoveWindow(resetButton,px(452),px(534),px(135),px(36),TRUE);
    MoveWindow(nextButton,px(452),px(579),px(135),px(36),TRUE);
    InvalidateRect(w,nullptr,FALSE);
}
LRESULT CALLBACK windowProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    auto* reader = reinterpret_cast<rf::Reader*>(GetWindowLongPtrW(w,GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE: {
        SetWindowLongPtrW(w,GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        resetButton = CreateWindowW(L"BUTTON",L"Reset levels",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_OWNERDRAW,
            0,0,1,1,w,reinterpret_cast<HMENU>(INT_PTR(resetId)),GetModuleHandleW(nullptr),nullptr);
        nextButton = CreateWindowW(L"BUTTON",L"Next pad",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_OWNERDRAW,
            0,0,1,1,w,reinterpret_cast<HMENU>(INT_PTR(nextId)),GetModuleHandleW(nullptr),nullptr);
        RECT r{};
        GetWindowRect(w,&r);
        layout(w,GetDpiForWindow(w),r.left,r.top);
        if (!SetTimer(w,1,15,nullptr)) return -1;
        return 0;
    }
    case WM_DPICHANGED: {
        const auto& r = *reinterpret_cast<RECT*>(lp);
        layout(w,HIWORD(wp),r.left,r.top);
        return 0;
    }
    case WM_TIMER:
        reader->poll();
        if (view.update(*reader)) InvalidateRect(w,nullptr,FALSE);
        return 0;
    case WM_COMMAND:
        if ((LOWORD(wp)==resetId || LOWORD(wp)==nextId) && HIWORD(wp)==BN_CLICKED) {
            if (LOWORD(wp)==nextId) {
                view.usb = {};
                reader->nextPad();
            }
            else reader->resetStats();
            view.update(*reader);
            InvalidateRect(w,nullptr,FALSE);
            return 0;
        }
        break;
    case WM_DRAWITEM:
        if (wp==resetId || wp==nextId) {
            const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            RECT r = item.rcItem;
            fill(item.hDC,r,paper);
            roundBox(item.hDC,r,(item.itemState & ODS_SELECTED)?RGB(217,235,251):white,blue,10);
            label(item.hDC,r,wp==resetId ? L"Reset levels" : L"Next pad",1,blue,DT_CENTER);
            if (item.itemState & ODS_FOCUS) {
                InflateRect(&r,-px(4),-px(4));
                DrawFocusRect(item.hDC,&r);
            }
            return TRUE;
        }
        break;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT p{};
        HDC dc = BeginPaint(w,&p);
        RECT r{};
        GetClientRect(w,&r);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc,r.right,r.bottom);
        if (mem && bmp) {
            auto old = SelectObject(mem,bmp);
            paint(mem,r);
            BitBlt(dc,0,0,r.right,r.bottom,mem,0,0,SRCCOPY);
            SelectObject(mem,old);
        } else {
            paint(dc,r);
        }
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        EndPaint(w,&p);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(w,1);
        for (auto font : fonts) if (font) DeleteObject(font);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int show) {
    if (args && !std::wcscmp(args, L"--selftest")) return selftest();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    rf::Reader reader;
    WNDCLASSW wc{};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr,IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr,IDI_APPLICATION);
    wc.lpszClassName = L"DefenderPressureReadout";
    if (!RegisterClassW(&wc)) return 1;
    HWND w = CreateWindowW(wc.lpszClassName,L"Defender Pressure Meter",
        WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN,
        CW_USEDEFAULT,CW_USEDEFAULT,width,height,nullptr,nullptr,instance,&reader);
    if (!w) return 1;
    ShowWindow(w,show);
    MSG msg{};
    while (GetMessageW(&msg,nullptr,0,0)>0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            DestroyWindow(w);
            continue;
        }
        if (!IsDialogMessageW(w,&msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}
