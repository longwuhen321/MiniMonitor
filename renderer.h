#pragma once
#include "monitor.h"

enum Button { None, Mode, Menu, Close };

struct Layout {
    bool detail;
    int disks;
    bool dark = false;
    bool ball = false;
    static constexpr int diameter = 86;

    int width() const { return ball ? diameter : (detail ? 344 : 290); }
    int ioTop() const { return detail ? 326 : 153; }
    int rowHeight() const { return detail ? 90 : 26; }
    int height() const { return ball ? diameter : ioTop() + (disks + 1) * rowHeight() + (detail ? 2 : 16); }
    int buttonX(Button b) const { return width() - 23 - (Close - b) * 29; }
    Button hit(int x, int y) const;
};

void render(BYTE* pixels, int width, int height, float scale,
            const Layout& layout, const Stats& stats, Button hover);
std::wstring hint(const Layout& layout, const Stats& stats, int x, int y);
