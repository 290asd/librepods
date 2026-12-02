// Windows MediaController: same interface as media/mediacontroller.h, but
// uses the Global System Media Transport Controls (WinRT) to pause/resume
// players and Core Audio (WASAPI endpoint volume) instead of MPRIS/PulseAudio.
#ifndef MEDIACONTROLLER_H
#define MEDIACONTROLLER_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <memory>

class EarDetection;

class MediaController : public QObject
{
  Q_OBJECT
public:
  enum MediaState
  {
    Playing,
    Paused,
    Stopped
  };
  Q_ENUM(MediaState)
  enum EarDetectionBehavior
  {
    PauseWhenOneRemoved,
    PauseWhenBothRemoved,
    Disabled
  };
  Q_ENUM(EarDetectionBehavior)

  explicit MediaController(QObject *parent = nullptr);
  ~MediaController() override;

  void handleEarDetection(EarDetection *);
  void followMediaChanges();
  bool isActiveOutputDeviceAirPods();
  void handleConversationalAwareness(const QByteArray &data);
  // Windows switches A2DP/HFP itself; kept for interface compatibility.
  void activateA2dpProfile() {}
  void removeAudioOutputDevice() {}
  void setConnectedDeviceMacAddress(const QString &macAddress);

  void setEarDetectionBehavior(EarDetectionBehavior behavior);
  inline EarDetectionBehavior getEarDetectionBehavior() const { return earDetectionBehavior; }

  void play();
  void pause();
  MediaState getCurrentMediaState() const;

Q_SIGNALS:
  void mediaStateChanged(MediaState state);

private:
  QString defaultRenderEndpointName() const;
  int defaultEndpointVolume() const;            // 0..100, -1 on error
  bool setDefaultEndpointVolume(int percent) const;

  struct Gsmtc;                                 // WinRT state, hidden from Qt headers
  std::shared_ptr<Gsmtc> m_gsmtc;   // shared with detached worker threads

  QStringList pausedByAppSessions;              // SourceAppUserModelIds we paused
  int initialVolume = -1;
  QString connectedDeviceName;
  EarDetectionBehavior earDetectionBehavior = PauseWhenOneRemoved;
};

#endif // MEDIACONTROLLER_H
