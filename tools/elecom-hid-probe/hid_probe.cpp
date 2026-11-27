// ELECOM M-XT4DR (056E:00FD) HID input report probe.
// READ ONLY: Enumerates HID collections and calls ReadFile on accessible input reports.
// No driver installation, registry changes, USB writes, or network access.
#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace {
constexpr USHORT kVid = 0x056E;
constexpr USHORT kPid = 0x00FD;
std::mutex g_console;

struct Target {
    std::wstring path;
    std::string collection;
    USHORT usagePage = 0;
    USHORT usage = 0;
    USHORT inputLen = 0;
};

std::string collectionName(const std::wstring& path) {
    std::wstring upper = path;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](wchar_t c) { return (c >= L'a' && c <= L'z') ? wchar_t(c - 32) : c; });
    const auto pos = upper.find(L"&COL");
    if (pos != std::wstring::npos && pos + 6 <= upper.size()) {
        const wchar_t a = upper[pos + 4], b = upper[pos + 5];
        if (a >= L'0' && a <= L'9' && b >= L'0' && b <= L'9') {
            return "COL" + std::string(1, char(a)) + std::string(1, char(b));
        }
    }
    return "HID";
}

void monitor(Target d, std::atomic<bool>& stop) {
    HANDLE h = CreateFileW(d.path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        std::lock_guard<std::mutex> lock(g_console);
        std::cout << "[" << d.collection << "] Read open FAILED: " << GetLastError() << "\n";
        return;
    }

    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) {
        std::lock_guard<std::mutex> lock(g_console);
        std::cout << "[" << d.collection << "] CreateEvent FAILED: " << GetLastError() << "\n";
        CloseHandle(h);
        return;
    }

    std::vector<BYTE> data(d.inputLen);
    std::vector<BYTE> previous;

    while (!stop.load()) {
        ResetEvent(ov.hEvent);
        DWORD count = 0;
        BOOL started = ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &count, &ov);
        if (!started) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                std::lock_guard<std::mutex> lock(g_console);
                std::cout << "[" << d.collection << "] ReadFile FAILED: " << err << "\n";
                break;
            }
            DWORD wait = WAIT_TIMEOUT;
            while (!stop.load() && wait == WAIT_TIMEOUT) {
                wait = WaitForSingleObject(ov.hEvent, 150);
            }
            if (stop.load()) {
                CancelIoEx(h, &ov);
                WaitForSingleObject(ov.hEvent, INFINITE);
                break;
            }
            if (wait != WAIT_OBJECT_0 || !GetOverlappedResult(h, &ov, &count, FALSE)) {
                std::lock_guard<std::mutex> lock(g_console);
                std::cout << "[" << d.collection << "] Read result FAILED: " << GetLastError() << "\n";
                break;
            }
        }
        if (count == 0) continue;

        std::vector<BYTE> current(data.begin(), data.begin() + count);
        if (current == previous) continue;  // Only log changes, not repeated identical reports.
        previous = std::move(current);

        std::ostringstream line;
        line << "[" << d.collection << "] ";
        for (DWORD i = 0; i < count && i < 48; ++i) {
            line << std::uppercase << std::hex << std::setfill('0')
                 << std::setw(2) << static_cast<unsigned>(data[i]) << " ";
        }
        if (count > 48) line << "... (" << std::dec << count << " bytes)";
        std::lock_guard<std::mutex> lock(g_console);
        std::cout << line.str() << "\n" << std::flush;
    }

    CloseHandle(ov.hEvent);
    CloseHandle(h);
}

} // namespace

int main() {
    std::cout << "ELECOM M-XT4DR HID PROBE  v1.0  [READ ONLY]\n"
              << "Target VID:PID = 056E:00FD\n"
              << "No device changes, installs, registry writes, or network access.\n\n";
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        std::cout << "SetupDiGetClassDevs failed: " << GetLastError() << "\n";
        std::cin.get();
        return 1;
    }

    std::vector<Target> readable;
    unsigned found = 0;
    for (DWORD index = 0;; ++index) {
        SP_DEVICE_INTERFACE_DATA iface = {};
        iface.cbSize = sizeof(iface);
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, index, &iface)) {
            if (GetLastError() != ERROR_NO_MORE_ITEMS)
                std::cout << "Enumeration stopped, error: " << GetLastError() << "\n";
            break;
        }

        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &required, nullptr);
        if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<BYTE> raw(required);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(raw.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, required,
                                              nullptr, nullptr)) continue;

        std::wstring path(detail->DevicePath);
        HANDLE info = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
        if (info == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attr = {};
        attr.Size = sizeof(attr);
        if (!HidD_GetAttributes(info, &attr) ||
            attr.VendorID != kVid || attr.ProductID != kPid) {
            CloseHandle(info);
            continue;
        }

        ++found;
        Target t;
        t.path = path;
        t.collection = collectionName(path);

        PHIDP_PREPARSED_DATA prep = nullptr;
        HIDP_CAPS caps = {};
        if (HidD_GetPreparsedData(info, &prep)) {
            if (HidP_GetCaps(prep, &caps) == HIDP_STATUS_SUCCESS) {
                t.usagePage = caps.UsagePage;
                t.usage = caps.Usage;
                t.inputLen = caps.InputReportByteLength;
            }
            HidD_FreePreparsedData(prep);
        }
        CloseHandle(info);

        std::cout << "[" << t.collection << "] UsagePage=0x"
                  << std::hex << std::setw(4) << std::setfill('0') << t.usagePage
                  << " Usage=0x" << std::setw(4) << t.usage
                  << " InputBytes=" << std::dec << t.inputLen;
        if (t.inputLen == 0) {
            std::cout << "  (no input reports)\n";
            continue;
        }
        if (t.inputLen > 4096) {
            std::cout << "  (input report too large; skipped)\n";
            continue;
        }

        // Probe the read permission. COL01 may be owned exclusively by Windows.
        HANDLE test = CreateFileW(t.path.c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (test == INVALID_HANDLE_VALUE) {
            std::cout << "  READ DENIED/error " << GetLastError() << "\n";
            continue;
        }
        CloseHandle(test);
        std::cout << "  [reading enabled]\n";
        readable.push_back(t);
    }
    SetupDiDestroyDeviceInfoList(set);
    std::cout << "\nFound " << found << " collections, "
              << readable.size() << " readable input interfaces.\n";

    if (found == 0) {
        std::cout << "Device not found. Check the USB receiver and VID/PID.\n";
        std::cout << "Press ENTER to close.\n";
        std::cin.get();
        return 2;
    }
    if (readable.empty()) {
        std::cout << "No input interfaces accessible in user mode. This is a valid diagnostic result.\n"
                  << "Press ENTER to close.\n";
        std::cin.get();
        return 0;
    }

    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    for (const Target& t : readable) threads.emplace_back(monitor, t, std::ref(stop));

    std::cout << "\nTEST:\n"
              << "  1. Do NOT move the trackball while testing (avoid report spam).\n"
              << "  2. Press the ring-finger Fn button 3 times slowly.\n"
              << "  3. Press a known side button for comparison.\n"
              << "  4. Copy the output, then press ENTER to finish.\n"
              << "  If nothing changes, report that too.\n\n"
              << "Listening... Press ENTER to stop.\n" << std::flush;
    std::string unused;
    std::getline(std::cin, unused);
    stop.store(true);
    for (auto& th : threads) if (th.joinable()) th.join();
    std::cout << "\nStopped. Press ENTER to close.\n";
    std::getline(std::cin, unused);
    return 0;
}
