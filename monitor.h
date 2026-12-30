#pragma once

#include <windows.h>
#include <algorithm>
#include <array>
#include <string>
#include <vector>

// 负值代表尚未采到数据，不能当作零负载绘制。
struct History {
    std::array<double, 60> data{};
    int count = 0;

    void push(double value) {
        if (count == int(data.size()))
            std::move(data.begin() + 1, data.end(), data.begin());
        else
            ++count;
        data[count - 1] = value;
    }
    double last() const { return count ? data[count - 1] : -1; }
    double peak() const { return count ? *std::max_element(data.begin(), data.begin() + count) : -1; }
};

struct Disk {
    int number = 0;
    std::wstring volumes;
    double active = -1;
    History read, write;
};

struct Stats {
    History cpu, gpu, memory, vram, download, upload;
    double ramTotal = -1, available = -1, vm = -1;
    double videoTotal = -1, videoUsed = -1;
    int temperature = -1;
    std::vector<Disk> disks;
    std::wstring link;
};

struct Worker {
    HWND window;
    HANDLE stop;
    SRWLOCK lock = SRWLOCK_INIT;
    Stats latest;
};

constexpr UINT NewStats = WM_APP + 1;
DWORD WINAPI monitorThread(void* parameter);
