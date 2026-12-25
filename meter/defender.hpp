#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
extern "C" {
#include <hidsdi.h>
#include <hidclass.h>
}
#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>

namespace rf {
struct State {
    uint8_t pressure[12]{}; // Right Left Up Down Triangle Circle Cross Square L1 R1 L2 R2
    uint16_t down{};
    uint8_t sticks[4]{128,128,128,128};
    uint16_t completed{};
    uint8_t errors{};
    bool stalled{};
};

// Same unnumbered 49-byte SXS feature payload that PCSX2 and RPCS3 see.
// The Windows feature buffer includes a separate report ID in position 0.
inline bool decode(const uint8_t *b, size_t returned, State& out) {
    if (!b || returned < 49 || b[0] != 0 || b[1] != 0 || b[2] != 0x3F) return false;
    static constexpr unsigned order[] = {1,3,0,2,8,9,10,11,6,7,4,5};
    const auto *f = b + 1;
    out.down = 0;
    for (unsigned i = 0; i < 12; ++i) {
        unsigned n = order[i];
        out.pressure[i] = f[14+n];
        bool down = n < 4 ? (f[2] & (16u << n)) != 0 : (f[3] & (1u << (n - 4))) != 0;
        if (down) out.down |= uint16_t(1u << i);
    }
    std::copy_n(f + 6, 4, out.sticks);
    // v1.0.5+ driver counters in the unused area of the SXS feature payload.
    const auto *diag = f + 31;
    out.completed = static_cast<uint16_t>(diag[1] | (diag[2] << 8));
    out.errors = diag[6];
    // v1.0.7 keeps bit 4 set until USB input resumes. The port reset
    // outcome in bits 5-7 alone says nothing about current connectivity.
    out.stalled = (diag[4] & 0x10) != 0;
    return true;
}

class Reader {
    HANDLE file = INVALID_HANDLE_VALUE;
    OVERLAPPED op{};
    bool pending = false, ready = false, advance = false;
    uint8_t report[64]{};
    State current{};
    std::array<std::bitset<256>,12> observed{};
    ULONGLONG nextSearch = 0, submitted = 0;
    std::wstring productName, path;

    static bool matches(HANDLE h, wchar_t (&name)[128]) {
        constexpr wchar_t prefix[] = L"Retro Fighters Defender";
        HIDD_ATTRIBUTES a{};
        a.Size = sizeof(a);
        if (!HidD_GetAttributes(h,&a) || a.VendorID != 0x054C || a.ProductID != 0x0268 ||
            !HidD_GetProductString(h,name,sizeof(name))) return false;
        name[127] = 0;
        return _wcsnicmp(name,prefix,_countof(prefix)-1) == 0;
    }

    void disconnect() {
        if (pending) {
            CancelIoEx(file,&op);
            DWORD bytes = 0;
            GetOverlappedResult(file,&op,&bytes,TRUE);
            pending = false;
        }
        if (connected()) CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        ready = false;
        current = State{};
        productName.clear();
        nextSearch = GetTickCount64()+800;
    }

    void discover() {
        nextSearch = GetTickCount64()+1200;
        GUID g;
        HidD_GetHidGuid(&g);
        auto set = SetupDiGetClassDevsW(&g,nullptr,nullptr,DIGCF_PRESENT|DIGCF_DEVICEINTERFACE);
        if (set == INVALID_HANDLE_VALUE) return;
        constexpr DWORD share = FILE_SHARE_READ|FILE_SHARE_WRITE;
        SP_DEVICE_INTERFACE_DATA it{};
        it.cbSize = sizeof(it);
        std::vector<std::wstring> paths;
        wchar_t name[128]{};
        for (DWORD i=0;SetupDiEnumDeviceInterfaces(set,nullptr,&g,i,&it);++i) {
            DWORD bytes=0;
            SetupDiGetDeviceInterfaceDetailW(set,&it,nullptr,0,&bytes,nullptr);
            if (bytes<sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) || bytes>65536) continue;
            std::vector<unsigned char> storage(bytes);
            auto desc=reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
            desc->cbSize=sizeof(*desc);
            if (!SetupDiGetDeviceInterfaceDetailW(set,&it,desc,bytes,nullptr,nullptr)) continue;
            HANDLE meta = CreateFileW(desc->DevicePath,0,share,nullptr,OPEN_EXISTING,0,nullptr);
            if (meta == INVALID_HANDLE_VALUE) continue;
            bool match = matches(meta,name);
            CloseHandle(meta);
            if (match) paths.emplace_back(desc->DevicePath);
        }
        SetupDiDestroyDeviceInfoList(set);
        if (paths.empty()) return;
        std::sort(paths.begin(),paths.end());
        auto where = std::find(paths.begin(),paths.end(),path);
        size_t slot = where==paths.end() ? 0 : static_cast<size_t>(where-paths.begin());
        if (advance && where!=paths.end()) slot=(slot+1)%paths.size();
        advance = false;
        HANDLE h = CreateFileW(paths[slot].c_str(), GENERIC_READ | GENERIC_WRITE, share,
                               nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        PHIDP_PREPARSED_DATA pp=nullptr;
        HIDP_CAPS caps{};
        if (HidD_GetPreparsedData(h,&pp)) {
            HidP_GetCaps(pp,&caps);
            HidD_FreePreparsedData(pp);
        }
        if (!matches(h,name) || caps.UsagePage!=1 || caps.Usage!=4 ||
            caps.InputReportByteLength!=13 || caps.OutputReportByteLength!=49 ||
            caps.FeatureReportByteLength!=50) {
            CloseHandle(h);
            return;
        }
        path=paths[slot];
        file=h;
        productName=L"Pad "+std::to_wstring(slot+1)+L"   \u00b7   "+name;
        resetStats();
    }

    void accept(DWORD bytes) {
        if (!decode(report,bytes,current)) { disconnect(); return; }
        ready = true;
        for (unsigned i=0;i<12;++i)
            if (current.pressure[i]) observed[i].set(current.pressure[i]);
    }

public:
    Reader() { op.hEvent = CreateEventW(nullptr,TRUE,FALSE,nullptr); }
    ~Reader() {
        disconnect();
        if (op.hEvent) CloseHandle(op.hEvent);
    }
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    bool connected() const { return file != INVALID_HANDLE_VALUE; }
    bool valid() const { return ready; }
    const State& state() const { return current; }
    const std::wstring& product() const { return productName; }
    void resetStats() { for (auto& s:observed) s.reset(); }
    unsigned levels(unsigned i) const { return i<12 ? unsigned(observed[i].count()) : 0; }
    void nextPad() {
        disconnect();
        advance = true;
        nextSearch = 0;
        poll();
    }

    // No writes. Issue at most one overlapped feature query per UI tick.
    void poll() {
        if (!op.hEvent) return;
        if (!connected() && GetTickCount64()>=nextSearch) discover();
        if (!connected()) return;
        DWORD bytes=0;
        if (pending) {
            if (!GetOverlappedResult(file,&op,&bytes,FALSE)) {
                if (GetLastError()==ERROR_IO_INCOMPLETE && GetTickCount64()-submitted < 800) return;
                disconnect();
                return;
            }
            pending=false;
            accept(bytes);
            if (!connected()) return;
        }
        HANDLE ev = op.hEvent;
        op = {};
        op.hEvent = ev;
        ResetEvent(ev);
        ZeroMemory(report,sizeof(report));
        submitted=GetTickCount64();
        if (DeviceIoControl(file,IOCTL_HID_GET_FEATURE,report,sizeof(report),report,sizeof(report),&bytes,&op)) {
            accept(bytes);
        } else if (GetLastError()==ERROR_IO_PENDING) {
            pending=true;
        } else {
            disconnect();
        }
    }
};
}
