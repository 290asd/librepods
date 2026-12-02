/*
 * lpsetup - registers/unregisters the LibrePods local Bluetooth service.
 *
 * BTHENUM creates a device node BTHENUM\{GUID_LIBREPODS_LOCAL_SERVICE} for
 * the registered service; lpl2cap.inf binds the L2CAP bridge driver to it.
 * The registration is persistent, so this only needs to run once (as admin).
 *
 *   lpsetup install     register the service on the first radio
 *   lpsetup uninstall   remove it
 *   lpsetup status      print whether the bridge device can be opened
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <bluetoothapis.h>
#include <setupapi.h>
#include <stdio.h>

#include "../driver/lpl2cap_public.h"

#pragma comment(lib, "bthprops.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "advapi32.lib")

static BOOL EnableLoadDriverPrivilege(void)
{
    HANDLE token;
    TOKEN_PRIVILEGES tp;
    BOOL ok;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return FALSE;

    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    ok = LookupPrivilegeValueW(NULL, SE_LOAD_DRIVER_NAME, &tp.Privileges[0].Luid) &&
         AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), NULL, NULL) &&
         GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}

static int SetService(BOOL enable)
{
    BLUETOOTH_LOCAL_SERVICE_INFO info;
    DWORD err;

    if (!EnableLoadDriverPrivilege()) {
        fprintf(stderr, "SeLoadDriverPrivilege not available - run as administrator.\n");
        return 1;
    }

    ZeroMemory(&info, sizeof(info));
    info.Enabled = enable;
    wcscpy_s(info.szName, BLUETOOTH_MAX_SERVICE_NAME_SIZE, L"LibrePods");
    wcscpy_s(info.szDeviceString, BLUETOOTH_DEVICE_NAME_SIZE, L"LibrePods L2CAP Bridge");

    err = BluetoothSetLocalServiceInfo(NULL, &GUID_LIBREPODS_LOCAL_SERVICE, 0, &info);
    if (err != ERROR_SUCCESS) {
        fprintf(stderr, "BluetoothSetLocalServiceInfo failed: %lu\n", err);
        return 1;
    }
    printf("LibrePods local service %s.\n", enable ? "registered" : "removed");
    return 0;
}

static int Status(void)
{
    HDEVINFO set;
    SP_DEVICE_INTERFACE_DATA ifData;
    DWORD i, count = 0;

    set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_LIBREPODS_L2CAP, NULL, NULL,
                               DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "SetupDiGetClassDevs failed: %lu\n", GetLastError());
        return 1;
    }

    ifData.cbSize = sizeof(ifData);
    for (i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &GUID_DEVINTERFACE_LIBREPODS_L2CAP, i, &ifData); i++) {
        BYTE buf[1024];
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)buf;
        HANDLE h;

        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifData, detail, sizeof(buf), NULL, NULL))
            continue;

        h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            wprintf(L"  %ls: cannot open (%lu)\n", detail->DevicePath, GetLastError());
        } else {
            wprintf(L"  %ls: OK\n", detail->DevicePath);
            CloseHandle(h);
        }
        count++;
    }
    SetupDiDestroyDeviceInfoList(set);

    if (count == 0) {
        printf("No LibrePods L2CAP bridge device found. Is the driver installed and\n"
               "'lpsetup install' run? Is Bluetooth on?\n");
        return 2;
    }
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc >= 2 && _wcsicmp(argv[1], L"install") == 0)
        return SetService(TRUE);
    if (argc >= 2 && _wcsicmp(argv[1], L"uninstall") == 0)
        return SetService(FALSE);
    if (argc >= 2 && _wcsicmp(argv[1], L"status") == 0)
        return Status();

    fprintf(stderr, "usage: lpsetup install | uninstall | status\n");
    return 1;
}
