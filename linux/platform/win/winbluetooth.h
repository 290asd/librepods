// Classic Bluetooth helpers for Windows (Win32 Bluetooth API).
#pragma once

#include <QBluetoothAddress>
#include <QList>
#include <QString>

namespace WinBluetooth {

struct Device {
    QBluetoothAddress address;
    QString name;
    quint32 classOfDevice = 0;
    bool connected = false;
};

// Paired (remembered) devices; connected ones have `connected` set.
QList<Device> pairedDevices();
QList<QBluetoothAddress> connectedDevices();
QString deviceName(const QBluetoothAddress &address);

// Windows exposes no SDP UUID list for classic devices without a profile
// driver, so AirPods are recognised by name, by the address LibrePods saw
// last time, or by an audio class of device with an Apple-style name.
bool isAirPodsCandidate(const Device &device);
bool isAirPodsCandidate(const QBluetoothAddress &address);

} // namespace WinBluetooth
