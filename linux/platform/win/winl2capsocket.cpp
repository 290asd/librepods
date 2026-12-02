#include "winl2capsocket.h"
#include "logger.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <setupapi.h>
#include <winioctl.h>

#include "../../../windows/driver/lpl2cap_public.h"

#include <QMetaObject>
#include <QMutexLocker>
#include <QStringList>

namespace {

const QBluetoothUuid kAapUuid(QStringLiteral("74ec2172-0bad-4d01-8f77-997b2be0722a"));

QStringList bridgeDevicePaths()
{
    QStringList paths;
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_LIBREPODS_L2CAP, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
        return paths;

    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVINTERFACE_LIBREPODS_L2CAP, i, &ifData); ++i) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifData, nullptr, 0, &needed, nullptr);
        if (needed == 0)
            continue;
        QByteArray buf(int(needed), 0);
        auto *detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(set, &ifData, detail, needed, nullptr, nullptr))
            paths << QString::fromWCharArray(detail->DevicePath);
    }
    SetupDiDestroyDeviceInfoList(set);
    return paths;
}

// Waits for an overlapped operation, giving up when stopEvent is signalled.
// Returns ERROR_SUCCESS / a Win32 error; ERROR_OPERATION_ABORTED when stopped.
DWORD waitOverlapped(HANDLE h, OVERLAPPED *ov, HANDLE stopEvent, DWORD timeoutMs, DWORD *transferred)
{
    HANDLE events[2] = {ov->hEvent, stopEvent};
    DWORD n = stopEvent ? 2 : 1;
    DWORD r = WaitForMultipleObjects(n, events, FALSE, timeoutMs);
    if (r != WAIT_OBJECT_0) {
        CancelIoEx(h, ov);
        GetOverlappedResult(h, ov, transferred, TRUE);
        return r == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED;
    }
    if (!GetOverlappedResult(h, ov, transferred, FALSE))
        return GetLastError();
    return ERROR_SUCCESS;
}

QString winErrorText(DWORD err)
{
    wchar_t *msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, err, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    QString text = msg ? QString::fromWCharArray(msg).trimmed() : QString();
    if (msg)
        LocalFree(msg);
    return QStringLiteral("%1 (%2)").arg(text).arg(err);
}

} // namespace

WinL2capSocket::WinL2capSocket(QBluetoothServiceInfo::Protocol protocol, QObject *parent)
    : QIODevice(parent)
{
    Q_UNUSED(protocol);
}

WinL2capSocket::~WinL2capSocket()
{
    stopWorker();
}

quint16 WinL2capSocket::psmForUuid(const QBluetoothUuid &uuid)
{
    if (uuid == kAapUuid)
        return LPL2CAP_PSM_AAP;
    return 0;
}

bool WinL2capSocket::isDriverAvailable()
{
    return !bridgeDevicePaths().isEmpty();
}

void WinL2capSocket::connectToService(const QBluetoothAddress &address, const QBluetoothUuid &uuid, OpenMode mode)
{
    const quint16 psm = psmForUuid(uuid);
    if (psm == 0) {
        m_peer = address;
        // No SDP client in user mode; only services with a known fixed PSM work.
        QMetaObject::invokeMethod(this, [this, uuid]() {
            fail(QBluetoothSocket::SocketError::ServiceNotFoundError,
                 QStringLiteral("No known L2CAP PSM for service %1 on Windows").arg(uuid.toString()));
        }, Qt::QueuedConnection);
        return;
    }
    connectToService(address, psm, mode);
}

void WinL2capSocket::connectToService(const QBluetoothAddress &address, quint16 psm, OpenMode mode)
{
    Q_UNUSED(mode);
    if (m_state != QBluetoothSocket::SocketState::UnconnectedState) {
        LOG_WARN("WinL2capSocket: connectToService while not unconnected");
        return;
    }
    stopWorker();

    m_peer = address;
    m_error = QBluetoothSocket::SocketError::NoSocketError;
    {
        QMutexLocker lock(&m_mutex);
        m_packets.clear();
        m_frontOffset = 0;
        m_boundary = false;
    }
    setState(QBluetoothSocket::SocketState::ConnectingState);

    m_stopping = false;
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const quint64 addr = address.toUInt64();
    m_worker = std::thread([this, addr, psm]() { run(addr, psm); });
}

void WinL2capSocket::run(quint64 address, quint16 psm)
{
    const HANDLE stopEvent = static_cast<HANDLE>(m_stopEvent);
    const QStringList paths = bridgeDevicePaths();
    if (paths.isEmpty()) {
        QMetaObject::invokeMethod(this, [this]() {
            fail(QBluetoothSocket::SocketError::UnsupportedProtocolError,
                 QStringLiteral("LibrePods L2CAP driver not found. Install it with windows\\installer\\install.ps1."));
        }, Qt::QueuedConnection);
        return;
    }

    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD lastError = ERROR_FILE_NOT_FOUND;
    for (const QString &path : paths) {
        h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            lastError = GetLastError();
            continue;
        }

        LPL2CAP_CONNECT_IN in{};
        in.BtAddress = address;
        in.Psm = psm;
        in.TimeoutMs = 10000;

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        DWORD bytes = 0;
        DWORD err = ERROR_SUCCESS;
        if (!DeviceIoControl(h, IOCTL_LPL2CAP_CONNECT, &in, sizeof(in), nullptr, 0, nullptr, &ov)) {
            err = GetLastError();
            if (err == ERROR_IO_PENDING)
                err = waitOverlapped(h, &ov, stopEvent, 15000, &bytes);
        }
        CloseHandle(ov.hEvent);

        if (err == ERROR_SUCCESS)
            break;

        lastError = err;
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
        if (err == ERROR_OPERATION_ABORTED)
            return; // close() was called
    }

    if (h == INVALID_HANDLE_VALUE) {
        const QString text = winErrorText(lastError);
        QMetaObject::invokeMethod(this, [this, text]() {
            fail(QBluetoothSocket::SocketError::HostNotFoundError,
                 QStringLiteral("L2CAP connect failed: %1").arg(text));
        }, Qt::QueuedConnection);
        return;
    }

    m_handle = h;
    QMetaObject::invokeMethod(this, [this]() {
        QIODevice::open(QIODevice::ReadWrite | QIODevice::Unbuffered);
        setState(QBluetoothSocket::SocketState::ConnectedState);
        emit connected();
    }, Qt::QueuedConnection);

    // Read loop: every completed ReadFile is one L2CAP SDU.
    QByteArray buf(LPL2CAP_MAX_SDU, 0);
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD err = ERROR_SUCCESS;
    while (!m_stopping) {
        ResetEvent(ov.hEvent);
        DWORD got = 0;
        if (!ReadFile(h, buf.data(), DWORD(buf.size()), nullptr, &ov)) {
            err = GetLastError();
            if (err != ERROR_IO_PENDING)
                break;
            err = waitOverlapped(h, &ov, stopEvent, INFINITE, &got);
            if (err != ERROR_SUCCESS)
                break;
        } else {
            GetOverlappedResult(h, &ov, &got, FALSE);
        }
        if (got == 0)
            continue;

        {
            QMutexLocker lock(&m_mutex);
            m_packets.enqueue(QByteArray(buf.constData(), int(got)));
        }
        QMetaObject::invokeMethod(this, [this]() { emit readyRead(); }, Qt::QueuedConnection);
    }
    CloseHandle(ov.hEvent);

    if (!m_stopping) {
        const QString text = winErrorText(err);
        QMetaObject::invokeMethod(this, [this, text]() {
            LOG_INFO("L2CAP channel closed: " << text);
            setErrorString(text);
            QIODevice::close();
            setState(QBluetoothSocket::SocketState::UnconnectedState);
            m_error = QBluetoothSocket::SocketError::RemoteHostClosedError;
            emit disconnected();
        }, Qt::QueuedConnection);
    }
}

void WinL2capSocket::stopWorker()
{
    m_stopping = true;
    if (m_stopEvent)
        SetEvent(static_cast<HANDLE>(m_stopEvent));
    if (m_worker.joinable())
        m_worker.join();
    if (m_handle) {
        CloseHandle(static_cast<HANDLE>(m_handle)); // closes the L2CAP channel
        m_handle = nullptr;
    }
    if (m_stopEvent) {
        CloseHandle(static_cast<HANDLE>(m_stopEvent));
        m_stopEvent = nullptr;
    }
}

void WinL2capSocket::close()
{
    const bool wasConnected = m_state == QBluetoothSocket::SocketState::ConnectedState;
    if (m_state != QBluetoothSocket::SocketState::UnconnectedState)
        setState(QBluetoothSocket::SocketState::ClosingState);
    stopWorker();
    if (isOpen()) {
        emit aboutToClose();
        QIODevice::close();
    }
    setState(QBluetoothSocket::SocketState::UnconnectedState);
    if (wasConnected)
        emit disconnected();
}

qint64 WinL2capSocket::bytesAvailable() const
{
    QMutexLocker lock(&m_mutex);
    if (m_packets.isEmpty())
        return QIODevice::bytesAvailable();
    return m_packets.head().size() - m_frontOffset + QIODevice::bytesAvailable();
}

QByteArray WinL2capSocket::readAll()
{
    QMutexLocker lock(&m_mutex);
    m_boundary = false;
    if (m_packets.isEmpty())
        return QByteArray();
    QByteArray packet = m_packets.dequeue();
    if (m_frontOffset > 0)
        packet.remove(0, m_frontOffset);
    m_frontOffset = 0;
    return packet;
}

qint64 WinL2capSocket::readData(char *data, qint64 maxSize)
{
    QMutexLocker lock(&m_mutex);
    if (m_boundary || m_packets.isEmpty()) {
        m_boundary = false; // end of this SDU: make readAll() stop here
        return 0;
    }
    const QByteArray &front = m_packets.head();
    const qint64 n = qMin<qint64>(maxSize, front.size() - m_frontOffset);
    memcpy(data, front.constData() + m_frontOffset, size_t(n));
    m_frontOffset += n;
    if (m_frontOffset >= front.size()) {
        m_packets.dequeue();
        m_frontOffset = 0;
        m_boundary = true;
    }
    return n;
}

qint64 WinL2capSocket::writeData(const char *data, qint64 size)
{
    const HANDLE h = static_cast<HANDLE>(m_handle);
    if (!h || m_state != QBluetoothSocket::SocketState::ConnectedState) {
        setErrorString(QStringLiteral("Socket not connected"));
        return -1;
    }
    if (size > LPL2CAP_MAX_SDU) {
        setErrorString(QStringLiteral("Packet larger than the L2CAP bridge maximum"));
        return -1;
    }

    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD written = 0;
    DWORD err = ERROR_SUCCESS;
    if (!WriteFile(h, data, DWORD(size), nullptr, &ov)) {
        err = GetLastError();
        if (err == ERROR_IO_PENDING)
            err = waitOverlapped(h, &ov, nullptr, 6000, &written);
    } else {
        GetOverlappedResult(h, &ov, &written, FALSE);
    }
    CloseHandle(ov.hEvent);

    if (err != ERROR_SUCCESS) {
        setErrorString(winErrorText(err));
        LOG_ERROR("L2CAP write failed: " << errorString());
        return -1;
    }
    return qint64(written);
}

void WinL2capSocket::setState(QBluetoothSocket::SocketState state)
{
    if (m_state == state)
        return;
    m_state = state;
    emit stateChanged(state);
}

void WinL2capSocket::fail(QBluetoothSocket::SocketError error, const QString &message)
{
    LOG_ERROR("WinL2capSocket: " << message);
    stopWorker();
    m_error = error;
    setErrorString(message);
    setState(QBluetoothSocket::SocketState::UnconnectedState);
    emit errorOccurred(error);
}
