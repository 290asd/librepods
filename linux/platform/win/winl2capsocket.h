// L2CAP client socket for Windows, backed by the LibrePods L2CAP bridge
// driver (windows/driver). Mirrors the subset of the QBluetoothSocket API that
// main.cpp uses, so it can be swapped in with a type alias.
#pragma once

#include <QIODevice>
#include <QBluetoothAddress>
#include <QBluetoothSocket>
#include <QBluetoothServiceInfo>
#include <QBluetoothUuid>
#include <QByteArray>
#include <QMutex>
#include <QQueue>

#include <atomic>
#include <thread>

class WinL2capSocket : public QIODevice
{
    Q_OBJECT
public:
    explicit WinL2capSocket(QBluetoothServiceInfo::Protocol protocol = QBluetoothServiceInfo::L2capProtocol,
                            QObject *parent = nullptr);
    ~WinL2capSocket() override;

    // Opens a channel to the PSM that belongs to `uuid` (the AirPods AAP
    // service is PSM 0x1001). Asynchronous: emits connected() or errorOccurred().
    void connectToService(const QBluetoothAddress &address, const QBluetoothUuid &uuid,
                          OpenMode mode = ReadWrite);
    void connectToService(const QBluetoothAddress &address, quint16 psm, OpenMode mode = ReadWrite);

    QBluetoothSocket::SocketState state() const { return m_state; }
    QBluetoothSocket::SocketError error() const { return m_error; }
    QBluetoothAddress peerAddress() const { return m_peer; }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override;
    void close() override;
    void abort() { close(); }

    // Returns exactly one received L2CAP SDU (or an empty array). Hides
    // QIODevice::readAll() so callers keep packet boundaries.
    QByteArray readAll();

    // Maps known service UUIDs to their fixed PSMs; 0 if unknown.
    static quint16 psmForUuid(const QBluetoothUuid &uuid);
    // True when the bridge driver's device interface is present.
    static bool isDriverAvailable();

signals:
    void connected();
    void disconnected();
    void errorOccurred(QBluetoothSocket::SocketError error);
    void stateChanged(QBluetoothSocket::SocketState state);

protected:
    qint64 readData(char *data, qint64 maxSize) override;
    qint64 writeData(const char *data, qint64 size) override;

private:
    void run(quint64 address, quint16 psm);
    void setState(QBluetoothSocket::SocketState state);
    void fail(QBluetoothSocket::SocketError error, const QString &message);
    void stopWorker();

    QBluetoothSocket::SocketState m_state = QBluetoothSocket::SocketState::UnconnectedState;
    QBluetoothSocket::SocketError m_error = QBluetoothSocket::SocketError::NoSocketError;
    QBluetoothAddress m_peer;

    // One received SDU per queue entry; readAll() returns at most one SDU so
    // packet boundaries survive like with a SOCK_SEQPACKET socket on Linux.
    mutable QMutex m_mutex;
    QQueue<QByteArray> m_packets;
    qsizetype m_frontOffset = 0;
    bool m_boundary = false;

    void *m_handle = nullptr;       // HANDLE, owned by the worker while it runs
    void *m_stopEvent = nullptr;    // HANDLE
    std::thread m_worker;
    std::atomic<bool> m_stopping{false};
};
