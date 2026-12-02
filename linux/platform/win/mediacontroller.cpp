#include "mediacontroller.h"
#include "winbluetooth.h"
#include "logger.h"
#include "eardetection.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <propidl.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#include <QBluetoothAddress>
#include <QMetaObject>
#include <QPointer>

#include <atomic>
#include <mutex>
#include <thread>

using namespace winrt;
using namespace winrt::Windows::Media::Control;

// All WinRT calls run on MTA worker threads: blocking .get() is not allowed
// on Qt's STA GUI thread.
struct MediaController::Gsmtc
{
  std::mutex mutex;
  GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
  GlobalSystemMediaTransportControlsSession current{nullptr};
  event_token currentChangedToken{};
  event_token playbackChangedToken{};
  std::atomic<int> lastState{-1};

  GlobalSystemMediaTransportControlsSessionManager get()
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!manager)
      manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
    return manager;
  }
};

template <typename F>
static void runMta(F &&f)
{
  std::thread([f = std::forward<F>(f)]() mutable {
    try
    {
      init_apartment(apartment_type::multi_threaded);
      f();
    }
    catch (const hresult_error &e)
    {
      LOG_ERROR("WinRT media call failed: " << QString::fromWCharArray(e.message().c_str()));
    }
    catch (...)
    {
      LOG_ERROR("WinRT media call failed");
    }
  }).detach();
}

static MediaController::MediaState toState(GlobalSystemMediaTransportControlsSessionPlaybackStatus s)
{
  switch (s)
  {
  case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing:
    return MediaController::Playing;
  case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused:
    return MediaController::Paused;
  default:
    return MediaController::Stopped;
  }
}

MediaController::MediaController(QObject *parent) : QObject(parent), m_gsmtc(std::make_shared<Gsmtc>()) {}

MediaController::~MediaController()
{
  std::lock_guard<std::mutex> lock(m_gsmtc->mutex);
  try
  {
    if (m_gsmtc->current && m_gsmtc->playbackChangedToken)
      m_gsmtc->current.PlaybackInfoChanged(m_gsmtc->playbackChangedToken);
    if (m_gsmtc->manager && m_gsmtc->currentChangedToken)
      m_gsmtc->manager.CurrentSessionChanged(m_gsmtc->currentChangedToken);
  }
  catch (...)
  {
  }
}

void MediaController::handleEarDetection(EarDetection *earDetection)
{
  if (earDetectionBehavior == Disabled)
  {
    LOG_DEBUG("Ear detection is disabled, ignoring status");
    return;
  }

  bool primaryInEar = earDetection->isPrimaryInEar();
  bool secondaryInEar = earDetection->isSecondaryInEar();

  bool shouldPause = false;
  bool shouldResume = false;
  if (earDetectionBehavior == PauseWhenOneRemoved)
  {
    shouldPause = !primaryInEar || !secondaryInEar;
    shouldResume = primaryInEar && secondaryInEar;
  }
  else if (earDetectionBehavior == PauseWhenBothRemoved)
  {
    shouldPause = !primaryInEar && !secondaryInEar;
    shouldResume = primaryInEar || secondaryInEar;
  }

  const bool airPodsActive = isActiveOutputDeviceAirPods();
  LOG_DEBUG("Ear detection: primary=" << primaryInEar << " secondary=" << secondaryInEar
                                      << " airPodsActive=" << airPodsActive);

  if (shouldPause && airPodsActive)
    pause();
  else if (shouldResume && airPodsActive)
    play();
}

void MediaController::setEarDetectionBehavior(EarDetectionBehavior behavior)
{
  earDetectionBehavior = behavior;
  LOG_INFO("Set ear detection behavior to: " << behavior);
}

void MediaController::followMediaChanges()
{
  std::shared_ptr<Gsmtc> g = m_gsmtc;
  QPointer<MediaController> self(this);

  auto publish = [g, self](GlobalSystemMediaTransportControlsSession const &session) {
    if (!session)
      return;
    const int state = int(toState(session.GetPlaybackInfo().PlaybackStatus()));
    if (g->lastState.exchange(state) == state)
      return;
    QMetaObject::invokeMethod(self, [self, state]() {
      if (self)
        emit self->mediaStateChanged(MediaState(state));
    }, Qt::QueuedConnection);
  };

  runMta([g, publish]() {
    auto manager = g->get();

    auto watchCurrent = [g, publish](GlobalSystemMediaTransportControlsSessionManager const &m) {
      std::lock_guard<std::mutex> lock(g->mutex);
      if (g->current && g->playbackChangedToken)
        g->current.PlaybackInfoChanged(g->playbackChangedToken);
      g->current = m.GetCurrentSession();
      g->playbackChangedToken = {};
      if (g->current)
      {
        g->playbackChangedToken = g->current.PlaybackInfoChanged(
            [publish](GlobalSystemMediaTransportControlsSession const &s,
                      PlaybackInfoChangedEventArgs const &) { publish(s); });
        publish(g->current);
      }
    };

    watchCurrent(manager);
    std::lock_guard<std::mutex> lock(g->mutex);
    g->currentChangedToken = manager.CurrentSessionChanged(
        [watchCurrent](GlobalSystemMediaTransportControlsSessionManager const &m,
                       CurrentSessionChangedEventArgs const &) { watchCurrent(m); });
  });
}

void MediaController::pause()
{
  std::shared_ptr<Gsmtc> g = m_gsmtc;
  QPointer<MediaController> self(this);
  runMta([g, self]() {
    QStringList paused;
    for (auto const &session : g->get().GetSessions())
    {
      if (session.GetPlaybackInfo().PlaybackStatus() != GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
        continue;
      if (session.TryPauseAsync().get())
      {
        const QString id = QString::fromWCharArray(session.SourceAppUserModelId().c_str());
        LOG_INFO("Paused playback for: " << id);
        paused << id;
      }
    }
    QMetaObject::invokeMethod(self, [self, paused]() {
      if (self)
        self->pausedByAppSessions = paused;
    }, Qt::QueuedConnection);
  });
}

void MediaController::play()
{
  const QStringList toResume = pausedByAppSessions;
  pausedByAppSessions.clear();
  if (toResume.isEmpty())
  {
    LOG_INFO("No sessions to resume");
    return;
  }

  std::shared_ptr<Gsmtc> g = m_gsmtc;
  runMta([g, toResume]() {
    for (auto const &session : g->get().GetSessions())
    {
      const QString id = QString::fromWCharArray(session.SourceAppUserModelId().c_str());
      if (toResume.contains(id) && session.TryPlayAsync().get())
        LOG_INFO("Resumed playback for: " << id);
    }
  });
}

MediaController::MediaState MediaController::getCurrentMediaState() const
{
  const int state = m_gsmtc->lastState.load();
  return state < 0 ? Stopped : MediaState(state);
}

void MediaController::setConnectedDeviceMacAddress(const QString &macAddress)
{
  QString address = macAddress;
  address.replace('_', ':');
  const QString name = WinBluetooth::deviceName(QBluetoothAddress(address));
  if (!name.isEmpty())
    connectedDeviceName = name;
  LOG_INFO("AirPods audio device name: " << connectedDeviceName);
}

// ---------------------------------------------------------------------------
// Core Audio helpers (GUI thread; Qt has initialised COM there)

template <typename T>
struct ComPtr
{
  T *p = nullptr;
  ~ComPtr() { if (p) p->Release(); }
  T **operator&() { return &p; }
  T *operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};

static bool defaultRenderDevice(ComPtr<IMMDevice> &device)
{
  ComPtr<IMMDeviceEnumerator> enumerator;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator))))
    return false;
  return SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device));
}

QString MediaController::defaultRenderEndpointName() const
{
  ComPtr<IMMDevice> device;
  if (!defaultRenderDevice(device))
    return QString();

  ComPtr<IPropertyStore> props;
  if (FAILED(device->OpenPropertyStore(STGM_READ, &props)))
    return QString();

  PROPVARIANT value;
  PropVariantInit(&value);
  QString name;
  // PKEY_Device_FriendlyName
  static const PROPERTYKEY kFriendlyName = {
      {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
  if (SUCCEEDED(props->GetValue(kFriendlyName, &value)) && value.vt == VT_LPWSTR)
    name = QString::fromWCharArray(value.pwszVal);
  PropVariantClear(&value);
  return name;
}

bool MediaController::isActiveOutputDeviceAirPods()
{
  const QString endpoint = defaultRenderEndpointName();
  LOG_DEBUG("Default audio endpoint: " << endpoint);
  if (connectedDeviceName.isEmpty())
    return endpoint.contains(QLatin1String("AirPods"), Qt::CaseInsensitive);
  // Windows names endpoints like "Headphones (Julius's AirPods Pro)".
  return endpoint.contains(connectedDeviceName, Qt::CaseInsensitive);
}

int MediaController::defaultEndpointVolume() const
{
  ComPtr<IMMDevice> device;
  if (!defaultRenderDevice(device))
    return -1;
  ComPtr<IAudioEndpointVolume> volume;
  if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void **>(&volume))))
    return -1;
  float level = 0.f;
  if (FAILED(volume->GetMasterVolumeLevelScalar(&level)))
    return -1;
  return int(level * 100.f + 0.5f);
}

bool MediaController::setDefaultEndpointVolume(int percent) const
{
  ComPtr<IMMDevice> device;
  if (!defaultRenderDevice(device))
    return false;
  ComPtr<IAudioEndpointVolume> volume;
  if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void **>(&volume))))
    return false;
  return SUCCEEDED(volume->SetMasterVolumeLevelScalar(qBound(0, percent, 100) / 100.f, nullptr));
}

void MediaController::handleConversationalAwareness(const QByteArray &data)
{
  if (data.size() < 10)
  {
    LOG_ERROR("Invalid conversational awareness packet");
    return;
  }

  const uint8_t flag = uint8_t(data[9]);
  switch (flag)
  {
  case 0x01:
    LOG_INFO("Conversational awareness event: voice detected");
    if (initialVolume == -1 && isActiveOutputDeviceAirPods())
      initialVolume = defaultEndpointVolume();
    if (initialVolume != -1)
    {
      const int target = int(initialVolume * 0.20);
      setDefaultEndpointVolume(target);
      LOG_INFO("Volume lowered to " << target << "%");
    }
    break;
  case 0x08:
    LOG_INFO("Conversational awareness disabled");
    initialVolume = -1;
    break;
  case 0x09:
    LOG_INFO("Conversational awareness enabled");
    break;
  default:
    LOG_INFO("Conversational awareness event: voice ended");
    if (initialVolume != -1 && isActiveOutputDeviceAirPods())
    {
      setDefaultEndpointVolume(initialVolume);
      LOG_INFO("Volume restored to " << initialVolume << "%");
      initialVolume = -1;
    }
    break;
  }
}
