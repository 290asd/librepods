#include "BluetoothMonitor.h"
#include "winbluetooth.h"
#include "logger.h"

BluetoothMonitor::BluetoothMonitor(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(2000);
    connect(&m_timer, &QTimer::timeout, this, &BluetoothMonitor::poll);
    m_timer.start();
}

void BluetoothMonitor::poll()
{
    QHash<QString, QString> now;
    for (const WinBluetooth::Device &d : WinBluetooth::pairedDevices()) {
        if (d.connected && WinBluetooth::isAirPodsCandidate(d))
            now.insert(d.address.toString(), d.name);
    }

    if (m_initialized) {
        for (auto it = now.cbegin(); it != now.cend(); ++it) {
            if (!m_connected.contains(it.key())) {
                LOG_INFO("Bluetooth device connected: " << it.value() << " " << it.key());
                emit deviceConnected(it.key(), it.value());
            }
        }
        for (auto it = m_connected.cbegin(); it != m_connected.cend(); ++it) {
            if (!now.contains(it.key())) {
                LOG_INFO("Bluetooth device disconnected: " << it.value() << " " << it.key());
                emit deviceDisconnected(it.key(), it.value());
            }
        }
    }
    m_connected = now;
    m_initialized = true;
}

bool BluetoothMonitor::checkAlreadyConnectedDevices()
{
    bool found = false;
    m_connected.clear();
    for (const WinBluetooth::Device &d : WinBluetooth::pairedDevices()) {
        if (d.connected && WinBluetooth::isAirPodsCandidate(d)) {
            m_connected.insert(d.address.toString(), d.name);
            emit deviceConnected(d.address.toString(), d.name);
            found = true;
        }
    }
    m_initialized = true;
    return found;
}
