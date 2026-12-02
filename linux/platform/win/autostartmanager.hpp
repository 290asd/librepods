// Windows replacement for the XDG autostart manager: uses the per-user Run key.
#pragma once

#include <QObject>
#include <QSettings>
#include <QCoreApplication>
#include <QDir>

class AutoStartManager : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool autoStartEnabled READ autoStartEnabled WRITE setAutoStartEnabled NOTIFY autoStartEnabledChanged)

public:
    explicit AutoStartManager(QObject *parent = nullptr)
        : QObject(parent),
          m_run(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"),
                QSettings::NativeFormat)
    {
    }

    bool autoStartEnabled() const { return m_run.contains(valueName()); }

    void setAutoStartEnabled(bool enabled)
    {
        if (autoStartEnabled() == enabled)
            return;
        if (enabled) {
            const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
            m_run.setValue(valueName(), QStringLiteral("\"%1\" --hide").arg(exe));
        } else {
            m_run.remove(valueName());
        }
        m_run.sync();
        emit autoStartEnabledChanged(enabled);
    }

signals:
    void autoStartEnabledChanged(bool enabled);

private:
    static QString valueName() { return QStringLiteral("LibrePods"); }
    QSettings m_run;
};
