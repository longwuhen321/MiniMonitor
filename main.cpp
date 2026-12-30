#include "renderer.h"
#include <commctrl.h>
#include <gdiplus.h>
#include <windowsx.h>
#include <cmath>

namespace {
constexpr wchar_t windowClass[] = L"MiniMonitor.Widget";
enum { AlwaysOnTop = 10, Snap, LightTheme, DarkTheme, AutoHide, SnapSettings, Opacity = 100 };
constexpr UINT_PTR hideTimer = 1;
constexpr int distanceDialog = 101, distanceEdit = 1001;
constexpr int levels[] = {100, 95, 85, 75};

HWND window, tooltip;
Worker worker{};
Stats stats;
Layout layout{false, 2};
float scale = 1;
Button hover = None, pressed = None;
bool topmost = true, snap = true;
bool autoHide = true, tracking = false, menuOpen = false;
int customDistance = 0;
RECT expandedBounds{};
int opacity = 95;
POINT dragOffset{};

struct Surface {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ original = nullptr;
    BYTE* pixels = nullptr;
    SIZE size{};

    void clear() {
        if (dc) {
            SelectObject(dc, original);
            DeleteObject(bitmap);
            DeleteDC(dc);
            dc = nullptr;
        }
    }
    bool resize(int width, int height) {
        if (dc && size.cx == width && size.cy == height) return true;
        clear();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
        if (!bitmap) { clear(); return false; }
        original = SelectObject(dc, bitmap);
        size = {width, height};
        return true;
    }
} surface;

RECT workArea(HMONITOR monitor) {
    MONITORINFO m{};
    m.cbSize = sizeof(m);
    GetMonitorInfoW(monitor, &m);
    return m.rcWork;
}

void redraw(bool first = false, const RECT* restore = nullptr) {
    RECT old{};
    if (restore) old = *restore;
    else GetWindowRect(window, &old);
    RECT area = workArea(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
    scale = std::min(GetDpiForWindow(window) / 96.f, (area.bottom - area.top - 12.f) / layout.height());
    int w = std::lround(layout.width() * scale), h = std::lround(layout.height() * scale);
    if (!surface.resize(w, h)) return;
    render(surface.pixels, w, h, scale, layout, stats, hover);
    // 展开时保留离桌面最近的一侧，防止窗口跨出工作区。
    POINT pos{old.left, old.top};
    if (layout.ball) {
        // 贴边方向固定，另一方向居中。角落收起时仍贴齐两条边。
        auto axis = [](LONG lo, LONG hi, LONG a, LONG b, LONG size) {
            if (lo == a) return a;
            if (hi == b) return b - size;
            return lo + (hi - lo - size) / 2;
        };
        pos.x = axis(old.left, old.right, area.left, area.right, w);
        pos.y = axis(old.top, old.bottom, area.top, area.bottom, h);
    } else if (first) {
        LONG inset = std::lround(18 * scale);
        pos = {area.right - w - inset, area.top + inset};
    } else {
        if (old.left + old.right >= area.left + area.right) pos.x = old.right - w;
        if (old.top + old.bottom >= area.top + area.bottom) pos.y = old.bottom - h;
    }
    pos.x = std::clamp(pos.x, area.left, std::max(area.left, area.right - w));
    pos.y = std::clamp(pos.y, area.top, std::max(area.top, area.bottom - h));
    BLENDFUNCTION blend{AC_SRC_OVER, 0, BYTE((opacity * 255 + 50) / 100), AC_SRC_ALPHA};
    POINT origin{};
    UpdateLayeredWindow(window, nullptr, &pos, &surface.size, surface.dc, &origin, 0, &blend, ULW_ALPHA);
}

void watchPointer() {
    KillTimer(window, hideTimer);
    TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, window, 0};
    tracking = TrackMouseEvent(&event) != FALSE;
}

void expandPanel() {
    if (!layout.ball) return;
    layout.ball = false;
    redraw(false, &expandedBounds);
}

void collapseIfDocked() {
    if (!autoHide || layout.ball || tracking || menuOpen || GetCapture() == window) return;
    RECT r{};
    GetWindowRect(window, &r);
    RECT area = workArea(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
    if (r.left != area.left && r.right != area.right && r.top != area.top && r.bottom != area.bottom)
        return;
    expandedBounds = r;
    hover = None;
    SendMessageW(tooltip, TTM_POP, 0, 0);
    layout.ball = true;
    redraw();
}

LONG snapDistance() { return customDistance ? customDistance : std::lround(24 * scale); }

LONG alignAxis(LONG pos, LONG low, LONG high) {
    high = std::max(low, high);
    pos = std::clamp(pos, low, high);
    LONG edge = pos - low <= high - pos ? low : high;
    return snap && std::abs(pos - edge) <= snapDistance() ? edge : pos;
}

void positionPanel(HMONITOR monitor, LONG x, LONG y) {
    const RECT area = workArea(monitor);
    auto place = [&] {
        LONG left = alignAxis(x, area.left, area.right - surface.size.cx);
        LONG top = alignAxis(y, area.top, area.bottom - surface.size.cy);
        RECT current{};
        GetWindowRect(window, &current);
        if (current.left != left || current.top != top)
            SetWindowPos(window, nullptr, left, top, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
    };
    float previousScale = scale;
    place();
    // 跨屏移动可能触发 WM_DPICHANGED，按新窗口尺寸重新对齐。
    if (scale != previousScale) place();
}

void drag(POINT point) {
    if (point.x == dragOffset.x && point.y == dragOffset.y) return;
    ClientToScreen(window, &point);
    positionPanel(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST),
                  point.x - dragOffset.x, point.y - dragOffset.y);
}

int readDistance(HWND dialog) {
    wchar_t text[5]{};
    int length = GetDlgItemTextW(dialog, distanceEdit, text, 5);
    if (!length || length > 3) return 0;
    int value = 0;
    for (int i = 0; i < length; ++i) {
        if (text[i] < L'0' || text[i] > L'9') return 0;
        value = value * 10 + text[i] - L'0';
    }
    return value >= 1 && value <= 100 ? value : 0;
}

INT_PTR CALLBACK distanceProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM) {
    if (msg == WM_INITDIALOG) {
        SetDlgItemInt(dialog, distanceEdit, snapDistance(), FALSE);
        SendDlgItemMessageW(dialog, distanceEdit, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    switch (LOWORD(wParam)) {
        case distanceEdit:
            if (HIWORD(wParam) == EN_CHANGE)
                EnableWindow(GetDlgItem(dialog, IDOK), readDistance(dialog) != 0);
            return TRUE;
        case IDOK:
            if (int value = readDistance(dialog)) EndDialog(dialog, value);
            return TRUE;
        case IDCANCEL:
            EndDialog(dialog, 0);
            return TRUE;
    }
    return FALSE;
}

void alignCurrentPanel() {
    if (!snap || layout.ball) return;
    RECT current{};
    GetWindowRect(window, &current);
    positionPanel(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), current.left, current.top);
}

void command(int action) {
    switch (action) {
        case Mode:
            layout.detail = !layout.detail;
            hover = None;
            redraw();
            break;
        case Close:
            DestroyWindow(window);
            break;
        case AlwaysOnTop:
            topmost = !topmost;
            SetWindowPos(window, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            break;
        case Snap:
            snap = !snap;
            alignCurrentPanel();
            watchPointer();
            break;
        case SnapSettings: {
            INT_PTR result = DialogBoxW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(distanceDialog), window, distanceProc);
            if (result > 0) {
                customDistance = int(result);
                alignCurrentPanel();
            }
            break;
        }
        case AutoHide:
            autoHide = !autoHide;
            if (!autoHide) expandPanel();
            else alignCurrentPanel();
            watchPointer();
            break;
        case LightTheme:
        case DarkTheme:
            layout.dark = (action == DarkTheme);
            redraw();
            break;
        default:
            for (auto value : levels) if (action == Opacity + value) {
                opacity = value;
                redraw();
            }
    }
}

HMENU createMenu() {
    HMENU menu = CreatePopupMenu(), alpha = CreatePopupMenu(), themes = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, Mode, layout.detail ? L"切换到精简模式\t双击" : L"切换到详细模式\t双击");
    AppendMenuW(themes, MF_STRING, LightTheme, L"明亮");
    AppendMenuW(themes, MF_STRING, DarkTheme, L"暗黑");
    CheckMenuRadioItem(themes, LightTheme, DarkTheme, layout.dark ? DarkTheme : LightTheme, MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, UINT_PTR(themes), L"显示风格");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, topmost ? MF_CHECKED : MF_UNCHECKED, AlwaysOnTop, L"窗口置顶");
    AppendMenuW(menu, autoHide ? MF_CHECKED : MF_UNCHECKED, AutoHide, L"靠边自动隐藏");
    auto snapText = L"靠边吸附\t" + std::to_wstring(snapDistance()) + L" 像素内";
    HMENU docking = CreatePopupMenu();
    AppendMenuW(docking, snap ? MF_CHECKED : MF_UNCHECKED, Snap, L"启用吸附");
    AppendMenuW(docking, MF_STRING, SnapSettings, L"设置距离…");
    AppendMenuW(menu, MF_POPUP, UINT_PTR(docking), snapText.c_str());
    for (auto v : levels)
        AppendMenuW(alpha, v == opacity ? MF_CHECKED : MF_UNCHECKED, Opacity + v, (std::to_wstring(v) + L"%").c_str());
    AppendMenuW(menu, MF_POPUP, UINT_PTR(alpha), L"不透明度");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, Close, L"退出 MiniMonitor");
    return menu;
}

void menuAt(POINT point) {
    menuOpen = true;
    KillTimer(window, hideTimer);
    expandPanel();
    SendMessageW(tooltip, TTM_POP, 0, 0);
    HMENU menu = createMenu();
    SetForegroundWindow(window);
    int action = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_RIGHTALIGN,
                                point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (action) command(action);
    menuOpen = false;
    if (IsWindow(window)) watchPointer();
}

void createTooltip() {
    tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), nullptr);
    TOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tool.hwnd = window;
    tool.uId = UINT_PTR(window);
    tool.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tooltip, TTM_ADDTOOLW, 0, LPARAM(&tool));
    SendMessageW(tooltip, TTM_SETMAXTIPWIDTH, 0, 420);
    SendMessageW(tooltip, TTM_SETDELAYTIME, TTDT_INITIAL, 650);
}

LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    auto hit = [&] { return layout.hit(int(pt.x / scale), int(pt.y / scale)); };
    switch (msg) {
        case NewStats: {
            AcquireSRWLockShared(&worker.lock);
            stats = worker.latest;
            ReleaseSRWLockShared(&worker.lock);
            if (!stats.disks.empty()) layout.disks = int(stats.disks.size());
            redraw();
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (layout.ball) {
                expandPanel();
                watchPointer();
                return 0;
            }
            if (!tracking) watchPointer();
            if (GetCapture() == hwnd && pressed == None) { drag(pt); return 0; }
            Button next = hit();
            if (next != hover) {
                hover = next;
                SendMessageW(tooltip, TTM_POP, 0, 0);
                redraw();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking = false;
            if (hover != None) { hover = None; redraw(); }
            if (autoHide && !layout.ball && !menuOpen && GetCapture() != hwnd)
                SetTimer(hwnd, hideTimer, 400, nullptr);
            return 0;
        case WM_TIMER:
            if (wParam != hideTimer) break;
            KillTimer(hwnd, hideTimer);
            collapseIfDocked();
            return 0;
        case WM_CAPTURECHANGED:
            if (!menuOpen && !layout.ball) watchPointer();
            return 0;
        case WM_LBUTTONDOWN:
            if (layout.ball) { expandPanel(); watchPointer(); return 0; }
            KillTimer(hwnd, hideTimer);
            pressed = hit();
            dragOffset = pt;
            SetCapture(hwnd);
            return 0;
        case WM_LBUTTONUP:
            if (GetCapture() == hwnd) {
                auto b = pressed;
                if (b == None) drag(pt);
                ReleaseCapture();
                pressed = None;
                if (b == None || b != hit()) return 0;
                if (b == Menu) {
                    ClientToScreen(hwnd, &pt);
                    menuAt(pt);
                } else command(b);
            }
            return 0;
        case WM_LBUTTONDBLCLK:
            if (hit() == None) command(Mode);
            return 0;
        case WM_CONTEXTMENU:
            if (pt.x == -1 && pt.y == -1) {
                pt = {surface.size.cx - 10, 32};
                ClientToScreen(hwnd, &pt);
            }
            menuAt(pt);
            return 0;
        case WM_NOTIFY:
            if (reinterpret_cast<NMHDR*>(lParam)->code == TTN_GETDISPINFOW) {
                static std::wstring tip;
                DWORD last = GetMessagePos();
                POINT p{GET_X_LPARAM(last), GET_Y_LPARAM(last)};
                ScreenToClient(hwnd, &p);
                tip = hint(layout, stats, int(p.x / scale), int(p.y / scale));
                reinterpret_cast<NMTTDISPINFOW*>(lParam)->lpszText = tip.data();
            }
            return 0;
        case WM_COMMAND:
            command(LOWORD(wParam));
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_SPACE && !(lParam & (1L << 30))) command(Mode);
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED:
            if (window) {
                if (layout.ball) expandPanel();
                else redraw();
                watchPointer();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (HWND existing = FindWindowW(windowClass, nullptr)) {
        SetForegroundWindow(existing);
        return 0;
    }
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 1;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = procedure;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = windowClass;
    if (!RegisterClassW(&wc)) return 1;
    window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, windowClass,
                             L"MiniMonitor", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    createTooltip();
    redraw(true);
    ShowWindow(window, show == SW_HIDE ? SW_HIDE : SW_SHOWNOACTIVATE);
    watchPointer();
    worker.window = window;
    worker.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE thread = worker.stop ? CreateThread(nullptr, 0, monitorThread, &worker, 0, nullptr) : nullptr;
    if (!thread) return 1;
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    SetEvent(worker.stop);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    CloseHandle(worker.stop);
    surface.clear();
    Gdiplus::GdiplusShutdown(token);
    return 0;
}
