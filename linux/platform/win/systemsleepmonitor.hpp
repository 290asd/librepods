// Windows replacement for the logind-based SystemSleepMonitor.
#pragma once

#include <QObject>
#include <QMetaObject>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <powrprof.h>

class SystemSleepMonitor : public QObject
{
    Q_OBJECT
public:
    explicit SystemSleepMonitor(QObject *parent = nullptr) : QObject(parent)
    {
        m_params.Callback = &SystemSleepMonitor::callback;
        m_params.Context = this;
        PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &m_params, &m_handle);
    }

    ~SystemSleepMonitor() override
    {
        if (m_handle)
            PowerUnregisterSuspendResumeNotification(m_handle);
    }

signals:
    void systemGoingToSleep();
    void systemWakingUp();

private:
    static ULONG CALLBACK callback(PVOID context, ULONG type, PVOID)
    {
        auto *self = static_cast<SystemSleepMonitor *>(context);
        if (type == PBT_APMSUSPEND)
            QMetaObject::invokeMethod(self, [self]() { emit self->systemGoingToSleep(); }, Qt::QueuedConnection);
        else if (type == PBT_APMRESUMEAUTOMATIC)
            QMetaObject::invokeMethod(self, [self]() { emit self->systemWakingUp(); }, Qt::QueuedConnection);
        return 0;
    }

    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS m_params{};
    HPOWERNOTIFY m_handle = nullptr;
};
