#include "renderer.h"
#include <gdiplus.h>
#include <cmath>

using namespace Gdiplus;
using std::wstring;

namespace {
struct Palette {
    Color background, edge, divider;
    Color primary, normal, muted;
    Color mint, blue, violet;
    Color track, amber, coral, closeHover;
};

const Palette lightPalette{
    {247, 249, 252}, {184, 198, 213}, {216, 224, 233},
    {24, 36, 54},    {48, 65, 86},    {82, 101, 124},
    {8, 122, 102},   {46, 103, 177},  {113, 85, 166},
    {218, 227, 237}, {163, 92, 7},    {183, 54, 58}, {249, 216, 219}
};

const Palette darkPalette{
    {25, 30, 40},    {61, 70, 83},    {47, 55, 69},
    {237, 242, 249}, {202, 212, 225}, {153, 168, 190},
    {104, 214, 186}, {137, 182, 245}, {183, 168, 236},
    {52, 62, 78},    {238, 190, 117}, {246, 139, 132}, {146, 66, 72}
};

wstring number(double value, const wchar_t* format = L"%.1f") {
    if (value < 0) return L"—";
    wchar_t buffer[40];
    swprintf(buffer, 40, format, value);
    return buffer;
}

wstring percent(double v) {
    return v < 0 ? L"—" : number(v, L"%.0f%%");
}

wstring speed(double bytes) {
    if (bytes < 0) return L"—";
    const wchar_t* units[] = {L" B/s", L" KB/s", L" MB/s", L" GB/s"};
    int unit = 0;
    while (bytes >= 999.5 && unit < 3) { bytes /= 1000; ++unit; }
    return number(bytes, bytes >= 100 || !unit ? L"%.0f" : L"%.1f") + units[unit];
}

wstring capacity(double used, double total) {
    return used >= 0 && total > 0 ? number(used) + L" / " + number(total) + L" GB" : L"—";
}

wstring diskLabel(const Disk& disk, bool detail) {
    auto label = L"磁盘 " + std::to_wstring(disk.number);
    if (disk.volumes.empty()) return label;
    if (detail) return label + L"   " + disk.volumes;
    wstring volumes = disk.volumes;
    if (volumes.size() > 2) {
        volumes.erase(std::remove(volumes.begin(), volumes.end(), L':'), volumes.end());
        std::replace(volumes.begin(), volumes.end(), L' ', L'/');
    }
    return volumes;
}

enum Symbol { Cpu, Gpu, Vram, Ram, Drive, Net };

void rounded(GraphicsPath& path, float x, float y, float w, float h, float radius) {
    float d = radius * 2;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
}

struct Painter {
    Graphics& g;
    const Layout& layout;
    const Stats& stats;
    float w;
    const Palette& colors;
    Font label{L"Microsoft YaHei UI", 13, FontStyleRegular, UnitPixel};
    Font small{L"Microsoft YaHei UI", 12, FontStyleRegular, UnitPixel};
    Font latin{L"Segoe UI Semibold", 13, FontStyleRegular, UnitPixel};
    Font headline{L"Segoe UI Semibold", 15, FontStyleRegular, UnitPixel};
    Font value{L"Segoe UI Semibold", 20, FontStyleRegular, UnitPixel};

    Color loadColor(double load, Color base) const {
        return load >= 93 ? colors.coral : (load >= 80 ? colors.amber : base);
    }

    void text(const wstring& s, const Font& font, Color color, float x, float y,
              float width, bool right = false) {
        SolidBrush brush(color);
        StringFormat fmt(StringFormat::GenericTypographic());
        fmt.SetLineAlignment(StringAlignmentCenter);
        fmt.SetAlignment(right ? StringAlignmentFar : StringAlignmentNear);
        fmt.SetFormatFlags(StringFormatFlagsNoWrap);
        fmt.SetTrimming(StringTrimmingEllipsisCharacter);
        g.DrawString(s.c_str(), -1, &font, RectF(x, y - 14, width, 28), &fmt, &brush);
    }

    void line(float x, float y, float xx, float yy, Color c, float weight = 1.4f) {
        Pen p(c, weight);
        p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawLine(&p, x, y, xx, yy);
    }

    void rule(float y) { line(17, y, w - 17, y, colors.divider, 1); }

    void icon(Symbol type, float y, Color c) {
        auto state = g.Save();
        g.TranslateTransform(17, y - 8);
        Pen p(c, 1.35f);
        p.SetLineJoin(LineJoinRound);
        p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        auto box = [&](float x, float t, float width, float h, float radius) {
            GraphicsPath path;
            rounded(path, x, t, width, h, radius);
            g.DrawPath(&p, &path);
        };
        if (type == Cpu) {
            box(3, 3, 10, 10, 2);
            box(6, 6, 4, 4, .8f);
            for (int k : {6, 10}) {
                g.DrawLine(&p, k, 1, k, 3); g.DrawLine(&p, k, 13, k, 15);
                g.DrawLine(&p, 1, k, 3, k); g.DrawLine(&p, 13, k, 15, k);
            }
        } else if (type == Gpu) {
            box(1, 2, 14, 10, 2);
            g.DrawLine(&p, 8, 12, 8, 15); g.DrawLine(&p, 5, 15, 11, 15);
        } else if (type == Vram || type == Ram) {
            box(1, 3, 14, 9, 1.4f);
            for (int k : {5, 8, 11}) {
                g.DrawLine(&p, k, 6, k, 9);
                if (type == Ram) g.DrawLine(&p, k, 12, k, 14);
            }
        } else if (type == Drive) {
            box(1, 3, 14, 10, 2);
            g.DrawLine(&p, 1, 8, 15, 8);
            g.DrawLine(&p, 11.f, 10.5f, 12.f, 10.5f);
        } else {
            g.DrawLine(&p, 5, 2, 5, 14); g.DrawLine(&p, 11, 2, 11, 14);
            for (int dx : {-3, 3}) {
                g.DrawLine(&p, 5, 14, 5 + dx, 11);
                g.DrawLine(&p, 11, 2, 11 + dx, 5);
            }
        }
        g.Restore(state);
    }

    void bar(float x, float y, float length, double load, Color color) {
        line(x, y, x + length, y, colors.track, 5);
        if (load <= 0) return;
        line(x, y, x + length * float(std::min(load, 100.0) / 100), y, loadColor(load, color), 5);
    }

    void chart(const History& h, float x, float y, float width, float height,
               Color c, bool fixed) {
        const double maxValue = fixed ? 100. : std::max(1., h.peak() * 1.08);
        const float bottom = y + height;
        line(x, bottom, x + width, bottom, colors.track, 1);
        if (fixed) {
            Pen guide(colors.divider, 1.f);
            guide.SetDashStyle(DashStyleDot);
            g.DrawLine(&guide, x, y + height / 2, x + width, y + height / 2);
        }
        Pen pen(c, fixed ? 1.65f : 1.35f);
        pen.SetLineJoin(LineJoinRound);
        LinearGradientBrush area(PointF(x, y), PointF(x, bottom + 1),
                                 Color(70, c.GetR(), c.GetG(), c.GetB()),
                                 Color(7, c.GetR(), c.GetG(), c.GetB()));
        PointF points[62];
        int count = 0;
        for (int i = 0; i <= h.count; ++i) {
            if (i < h.count && h.data[i] >= 0) {
                float px = x + width * (60 - h.count + i) / 59.f;
                points[count++] = PointF(px, bottom - height * float(std::min(1., h.data[i] / maxValue)));
                continue;
            }
            if (count >= 2) {
                points[count] = PointF(points[count - 1].X, bottom);
                points[count + 1] = PointF(points[0].X, bottom);
                g.FillPolygon(&area, points, count + 2);
                g.DrawLines(&pen, points, count);
            }
            if (count && i == h.count) {
                SolidBrush dot(c);
                float radius = fixed ? 2.5f : 1.8f;
                g.FillEllipse(&dot, points[count - 1].X - radius, points[count - 1].Y - radius,
                              radius * 2, radius * 2);
            }
            count = 0;
        }
    }

    void header(Button hover) {
        GraphicsPath frame;
        rounded(frame, .5f, .5f, w - 1, layout.height() - 1.f, 14);
        SolidBrush fill(colors.background);
        Pen border(colors.edge);
        g.FillPath(&fill, &frame);
        g.DrawPath(&border, &frame);
        const PointF wave[] = {{16,21},{20,21},{24,13},{29,28},{33,18},{36,21},{39,21}};
        Pen pulse(colors.mint, 2.f);
        pulse.SetLineJoin(LineJoinRound);
        pulse.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawLines(&pulse, wave, 7);
        text(L"MiniMonitor", headline, colors.primary, 47, 20, 115);
        if (layout.detail) text(L"近 60 秒", small, colors.muted, 150, 20, 80);
        for (Button b : {Mode, Menu, Close}) {
            float cx = float(layout.buttonX(b));
            Color color = hover == b ? colors.primary : colors.muted;
            if (hover == b) {
                GraphicsPath square;
                rounded(square, cx - 12, 8, 24, 24, 6);
                SolidBrush over(b == Close ? colors.closeHover : colors.track);
                g.FillPath(&over, &square);
            }
            if (b == Mode) {
                float dy = layout.detail ? -2.f : 2.f;
                line(cx - 5, 20 - dy, cx, 20 + dy, color, 1.6f);
                line(cx, 20 + dy, cx + 5, 20 - dy, color, 1.6f);
            } else if (b == Menu) {
                SolidBrush dot(color);
                for (int k : {-5, 0, 5}) g.FillEllipse(&dot, cx + k - 1.3f, 18.7f, 2.6f, 2.6f);
            } else {
                line(cx - 4.5f, 15.5f, cx + 4.5f, 24.5f, color);
                line(cx + 4.5f, 15.5f, cx - 4.5f, 24.5f, color);
            }
        }
        rule(39);
    }

    void ball() {
        SolidBrush fill(colors.background);
        Pen border(colors.edge);
        g.FillEllipse(&fill, .5f, .5f, w - 1, w - 1);
        g.DrawEllipse(&border, .5f, .5f, w - 1, w - 1);
        Font tag(L"Segoe UI Semibold", 11, FontStyleRegular, UnitPixel);
        Font digits(L"Segoe UI Semibold", 14, FontStyleRegular, UnitPixel);
        auto half = [&](const wchar_t* name, double load, Color color, float direction) {
            float y = w / 2 - direction * 11;
            float start = 180 + direction * 6, sweep = direction * 168;
            RectF ring(5, 5, w - 10, w - 10);
            Pen base(colors.track, 3.f), level(loadColor(load, color), 3.f);
            base.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            level.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawArc(&base, ring, start, sweep);
            if (load > 0) g.DrawArc(&level, ring, start, sweep * float(load / 100));
            text(name, tag, color, 13, y, 24);
            text(percent(load), digits, loadColor(load, colors.primary), 36, y, w - 49, true);
        };
        line(13, w / 2, w - 13, w / 2, colors.divider, 1);
        half(L"CPU", stats.cpu.last(), colors.mint, 1);
        half(L"GPU", stats.gpu.last(), colors.blue, -1);
    }

    void compact() {
        auto meter = [&](Symbol type, const wchar_t* name, double load, Color color) {
            float y = 59.f + type * 25.f;
            icon(type, y, color);
            text(name, type < Vram ? latin : label, colors.normal, 43, y, 44);
            bar(92, y, 124, load, color);
            text(percent(load), latin, loadColor(load, colors.primary), w - 65, y, 48, true);
        };
        meter(Cpu, L"CPU", stats.cpu.last(), colors.mint);
        meter(Gpu, L"GPU", stats.gpu.last(), colors.blue);
        meter(Vram, L"显存", stats.vram.last(), colors.blue);
        meter(Ram, L"内存", stats.memory.last(), colors.violet);
        rule(layout.ioTop());
    }

    void details() {
        auto heading = [&](Symbol type, float y, const wchar_t* name, const History& history,
                           Color color, const wstring& info) {
            icon(type, y, color);
            text(name, type == Ram ? label : headline, colors.primary, 43, y, 48);
            text(info, small, colors.muted, 92, y, w - 183, true);
            text(percent(history.last()), value, loadColor(history.last(), colors.primary), w - 84, y, 67, true);
        };
        heading(Cpu, 62, L"CPU", stats.cpu, colors.mint, L"峰值  " + percent(stats.cpu.peak()));
        chart(stats.cpu, 18, 84, w - 36, 30, colors.mint, true);
        rule(128);
        wstring temp = stats.temperature < 0 ? L"温度  —" : std::to_wstring(stats.temperature) + L" °C";
        heading(Gpu, 151, L"GPU", stats.gpu, colors.blue, temp);
        chart(stats.gpu, 18, 173, w - 36, 29, colors.blue, true);
        text(L"显存", small, colors.muted, 17, 224, 40);
        text(capacity(stats.videoUsed, stats.videoTotal), latin, colors.normal, 55, 224, 120);
        bar(180, 224, 92, stats.vram.last(), colors.blue);
        text(percent(stats.vram.last()), latin, loadColor(stats.vram.last(), colors.primary), w - 62, 224, 45, true);
        rule(244);
        heading(Ram, 267, L"内存", stats.memory, colors.violet, L"可用  " + number(stats.available) + L" GB");
        bar(20, 287, w - 40, stats.memory.last(), colors.violet);
        text(L"已用  " + capacity(stats.ramTotal - stats.available, stats.ramTotal),
             small, colors.normal, 17, 306, 169);
        if (stats.vm >= 0) text(L"Vmmem  " + number(stats.vm) + L" GB", latin, colors.normal, 185, 306, w - 202, true);
    }

    void transfer(int index, const Disk* device) {
        const bool net = index == layout.disks;
        float y = float(layout.ioTop() + index * layout.rowHeight());
        History empty;
        const auto& a = net ? stats.download : device ? device->read : empty;
        const auto& b = net ? stats.upload : device ? device->write : empty;
        wstring name = net ? L"网络" : device ? diskLabel(*device, layout.detail) : L"磁盘 " + std::to_wstring(index);
        const wchar_t* left = net ? L"↓" : L"读";
        const wchar_t* right = net ? L"↑" : L"写";
        if (!layout.detail) {
            y += 21;
            icon(net ? Net : Drive, y, colors.muted);
            text(name, (device && !device->volumes.empty()) ? latin : label, colors.normal, 43, y, 53);
            text(left, small, colors.mint, 100, y, 16);
            text(speed(a.last()), latin, colors.primary, 116, y, 65, true);
            text(right, small, colors.blue, 193, y, 16);
            text(speed(b.last()), latin, colors.primary, 209, y, 64, true);
            return;
        }
        rule(y);
        icon(net ? Net : Drive, y + 20, colors.muted);
        text(name, label, colors.primary, 43, y + 20, 174);
        double active = device ? device->active : -1;
        wstring info = net ? (stats.link.empty() ? L"未连接" : stats.link) : L"活动  " + percent(active);
        text(info, small, loadColor(active, colors.muted), w - 125, y + 20, 108, true);
        auto half = [&](float x, const History& history, Color color, const wchar_t* caption) {
            text(caption, small, color, x, y + 44, 40);
            text(speed(history.last()), latin, colors.primary, x + 42, y + 44, 100, true);
            chart(history, x, y + 59, 141, 18, color, false);
        };
        line(w / 2, y + 39, w / 2, y + 77, colors.divider, 1);
        half(18, a, colors.mint, net ? L"下载" : L"读取");
        half(w / 2 + 12, b, colors.blue, net ? L"上传" : L"写入");
    }
};
} // namespace

Button Layout::hit(int x, int y) const {
    if (ball) return None;
    if (y > 5 && y < 35) for (Button b : {Mode, Menu, Close})
        if (std::abs(x - buttonX(b)) < 14) return b;
    return None;
}

void render(BYTE* pixels, int width, int height, float scale,
            const Layout& layout, const Stats& stats, Button hover) {
    Bitmap bitmap(width, height, width * 4, PixelFormat32bppPARGB, pixels);
    Graphics g(&bitmap);
    g.Clear(Color(0, 0, 0, 0));
    g.ScaleTransform(scale, scale);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    Painter painter{g, layout, stats, float(layout.width()), layout.dark ? darkPalette : lightPalette};
    if (layout.ball) {
        painter.ball();
        return;
    }
    painter.header(hover);
    if (layout.detail) painter.details();
    else painter.compact();
    for (int i = 0; i <= layout.disks; ++i)
        painter.transfer(i, i < int(stats.disks.size()) ? &stats.disks[i] : nullptr);
}

wstring hint(const Layout& layout, const Stats& s, int x, int y) {
    if (layout.ball) return L"";
    switch (layout.hit(x, y)) {
        case Mode: return layout.detail ? L"切换到精简模式" : L"切换到详细模式";
        case Menu: return L"显示设置";
        case Close: return L"退出 MiniMonitor";
        default: break;
    }
    if (y < 39) return L"拖动移动  ·  双击切换模式  ·  右键设置";
    if (y >= layout.ioTop()) {
        int i = std::min(layout.disks, std::max(y - layout.ioTop() - (layout.detail ? 0 : 8), 0) / layout.rowHeight());
        if (i == layout.disks)
            return s.link + L"  ·  下载峰值 " + speed(s.download.peak()) + L"  ·  上传峰值 " + speed(s.upload.peak());
        if (i >= int(s.disks.size())) return L"正在读取磁盘数据";
        const auto& d = s.disks[i];
        return diskLabel(d, true) + L"  ·  活动 " + percent(d.active) + L"\n读取峰值 " +
               speed(d.read.peak()) + L"  ·  写入峰值 " + speed(d.write.peak());
    }
    if (y < (layout.detail ? 128 : 72)) return L"CPU  ·  近 60 秒峰值 " + percent(s.cpu.peak());
    if (y < (layout.detail ? 212 : 97)) {
        wstring t = s.temperature < 0 ? L"" : L"  ·  " + std::to_wstring(s.temperature) + L" °C";
        return L"GPU  ·  近 60 秒峰值 " + percent(s.gpu.peak()) + t;
    }
    if (y < (layout.detail ? 244 : 122)) return L"专用显存  " + capacity(s.videoUsed, s.videoTotal);
    auto info = L"可用内存  " + number(s.available) + L" GB";
    if (s.vm >= 0) info += L"  ·  Vmmem  " + number(s.vm) + L" GB";
    return info;
}
