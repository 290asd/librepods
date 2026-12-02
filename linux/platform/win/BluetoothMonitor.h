// Windows replacement for the BlueZ D-Bus BluetoothMonitor: polls the
// Win32 Bluetooth API for AirPods connecting and disconnecting.
#pragma once

#include <QObject>
#include <QSet>
#include <QHash>
#include <QTimer>

class BluetoothMonitor : public QObject
{
    Q_OBJECT
public:
    explicit BluetoothMonitor(QObject *parent = nullptr);

    bool checkAlreadyConnectedDevices();

signals:
    void deviceConnected(const QString &macAddress, const QString &deviceName);
    void deviceDisconnected(const QString &macAddress, const QString &deviceName);

private:
    void poll();

    QTimer m_timer;
    QHash<QString, QString> m_connected; // address -> name
    bool m_initialized = false;
};
