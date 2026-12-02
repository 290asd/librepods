#include "winbluetooth.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bluetoothapis.h>

#include <QSettings>

namespace WinBluetooth {

static QBluetoothAddress toQt(const BLUETOOTH_ADDRESS &a)
{
    return QBluetoothAddress(quint64(a.ullLong & 0xFFFFFFFFFFFFULL));
}

QList<Device> pairedDevices()
{
    QList<Device> result;

    BLUETOOTH_DEVICE_SEARCH_PARAMS params{};
    params.dwSize = sizeof(params);
    params.fReturnAuthenticated = TRUE;
    params.fReturnRemembered = TRUE;
    params.fReturnConnected = TRUE;
    params.fReturnUnknown = FALSE;
    params.fIssueInquiry = FALSE;
    params.cTimeoutMultiplier = 0;
    params.hRadio = nullptr; // all radios

    BLUETOOTH_DEVICE_INFO info{};
    info.dwSize = sizeof(info);
    HBLUETOOTH_DEVICE_FIND find = BluetoothFindFirstDevice(&params, &info);
    if (!find)
        return result;

    do {
        Device d;
        d.address = toQt(info.Address);
        d.name = QString::fromWCharArray(info.szName);
        d.classOfDevice = info.ulClassofDevice;
        d.connected = info.fConnected != FALSE;
        result << d;
        info.dwSize = sizeof(info);
    } while (BluetoothFindNextDevice(find, &info));

    BluetoothFindDeviceClose(find);
    return result;
}

QList<QBluetoothAddress> connectedDevices()
{
    QList<QBluetoothAddress> result;
    for (const Device &d : pairedDevices())
        if (d.connected)
            result << d.address;
    return result;
}

QString deviceName(const QBluetoothAddress &address)
{
    for (const Device &d : pairedDevices())
        if (d.address == address)
            return d.name;
    return QString();
}

static QString knownAirPodsAddress()
{
    QSettings settings("AirPodsTrayApp", "AirPodsTrayApp");
    return settings.value("DeviceInfo/bluetoothAddress").toString();
}

bool isAirPodsCandidate(const Device &device)
{
    const QString known = knownAirPodsAddress();
    if (!known.isEmpty() && QBluetoothAddress(known) == device.address)
        return true;

    const QString name = device.name;
    if (name.contains(QLatin1String("AirPods"), Qt::CaseInsensitive) ||
        name.contains(QLatin1String("Beats"), Qt::CaseInsensitive) ||
        name.contains(QLatin1String("Powerbeats"), Qt::CaseInsensitive))
        return true;

    return false;
}

bool isAirPodsCandidate(const QBluetoothAddress &address)
{
    for (const Device &d : pairedDevices())
        if (d.address == address)
            return isAirPodsCandidate(d);
    return false;
}

} // namespace WinBluetooth
