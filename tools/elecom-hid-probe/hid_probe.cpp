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

// Raw Input validates that the probe can see ordinary mouse buttons (1..5).
// This is diagnostic only; Windows Raw Input still cannot represent button 6.
std::atomic<bool> g_rawReady{false};

bool isTargetRawMouse(HANDLE hDevice) {
    UINT chars = 0;
    if (GetRawInputDeviceInfoW(hDevice, RIDI_DEVICENAME, nullptr, &chars) == UINT(-1) || chars == 0) return false;
    std::vector<wchar_t> device(chars + 1, L'\0');
    if (GetRawInputDeviceInfoW(hDevice, RIDI_DEVICENAME, device.data(), &chars) == UINT(-1)) return false;
    std::wstring name(device.data());
    std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return (c >= L'a' && c <= L'z') ? wchar_t(c - 32) : c; });
    return name.find(L"VID_056E&PID_00FD") != std::wstring::npos;
}

LRESULT CALLBACK rawWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT) {
        UINT bytes = 0;
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, nullptr, &bytes, sizeof(RAWINPUTHEADER)) == 0 && bytes >= sizeof(RAWINPUTHEADER) && bytes < 65536) {
            std::vector<BYTE> data(bytes);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, data.data(), &bytes, sizeof(RAWINPUTHEADER)) == bytes) {
                auto* input = reinterpret_cast<RAWINPUT*>(data.data());
                if (input->header.dwType == RIM_TYPEMOUSE && isTargetRawMouse(input->header.hDevice)) {
                    USHORT flags = input->data.mouse.usButtonFlags;
                    if (flags != 0) {
                        std::ostringstream os;
                        os << "[COL01 RawInput] ";
                        struct FlagName { USHORT bit; const char* name; };
                        const FlagName mapping[] = {
                            { RI_MOUSE_LEFT_BUTTON_DOWN, "LeftDown" }, { RI_MOUSE_LEFT_BUTTON_UP, "LeftUp" },
                            { RI_MOUSE_RIGHT_BUTTON_DOWN, "RightDown" }, { RI_MOUSE_RIGHT_BUTTON_UP, "RightUp" },
                            { RI_MOUSE_MIDDLE_BUTTON_DOWN, "MiddleDown" }, { RI_MOUSE_MIDDLE_BUTTON_UP, "MiddleUp" },
                            { RI_MOUSE_BUTTON_4_DOWN, "Button4Down" }, { RI_MOUSE_BUTTON_4_UP, "Button4Up" },
                            { RI_MOUSE_BUTTON_5_DOWN, "Button5Down" }, { RI_MOUSE_BUTTON_5_UP, "Button5Up" },
                            { RI_MOUSE_WHEEL, "Wheel" }, { RI_MOUSE_HWHEEL, "HWheel" }
                        };
                        for (auto f : mapping) if (flags & f.bit) os << f.name << " ";
                        std::lock_guard<std::mutex> lock(g_console);
                        std::cout << os.str() << "\n" << std::flush;
                    }
                }
            }
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void rawMouseListener(std::atomic<bool>& stop) {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = rawWndProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"ElecomMxt4drProbeRawInputWnd";
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        std::lock_guard<std::mutex> lock(g_console);
        std::cout << "[RawInput] RegisterClass FAILED " << GetLastError() << "\n";
        return;
    }
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"ELECOM HID Probe", WS_OVERLAPPED,
                                0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (!hwnd) {
        std::lock_guard<std::mutex> lock(g_console);
        std::cout << "[RawInput] CreateWindow FAILED " << GetLastError() << "\n";
        return;
    }
    RAWINPUTDEVICE rid = {};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = hwnd;
    if (RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
        g_rawReady.store(true);
        std::lock_guard<std::mutex> lock(g_console);
        std::cout << "[RawInput] Listening for regular M-XT4DR mouse buttons (1-5).\n";
    } else {
        std::lock_guard<std::mutex> lock(g_console);
        std::cout << "[RawInput] Registration FAILED " << GetLastError() << "\n";
    }
    while (!stop.load()) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(20);
    }
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, instance);
}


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

// Decode the input capabilities from Windows' parsed HID report descriptor.
// The device may have extra physical bits not advertised by these capabilities.
void dumpInputCaps(const std::string& collection, PHIDP_PREPARSED_DATA prep, const HIDP_CAPS& caps) {
    std::cout << "[" << collection << " DESCRIPTOR] InputButtonCaps="
              << caps.NumberInputButtonCaps
              << " InputValueCaps=" << caps.NumberInputValueCaps
              << " InputDataIndices=" << caps.NumberInputDataIndices << "\n";

    if (caps.NumberInputButtonCaps > 0 && caps.NumberInputButtonCaps < 256) {
        USHORT n = caps.NumberInputButtonCaps;
        std::vector<HIDP_BUTTON_CAPS> buttons(n);
        NTSTATUS status = HidP_GetButtonCaps(HidP_Input, buttons.data(), &n, prep);
        if (status == HIDP_STATUS_SUCCESS) {
            for (USHORT i = 0; i < n; ++i) {
                const auto& b = buttons[i];
                std::cout << "[" << collection << " BUTTON] UsagePage=0x"
                          << std::hex << std::uppercase << std::setw(4) << std::setfill('0')
                          << b.UsagePage << std::dec
                          << " ReportID=" << unsigned(b.ReportID)
                          << " LinkCollection=" << b.LinkCollection;
                if (b.IsRange) {
                    std::cout << " UsageMin=" << b.Range.UsageMin
                              << " UsageMax=" << b.Range.UsageMax;
                    if (b.UsagePage == 0x09 && b.Range.UsageMin == 1) {
                        std::cout << "  <<< Windows declares buttons 1.."
                                  << b.Range.UsageMax;
                    }
                } else {
                    std::cout << " Usage=" << b.NotRange.Usage;
                }
                std::cout << "\n";
            }
        } else {
            std::cout << "[" << collection << " DESCRIPTOR] HidP_GetButtonCaps failed: 0x"
                      << std::hex << static_cast<unsigned long>(status) << std::dec << "\n";
        }
    }

    if (caps.NumberInputValueCaps > 0 && caps.NumberInputValueCaps < 256) {
        USHORT n = caps.NumberInputValueCaps;
        std::vector<HIDP_VALUE_CAPS> values(n);
        NTSTATUS status = HidP_GetValueCaps(HidP_Input, values.data(), &n, prep);
        if (status == HIDP_STATUS_SUCCESS) {
            for (USHORT i = 0; i < n; ++i) {
                const auto& v = values[i];
                std::cout << "[" << collection << " VALUE] UsagePage=0x"
                          << std::hex << std::uppercase << std::setw(4) << std::setfill('0')
                          << v.UsagePage << std::dec
                          << " ReportID=" << unsigned(v.ReportID)
                          << " BitSize=" << v.BitSize
                          << " ReportCount=" << v.ReportCount;
                if (v.IsRange) {
                    std::cout << " UsageMin=" << v.Range.UsageMin
                              << " UsageMax=" << v.Range.UsageMax;
                } else {
                    std::cout << " Usage=" << v.NotRange.Usage;
                }
                std::cout << "\n";
            }
        } else {
            std::cout << "[" << collection << " DESCRIPTOR] HidP_GetValueCaps failed: 0x"
                      << std::hex << static_cast<unsigned long>(status) << std::dec << "\n";
        }
    }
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
    std::cout << "ELECOM M-XT4DR HID PROBE  v1.2  [DEVICE READ ONLY]\n"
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
                dumpInputCaps(t.collection, prep, caps);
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
        std::cout << "No HID input interfaces accessible in user mode; Raw Input test will still run.\n";
    }

    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    for (const Target& t : readable) threads.emplace_back(monitor, t, std::ref(stop));
    threads.emplace_back(rawMouseListener, std::ref(stop));

    std::cout << "\nTEST:\n"
              << "  1. Do NOT move the trackball while testing (avoid report spam).\n"
              << "  2. Check [COL01 BUTTON] to see whether Windows declares 5 or 6.\n"
              << "  3. Left/right-click normally: expect [COL01 RawInput] lines.\n"
              << "  4. Press ring-finger Fn button 3 times slowly: look for vendor [COL] lines.\n"
              << "  5. Press a known side button for comparison.\n"
              << "  6. Copy the output, then press ENTER to finish.\n"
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
