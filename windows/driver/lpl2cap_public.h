/*
 * LibrePods L2CAP bridge - interface shared by the kernel driver and user mode.
 *
 * Windows does not expose L2CAP sockets to user mode. This driver is a
 * Bluetooth profile driver that opens an L2CAP channel on behalf of an
 * application and relays SDUs:
 *
 *   1. CreateFile() on the device interface GUID_DEVINTERFACE_LIBREPODS_L2CAP
 *   2. DeviceIoControl(IOCTL_LPL2CAP_CONNECT, LPL2CAP_CONNECT_IN)
 *   3. ReadFile()  -> one received L2CAP SDU per completed read
 *      WriteFile() -> one L2CAP SDU sent
 *   4. CloseHandle() closes the channel.
 *
 * Every handle owns at most one channel. When the remote side disconnects,
 * pending and later reads fail with ERROR_DEVICE_NOT_CONNECTED.
 */
#pragma once

/* {1b3f7a55-7f43-4a8e-9b4d-2c6a1f0e5a11} */
DEFINE_GUID(GUID_DEVINTERFACE_LIBREPODS_L2CAP,
    0x1b3f7a55, 0x7f43, 0x4a8e, 0x9b, 0x4d, 0x2c, 0x6a, 0x1f, 0x0e, 0x5a, 0x11);

/*
 * Local Bluetooth service registered with BluetoothSetLocalServiceInfo().
 * BTHENUM creates a PDO with hardware ID BTHENUM\{this guid} for it, and
 * the INF binds the driver to that PDO.
 * {4c1b9a2e-3d5f-4e8a-a1b7-0f2d6c8e9b33}
 */
DEFINE_GUID(GUID_LIBREPODS_LOCAL_SERVICE,
    0x4c1b9a2e, 0x3d5f, 0x4e8a, 0xa1, 0xb7, 0x0f, 0x2d, 0x6c, 0x8e, 0x9b, 0x33);

#define LPL2CAP_DEVICE_TYPE 0x8A21

#define IOCTL_LPL2CAP_CONNECT \
    CTL_CODE(LPL2CAP_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_LPL2CAP_GET_INFO \
    CTL_CODE(LPL2CAP_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS)

#define LPL2CAP_PSM_AAP 0x1001

#define LPL2CAP_MAX_SDU 4096

#include <pshpack1.h>
typedef struct _LPL2CAP_CONNECT_IN {
    unsigned __int64 BtAddress;   /* 48-bit address, 0x0000AABBCCDDEEFF */
    unsigned short   Psm;
    unsigned short   Reserved;
    unsigned long    TimeoutMs;   /* 0 = driver default */
} LPL2CAP_CONNECT_IN;

typedef struct _LPL2CAP_INFO {
    unsigned long    Version;     /* LPL2CAP_INTERFACE_VERSION */
    unsigned long    Connected;   /* 1 when this handle has an open channel */
    unsigned __int64 BtAddress;
    unsigned short   OutMtu;
    unsigned short   InMtu;
} LPL2CAP_INFO;
#include <poppack.h>

#define LPL2CAP_INTERFACE_VERSION 1
