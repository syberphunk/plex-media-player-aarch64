#include "XrComponent.h"

#include <QDir>
#include <cmath>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QTimer>

#include "QsLog.h"
#include "XrHost.h"
#include "input/InputComponent.h"
#include "XrPresenter.h"
#include "XrSupport.h"
#include "settings/SettingsComponent.h"
#include "shared/Paths.h"
#include "StereoShift.h"

namespace
{
  const char* const kSection = "video";
  const char* const kKey = "stereoscopic";
  const char* const kFormatKey = "stereoscopic_format";
  const char* const kSwapKey = "stereoscopic_swap";
  const char* const kVideosFile = "stereo-videos.json";
  const char* const kManual = "manual";
  const char* const kMeasured = "measured";

  QString percent(double shift)
  {
    return QString::number(shift * 100.0, 'f', 1);
  }

  const int kProbeTimeoutMs = 8000;
  const int kSessionTimeoutMs = 20000;
  const int kIdleMs = 4000;
}

XrComponent::XrComponent(QObject* parent) : ComponentBase(parent)
{
  connect(&XrPresenter::Get(), &XrPresenter::failed, this,
          [this]() { emit stateChanged(); });
  connect(&XrPresenter::Get(), &XrPresenter::shiftMeasured, this,
          &XrComponent::takeMeasurement);
}

QString XrComponent::presentError() const
{
  return XrPresenter::Get().lastFailure();
}

bool XrComponent::componentInitialize()
{
  m_idle = new QTimer(this);
  m_idle->setSingleShot(true);
  m_idle->setInterval(kIdleMs);
  connect(m_idle, &QTimer::timeout, this,
          []() { XrPresenter::Get().setControlsActive(false); });

  connect(&InputComponent::Get(), &InputComponent::receivedInput, this,
          &XrComponent::noteActivity);

  loadVideos();

  return true;
}

void XrComponent::loadVideos()
{
  QFile file(Paths::dataDir(kVideosFile));
  if (!file.exists())
    return;
  if (!file.open(QIODevice::ReadOnly))
  {
    QLOG_WARN() << "Stereoscopic: cannot read" << file.fileName();
    return;
  }

  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
  m_videos = doc.object();
  QLOG_INFO() << "Stereoscopic: eye alignment stored for" << m_videos.size() << "videos";
}

void XrComponent::saveVideos()
{
  const QString path = Paths::dataDir(kVideosFile);
  if (m_videos.isEmpty())
  {
    if (QFile::exists(path) && !QFile::remove(path))
      QLOG_WARN() << "Stereoscopic: cannot remove" << path;
    return;
  }

  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) ||
      file.write(QJsonDocument(m_videos).toJson(QJsonDocument::Compact)) < 0 || !file.commit())
    QLOG_WARN() << "Stereoscopic: cannot write" << path;
}

void XrComponent::setVideo(const QString& key)
{
  m_video = key;
  if (m_video.isEmpty())
    QLOG_INFO() << "Stereoscopic: this item has no identity, eye alignment will not be stored";
  else
    QLOG_INFO() << "Stereoscopic: video" << qPrintable(m_video);
  applyAlignment();
}

void XrComponent::applyAlignment()
{
  XrPresenter& presenter = XrPresenter::Get();
  const QJsonObject entry = m_videos.value(m_video).toObject();

  double applied = 0.0;
  QString why;
  if (entry.contains(kManual))
  {
    applied = entry.value(kManual).toDouble();
    why = QStringLiteral("set by hand");
    presenter.cancelShift();
  }
  else if (entry.contains(kMeasured))
  {
    const double measured = entry.value(kMeasured).toDouble();
    applied = std::fabs(measured) >= StereoShift::kFloor ? measured : 0.0;
    why = QStringLiteral("measured %1%").arg(percent(measured));
    presenter.cancelShift();
  }
  else
  {
    why = QStringLiteral("not measured yet");
    presenter.wantShift();
  }

  presenter.setEyeShift(applied);
  QLOG_INFO() << "Stereoscopic: eye alignment" << qPrintable(percent(applied)) << "percent,"
              << qPrintable(why);
  emit alignmentChanged();
}

void XrComponent::takeMeasurement(bool measured, double shift, const QString& reading)
{
  if (!measured)
  {
    QLOG_INFO() << "Stereoscopic: eye alignment not measured -" << qPrintable(reading);
    emit alignmentChanged();
    return;
  }

  QLOG_INFO() << "Stereoscopic: eye alignment measured -" << qPrintable(reading)
              << (std::fabs(shift) >= StereoShift::kFloor ? "- correcting it"
                                                          : "- within bounds, left alone");

  if (m_video.isEmpty())
  {
    XrPresenter::Get().setEyeShift(std::fabs(shift) >= StereoShift::kFloor ? shift : 0.0);
    emit alignmentChanged();
    return;
  }

  QJsonObject entry = m_videos.value(m_video).toObject();
  entry.insert(kMeasured, shift);
  m_videos.insert(m_video, entry);
  saveVideos();
  applyAlignment();
}

QString XrComponent::alignment() const
{
  const QJsonObject entry = m_videos.value(m_video).toObject();
  if (!entry.contains(kManual))
    return QStringLiteral("auto");
  return percent(entry.value(kManual).toDouble());
}

void XrComponent::setAlignment(const QString& value)
{
  if (m_video.isEmpty() || alignment() == value)
    return;

  QJsonObject entry = m_videos.value(m_video).toObject();
  if (value == QLatin1String("auto"))
  {
    entry.remove(kManual);
  }
  else
  {
    bool ok = false;
    const double shift = value.toDouble(&ok) / 100.0;
    if (!ok)
      return;
    entry.insert(kManual, shift);
  }

  if (entry.isEmpty())
    m_videos.remove(m_video);
  else
    m_videos.insert(m_video, entry);
  saveVideos();
  QLOG_INFO() << "Stereoscopic: eye alignment chosen" << qPrintable(value);
  applyAlignment();
}

QString XrComponent::alignmentMeasured() const
{
  const QJsonObject entry = m_videos.value(m_video).toObject();
  if (!entry.contains(kMeasured))
    return QString();
  return percent(entry.value(kMeasured).toDouble());
}

bool XrComponent::alignmentMeasuring() const
{
  return XrPresenter::Get().shiftWanted();
}

void XrComponent::forgetVideos()
{
  QLOG_INFO() << "Stereoscopic: forgetting eye alignment for" << m_videos.size() << "videos";
  m_videos = QJsonObject();
  saveVideos();
  applyAlignment();
}

void XrComponent::noteActivity()
{
  XrPresenter::Get().setControlsActive(true);
  if (m_idle)
    m_idle->start();
}

void XrComponent::ensureProbed()
{
  if (!supported() || !enabled())
    return;

  if (m_checked || m_process)
    return;

  probe(false);
}

bool XrComponent::supported() const
{
  return XrSupport::autoProbeAllowed();
}

bool XrComponent::enabled() const
{
  return SettingsComponent::Get().value(kSection, kKey).toBool();
}

void XrComponent::setEnabled(bool value)
{
  if (enabled() == value)
    return;

  SettingsComponent::Get().setValue(kSection, kKey, value);
  if (value)
    probe(false);
  emit stateChanged();
}

QString XrComponent::formatOverride() const
{
  const QString value = SettingsComponent::Get().value(kSection, kFormatKey).toString();
  return value.isEmpty() ? QStringLiteral("auto") : value;
}

void XrComponent::setFormatOverride(const QString& value)
{
  if (formatOverride() == value)
    return;

  SettingsComponent::Get().setValue(kSection, kFormatKey, value);
  emit formatChanged();
  emit overrideChanged();
}

bool XrComponent::swapEyes() const
{
  return SettingsComponent::Get().value(kSection, kSwapKey).toBool();
}

void XrComponent::setSwapEyes(bool value)
{
  if (swapEyes() == value)
    return;

  SettingsComponent::Get().setValue(kSection, kSwapKey, value);
  emit formatChanged();
  emit overrideChanged();
}

void XrComponent::setDetected(const QString& label, const QString& source, bool stereo)
{
  if (m_detectedLabel == label && m_detectedSource == source && m_detectedStereo == stereo)
    return;

  m_detectedLabel = label;
  m_detectedSource = source;
  m_detectedStereo = stereo;
  emit formatChanged();
}

void XrComponent::clearDetected()
{
  setDetected(QString(), QString(), false);
}

bool XrComponent::runtimeFound() const
{
  return XrSupport::probe().runtimeFound;
}

bool XrComponent::headsetPresent() const
{
  return XrSupport::probe().headsetPresent;
}

bool XrComponent::sessionReady() const
{
  return XrSupport::probe().sessionReady;
}

bool XrComponent::viaHost() const
{
  return XrSupport::probe().viaHost;
}

QString XrComponent::runtimeName() const
{
  const XrSupport::Info& info = XrSupport::probe();
  if (!info.runtimeFound)
    return QString();
  return info.runtimeVersion.isEmpty()
           ? info.runtimeName
           : QStringLiteral("%1 %2").arg(info.runtimeName, info.runtimeVersion);
}

QString XrComponent::headsetName() const
{
  return XrSupport::probe().systemName;
}

QString XrComponent::perEye() const
{
  const QSize size = XrSupport::probe().recommendedPerEye;
  if (size.isEmpty())
    return QString();
  return QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
}

QString XrComponent::lastError() const
{
  return XrSupport::probe().error;
}

void XrComponent::probe(bool withSession)
{
  if (m_process)
    return;

  QLOG_INFO() << "Stereoscopic: probe starting:"
              << qPrintable(QStringLiteral("route=%1 session=%2")
                              .arg(XrSupport::hostRoute() ? "host" : "local",
                                   withSession ? "yes" : "no"));

  if (!XrSupport::hostRoute())
  {
    XrSupport::refreshLocal();
    m_checked = true;
    if (withSession)
      m_sessionTested = true;
    QLOG_INFO() << "Stereoscopic: probe finished:" << qPrintable(XrSupport::report());
    emit stateChanged();
    return;
  }

  QString error;
  m_withSession = withSession;
  m_timedOut = false;
  m_process = XrHost::start(withSession ? QStringLiteral("session") : QStringLiteral("probe"),
                            this, &error);
  if (!m_process)
  {
    QLOG_WARN() << "Stereoscopic: probe could not start:" << qPrintable(error);
    XrSupport::applyHostAnswer(QJsonObject(), error, withSession);
    m_checked = true;
    emit stateChanged();
    return;
  }

  const int limit = withSession ? kSessionTimeoutMs : kProbeTimeoutMs;
  m_timeout = new QTimer(this);
  m_timeout->setSingleShot(true);
  connect(m_timeout, &QTimer::timeout, this, [this]() {
    if (!m_process)
      return;
    m_timedOut = true;
    m_process->kill();
  });
  m_timeout->start(limit);
  m_timeoutMs = limit;

  connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
    if (m_process)
      finish(m_process->errorString());
  });
  connect(m_process, &QProcess::finished, this, [this]() { finish(QString()); });

  emit stateChanged();
}

void XrComponent::finish(const QString& startError)
{
  if (!m_process)
    return;

  QProcess* process = m_process;
  m_process = nullptr;
  process->disconnect(this);

  if (m_timeout)
  {
    m_timeout->stop();
    m_timeout->deleteLater();
    m_timeout = nullptr;
  }

  QString error = startError;
  QJsonObject answer;
  if (m_timedOut)
  {
    error = tr("the headset did not answer in %1 seconds").arg(m_timeoutMs / 1000);
  }
  else if (error.isEmpty())
  {
    answer = XrHost::parseAnswer(process->readAllStandardOutput(),
                                 process->readAllStandardError(),
                                 process->exitCode(), &error);
  }

  process->deleteLater();

  XrSupport::applyHostAnswer(answer, error, m_withSession);
  m_checked = true;
  if (m_withSession)
    m_sessionTested = true;

  QLOG_INFO() << "Stereoscopic: probe finished:"
              << qPrintable(error.isEmpty() ? QStringLiteral("ok")
                                            : QStringLiteral("error=%1").arg(error));

  emit stateChanged();
}

void XrComponent::refresh()
{
  if (!supported())
    return;
  probe(m_sessionTested);
}

void XrComponent::testOutput()
{
  if (!supported())
    return;
  probe(true);
}

QString XrComponent::report() const
{
  QStringList parts;
  parts << QStringLiteral("enabled=%1").arg(enabled() ? "yes" : "no");
  if (XrHost::inSandbox())
    parts << QStringLiteral("helper=%1").arg(XrHost::helperPath());
  parts << XrSupport::report();
  return parts.join(QLatin1Char(' '));
}
