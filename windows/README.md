# LibrePods for Windows

The Windows port reuses the Qt app from `linux/` and adds two pieces that
Windows needs:

| Piece | Where | Why |
| --- | --- | --- |
| `lpl2cap.sys` – L2CAP bridge driver (KMDF) | `windows/driver` | Windows has no user-mode L2CAP sockets; AirPods talk AAP over L2CAP PSM `0x1001`. The driver opens the channel with Bluetooth BRBs and passes packets to the app through `ReadFile`/`WriteFile`. |
| `lpsetup.exe` | `windows/setup` | Registers a local Bluetooth service. Windows then creates the device node the driver binds to. |
| Platform layer | `linux/platform/win` | Replaces BlueZ/D-Bus, PulseAudio/MPRIS, logind and XDG autostart with Win32 Bluetooth polling, WinRT media sessions + WASAPI volume, power notifications and the `Run` registry key. |

Audio keeps going through the normal Windows Bluetooth stack. Only the
control channel goes through the driver.

## Install

1. Download the `librepods-windows-x64` artifact from the *Windows build*
   workflow and extract it.
2. The driver is **test-signed**. To load it, Windows must run in test-signing
   mode, which requires **Secure Boot off** in the UEFI settings.
3. In an elevated PowerShell in the extracted folder:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install.ps1
   ```

   The first run turns on test signing and asks you to reboot. After the
   reboot, run the script again. It trusts the test certificate, installs the
   driver and registers the service.
4. Pair the AirPods in Windows Settings, then start **LibrePods** from the Start menu.

Check the driver with `lpsetup status`. Remove everything with
`uninstall.ps1`. To turn test mode off afterwards, run
`bcdedit /set testsigning off`.

## Feature status on Windows

| Feature | Status |
| --- | --- |
| Listening mode, conversational awareness, rename, one-bud ANC | via AAP – needs the driver |
| Battery, ear detection (AAP) | via AAP – needs the driver |
| Battery / ear status from BLE advertisements | Qt Bluetooth LE (works without the driver once the keys are known) |
| Pause/resume on ear removal | Windows media sessions (GSMTC) |
| Volume ducking for conversational awareness | default render endpoint volume |
| A2DP/HFP profile switching | handled by Windows, no-op |
| Cross-device (Android relay) | not available: needs an SDP lookup for a dynamic PSM |
| Forced connect/disconnect of audio | not available |

## How AirPods are detected

Windows reports no SDP service list for classic devices that have no
profile driver. A connected device is treated as AirPods when:

- its name contains *AirPods* or *Beats*, or
- it is the device LibrePods last connected to (`DeviceInfo/bluetoothAddress`).

After that, the L2CAP connection to PSM `0x1001` confirms it.

## Building

CI (`.github/workflows/ci-windows.yml`) runs on `windows-2022`. It uses MSVC,
the WDK and Qt 6.8:

```powershell
msbuild windows\driver\lpl2cap.vcxproj /p:Configuration=Release /p:Platform=x64
cl windows\setup\lpsetup.c /Fe:lpsetup.exe
cmake -S linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Driver interface

See `windows/driver/lpl2cap_public.h`. Each open handle owns one channel:
`IOCTL_LPL2CAP_CONNECT` (address + PSM), then each `ReadFile` returns one
SDU and each `WriteFile` sends one. Closing the handle closes the channel.
