# ELECOM M-XT4DR HID probe (READ ONLY)

A standalone Windows x64 console diagnostic for USB HID devices matching ELECOM VID 056E PID 00FD.
It enumerates top-level HID collections, prints the UsagePage/Usage/InputReportByteLength, and attempts
to listen for input reports using documented Windows HID APIs.

The program:
- Does not install any driver, service or startup task.
- Does not change registry or device settings.
- Does not send USB HID feature/output reports or other device commands.
- Does not contact the network or create an output file.
- Does not require administrator permissions by design; inaccessible interfaces are reported.
- Reads input only on collections that Windows allows user-mode applications to open.

Usage:
1. Unzip the GitHub Actions artifact.
2. Run elecom-hid-probe.exe from a Windows terminal (or double-click it).
3. Press the ring-finger button three times slowly, then a known side button.
4. Copy the console output. Press ENTER to stop.
5. If Windows prevents execution on a managed computer, do not bypass company controls.

Interpretation:
- A changing hex report on a vendor-specific collection means user-mode input data is observable.
- "READ DENIED/error 5" commonly occurs with system-managed mouse collections.
- A collection having InputBytes=0 cannot provide input reports through ReadFile.
- NO output does not prove the mouse never transmits the extra button, because the 6th
  button may exist only inside COL01 (which is usually restricted).
- This program cannot inspect the raw USB wire or fix HID descriptors.

Source review is advised before running any custom binary on a managed company computer.
