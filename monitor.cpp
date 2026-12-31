#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <winternl.h>
#include <cwctype>
#include <map>
#include <string_view>
#include "monitor.h"

namespace {
constexpr double GiB = 1073741824.0;
constexpr DWORD format = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;

struct Counters {
    PDH_HQUERY query = nullptr;
    std::vector<BYTE> buffer;

    Counters() { PdhOpenQueryW(nullptr, 0, &query); }
    ~Counters() { if (query) PdhCloseQuery(query); }

    PDH_HCOUNTER add(const wchar_t* path) {
        PDH_HCOUNTER h = nullptr;
        if (query) PdhAddEnglishCounterW(query, path, 0, &h);
        return h;
    }

    static double value(PDH_HCOUNTER h) {
        PDH_FMT_COUNTERVALUE v{};
        if (!h || PdhGetFormattedCounterValue(h, format, nullptr, &v) || v.CStatus > 1)
            return -1;
        return v.doubleValue;
    }

    template<class F> void each(PDH_HCOUNTER h, F use) {
        if (!h) return;
        DWORD size = DWORD(buffer.size()), count = 0;
        auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        auto status = PdhGetFormattedCounterArrayW(h, format, &size, &count, items);
        if (DWORD(status) == PDH_MORE_DATA) {
            // 实例数量会随进程创建、退出而变化。
            size = count = 0;
            if (DWORD(PdhGetFormattedCounterArrayW(h, format, &size, &count, nullptr)) != PDH_MORE_DATA)
                return;
            buffer.resize(size + 1024);
            size = DWORD(buffer.size());
            items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
            status = PdhGetFormattedCounterArrayW(h, format, &size, &count, items);
        }
        if (!status) for (DWORD i = 0; i < count; ++i) {
            const auto& item = items[i];
            if (item.FmtValue.CStatus <= 1) use(item.szName, item.FmtValue.doubleValue);
        }
    }
};

// 此版本的 MinGW 未附带 d3dkmthk.h。这里只声明用到的 WDDM 2.4 接口布局。
struct OpenAdapter { LUID luid; UINT handle; };
struct AdapterQuery { UINT handle, type; void* data; UINT size; };
struct AdapterPerformance {
    UINT index;
    ULONGLONG memoryFrequency, maxFrequency, overclock, memoryBandwidth, pciBandwidth;
    ULONG rpm, power, tenthsCelsius;
    BYTE powerOverride;
};
static_assert(sizeof(AdapterPerformance) == 64);
extern "C" LONG WINAPI D3DKMTOpenAdapterFromLuid(OpenAdapter*);
extern "C" LONG WINAPI D3DKMTQueryAdapterInfo(const AdapterQuery*);
extern "C" LONG WINAPI D3DKMTCloseAdapter(const UINT*);

struct GraphicsCard {
    wchar_t luid[48]{};
    double total = -1;
    UINT handle = 0;

    GraphicsCard() {
        IDXGIFactory1* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
        DXGI_ADAPTER_DESC1 chosen{};
        IDXGIAdapter1* adapter;
        for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                    && desc.DedicatedVideoMemory > chosen.DedicatedVideoMemory)
                chosen = desc;
            adapter->Release();
        }
        factory->Release();
        if (!chosen.DedicatedVideoMemory) return;
        total = chosen.DedicatedVideoMemory / GiB;
        swprintf(luid, 48, L"luid_0x%08lx_0x%08lx_phys_", DWORD(chosen.AdapterLuid.HighPart),
                 chosen.AdapterLuid.LowPart);
        OpenAdapter adapterInfo{chosen.AdapterLuid, 0};
        if (D3DKMTOpenAdapterFromLuid(&adapterInfo) == 0) handle = adapterInfo.handle;

        // DXGI 的可用容量可能扣除了硬件保留区。优先使用匹配显卡的物理容量。
        DISPLAY_DEVICEW display{};
        display.cb = sizeof(display);
        constexpr wchar_t prefix[] = L"\\Registry\\Machine\\";
        for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &display, 0); ++i) {
            if (_wcsicmp(display.DeviceString, chosen.Description) ||
                _wcsnicmp(display.DeviceKey, prefix, wcslen(prefix))) continue;
            ULONGLONG bytes = 0;
            DWORD size = sizeof(bytes);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, display.DeviceKey + wcslen(prefix),
                    L"HardwareInformation.qwMemorySize", RRF_RT_REG_QWORD, nullptr, &bytes, &size) == ERROR_SUCCESS
                    && bytes) total = bytes / GiB;
            break;
        }
    }
    ~GraphicsCard() { if (handle) D3DKMTCloseAdapter(&handle); }
    // PDH 返回的 LUID 可能含大写十六进制字母。匹配后用后缀区分物理设备和引擎。
    const wchar_t* counterSuffix(const wchar_t* name) const {
        if (!luid[0]) return nullptr;
        int pos = FindStringOrdinal(FIND_FROMSTART, name, -1, luid, -1, TRUE);
        return pos < 0 ? nullptr : name + pos + wcslen(luid);
    }
    int temperature() const {
        constexpr UINT adapterPerfData = 62;
        AdapterPerformance info{};
        AdapterQuery request{handle, adapterPerfData, &info, sizeof(info)};
        if (!handle || D3DKMTQueryAdapterInfo(&request) || !info.tenthsCelsius) return -1;
        return int((info.tenthsCelsius + 5) / 10);
    }
};

struct Network {
    struct Bytes { ULONG64 in, out; };
    std::map<ULONG64, Bytes> previous;
    ULONGLONG then = 0;

    void sample(Stats& s) {
        MIB_IF_TABLE2* table;
        std::map<ULONG64, Bytes> current;
        double down = 0, up = 0;
        bool measured = false;
        s.link.clear();
        if (GetIfTable2(&table) == NO_ERROR) {
            for (ULONG i = 0; i < table->NumEntries; ++i) {
                const auto& row = table->Table[i];
                const auto& flags = row.InterfaceAndOperStatusFlags;
                if (row.OperStatus != IfOperStatusUp || !flags.HardwareInterface || flags.FilterInterface
                        || (row.Type != IF_TYPE_ETHERNET_CSMACD && row.Type != IF_TYPE_IEEE80211)) continue;
                const auto key = row.InterfaceLuid.Value;
                current[key] = {row.InOctets, row.OutOctets};
                s.link = current.size() > 1 ? L"物理网卡合计" :
                    (row.Type == IF_TYPE_IEEE80211 ? L"Wi-Fi" : L"以太网");
                auto old = previous.find(key);
                if (old == previous.end() || row.InOctets < old->second.in || row.OutOctets < old->second.out)
                    continue;
                down += double(row.InOctets - old->second.in);
                up += double(row.OutOctets - old->second.out);
                measured = true;
            }
            FreeMibTable(table);
        }
        auto now = GetTickCount64();
        double seconds = (now - then) / 1000.0;
        s.download.push(measured && seconds > 0 ? down / seconds : -1);
        s.upload.push(measured && seconds > 0 ? up / seconds : -1);
        previous.swap(current);
        then = now;
    }
};

// 仅在读取时持有进程快照，避免为 Vmmem 常驻整套进程性能计数器。
double vmWorkingSet() {
    static ULONG size = 1024 * 1024;
    std::vector<BYTE> bytes(size);
    ULONG required = 0;
    auto status = NtQuerySystemInformation(SystemProcessInformation, bytes.data(), size, &required);
    if (required > size) {
        size = required + 65536;
        bytes.resize(size);
        status = NtQuerySystemInformation(SystemProcessInformation, bytes.data(), size, &required);
    }
    if (status < 0) return -1;
    double total = 0;
    for (ULONG offset = 0; offset < required; ) {
        auto entry = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(bytes.data() + offset);
        auto name = entry->ImageName;
        if (name.Buffer && ((name.Length == 5 * sizeof(wchar_t) && !_wcsnicmp(name.Buffer, L"vmmem", 5)) ||
                            (name.Length == 8 * sizeof(wchar_t) && !_wcsnicmp(name.Buffer, L"vmmemWSL", 8))))
            total += entry->VirtualMemoryCounters.WorkingSetSize;
        if (!entry->NextEntryOffset) break;
        offset += entry->NextEntryOffset;
    }
    return total > 0 ? total / GiB : -1;
}

struct Sampler {
    GraphicsCard card;
    Network network;
    Counters perf;
    PDH_HCOUNTER cpu = perf.add(L"\\Processor Information(_Total)\\% Processor Utility");
    PDH_HCOUNTER gpu = perf.add(L"\\GPU Engine(*)\\Utilization Percentage");
    PDH_HCOUNTER vram = perf.add(L"\\GPU Adapter Memory(*)\\Dedicated Usage");
    PDH_HCOUNTER read = perf.add(L"\\PhysicalDisk(*)\\Disk Read Bytes/sec");
    PDH_HCOUNTER write = perf.add(L"\\PhysicalDisk(*)\\Disk Write Bytes/sec");
    PDH_HCOUNTER idle = perf.add(L"\\PhysicalDisk(*)\\% Idle Time");
    Stats s;
    int tick = 0;

    void graphics() {
        // 同一引擎的各进程负载相加，再取最繁忙的引擎。
        std::map<std::wstring_view, double> loads;
        double busy = -1;
        perf.each(gpu, [&](const wchar_t* name, double value) {
            auto key = card.counterSuffix(name);
            if (!key) return;
            double& sum = loads[key];
            sum += value;
            busy = std::max(busy, sum);
        });
        s.gpu.push(std::min(busy, 100.0));
        s.videoUsed = -1;
        perf.each(vram, [&](const wchar_t* name, double bytes) {
            if (card.counterSuffix(name)) s.videoUsed = std::max(s.videoUsed, bytes / GiB);
        });
        s.videoTotal = card.total;
        s.vram.push(card.total > 0 && s.videoUsed >= 0 ? 100 * s.videoUsed / card.total : -1);
    }

    void disks() {
        struct Rates { double read = -1, write = -1, active = -1; };
        std::map<std::wstring, Rates> rates;
        perf.each(read, [&](auto name, double v) { if (iswdigit(*name)) rates[name].read = v; });
        perf.each(write, [&](auto name, double v) { if (iswdigit(*name)) rates[name].write = v; });
        perf.each(idle, [&](auto name, double v) {
            if (iswdigit(*name)) rates[name].active = std::clamp(100 - v, 0.0, 100.0);
        });
        if (rates.empty()) {
            for (auto& d : s.disks) { d.active = -1; d.read.push(-1); d.write.push(-1); }
            return;
        }
        std::vector<Disk> fresh;
        for (const auto& [name, v] : rates) {
            wchar_t* end;
            int id = int(wcstol(name.c_str(), &end, 10));
            Disk d;
            for (const auto& old : s.disks) if (old.number == id) d = old;
            d.number = id;
            while (*end == L' ') ++end;
            d.volumes = end;
            d.active = v.active;
            d.read.push(v.read);
            d.write.push(v.write);
            fresh.push_back(std::move(d));
        }
        s.disks.swap(fresh);
    }

    void sample() {
        if (perf.query) PdhCollectQueryData(perf.query);
        s.cpu.push(std::min(100.0, perf.value(cpu)));
        graphics();
        disks();
        network.sample(s);
        MEMORYSTATUSEX info{};
        info.dwLength = sizeof(info);
        if (GlobalMemoryStatusEx(&info)) {
            s.ramTotal = info.ullTotalPhys / GiB;
            s.available = info.ullAvailPhys / GiB;
            s.memory.push(100 * (1 - s.available / s.ramTotal));
        }
        if (tick++ % 3 == 0) {
            s.temperature = card.temperature();
            s.vm = vmWorkingSet();
        }
    }
};
} // namespace

DWORD WINAPI monitorThread(void* parameter) {
    auto& worker = *static_cast<Worker*>(parameter);
    Sampler sampler;
    ULONGLONG next = GetTickCount64(), now;
    do {
        sampler.sample();
        AcquireSRWLockExclusive(&worker.lock);
        worker.latest = sampler.s;
        ReleaseSRWLockExclusive(&worker.lock);
        if (!PostMessageW(worker.window, NewStats, 0, 0)) break;
        next += 1000;
        now = GetTickCount64();
        if (now >= next) next = now + 1000;
    } while (WaitForSingleObject(worker.stop, DWORD(next - now)) == WAIT_TIMEOUT);
    return 0;
}
