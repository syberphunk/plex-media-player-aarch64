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

namespace
{
  const char* const kSection = "video";
  const char* const kKey = "stereoscopic";
  const char* const kFormatKey = "stereoscopic_format";
  const char* const kSwapKey = "stereoscopic_swap";
  const char* const kVideosFile = "stereo-videos.json";
  const char* const kManual = "manual";
  const char* const kMeasured = "measured";
  const char* const kSampled = "sampled";
  const char* const kPicture = "picture";
  const char* const kOffset = "offset";
  const char* const kFlat = "flat";
  const double kComfort = 0.02;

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
  m_unnamed = QJsonObject();
  if (m_video.isEmpty())
    QLOG_INFO() << "Stereoscopic: this item has no identity, eye alignment will not be stored";
  else
    QLOG_INFO() << "Stereoscopic: video" << qPrintable(m_video);
  applyAlignment();
}

QJsonObject XrComponent::currentEntry() const
{
  return m_video.isEmpty() ? m_unnamed : m_videos.value(m_video).toObject();
}

void XrComponent::storeEntry(const QJsonObject& entry)
{
  if (m_video.isEmpty())
  {
    m_unnamed = entry;
    return;
  }

  if (entry.isEmpty())
    m_videos.remove(m_video);
  else
    m_videos.insert(m_video, entry);
  saveVideos();
}

bool XrComponent::sampled() const
{
  return currentEntry().contains(kSampled);
}

StereoFormat::Packing XrComponent::sampledPicture() const
{
  const QString picture = currentEntry().value(kPicture).toString();
  if (picture == QLatin1String("sbs"))
    return StereoFormat::Packing::SideBySide;
  if (picture == QLatin1String("ou"))
    return StereoFormat::Packing::OverUnder;
  if (picture == QLatin1String("mono"))
    return StereoFormat::Packing::Mono;
  return StereoFormat::Packing::Unknown;
}

void XrComponent::takeSample(const StereoSampler::Result& result)
{
  QLOG_INFO() << "Stereoscopic: sampled the file before playback in" << result.elapsedMs
              << "ms -" << qPrintable(result.reading);

  if (result.picture == StereoProbe::Verdict::Pending)
    return;

  QJsonObject entry = currentEntry();
  entry.remove(kMeasured);
  entry.remove(kPicture);
  entry.remove(kOffset);
  entry.remove(kFlat);
  entry.insert(kSampled, true);

  if (result.picture == StereoProbe::Verdict::SideBySide)
    entry.insert(kPicture, QStringLiteral("sbs"));
  else if (result.picture == StereoProbe::Verdict::OverUnder)
    entry.insert(kPicture, QStringLiteral("ou"));
  else if (result.picture == StereoProbe::Verdict::Mono)
    entry.insert(kPicture, QStringLiteral("mono"));

  if (result.offsetKnown)
  {
    entry.insert(kOffset, result.offset);
    entry.insert(kFlat, result.noDepth);
  }

  storeEntry(entry);
  applyAlignment();
}

void XrComponent::applyAlignment()
{
  const QJsonObject entry = currentEntry();

  double applied = 0.0;
  QString why;
  if (entry.contains(kManual))
  {
    applied = entry.value(kManual).toDouble();
    why = QStringLiteral("set by hand");
  }
  else if (entry.contains(kOffset))
  {
    const double offset = entry.value(kOffset).toDouble();
    if (entry.value(kFlat).toBool())
    {
      applied = offset;
      why = QStringLiteral("the file has no depth, one picture offset %1%, lined up flat")
              .arg(percent(offset));
    }
    else if (std::fabs(offset) > kComfort)
    {
      applied = offset > 0.0 ? offset - kComfort : offset + kComfort;
      why = QStringLiteral("measured %1%, brought back to %2%")
              .arg(percent(offset), percent(offset - applied));
    }
    else
    {
      why = QStringLiteral("measured %1%, comfortable, left alone").arg(percent(offset));
    }
  }
  else
  {
    why = QStringLiteral("not measured");
  }

  XrPresenter::Get().setEyeShift(applied);
  QLOG_INFO() << "Stereoscopic: eye alignment" << qPrintable(percent(applied)) << "percent,"
              << qPrintable(why);
  emit alignmentChanged();
}

QString XrComponent::alignment() const
{
  const QJsonObject entry = currentEntry();
  if (!entry.contains(kManual))
    return QStringLiteral("auto");
  return percent(entry.value(kManual).toDouble());
}

void XrComponent::setAlignment(const QString& value)
{
  if (alignment() == value)
    return;

  QJsonObject entry = currentEntry();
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

  storeEntry(entry);
  QLOG_INFO() << "Stereoscopic: eye alignment chosen" << qPrintable(value);
  applyAlignment();
}

QString XrComponent::alignmentMeasured() const
{
  const QJsonObject entry = currentEntry();
  if (!entry.contains(kOffset))
    return QString();
  return percent(entry.value(kOffset).toDouble());
}

bool XrComponent::alignmentFlat() const
{
  const QJsonObject entry = currentEntry();
  return entry.contains(kOffset) && entry.value(kFlat).toBool();
}

void XrComponent::forgetVideos()
{
  QLOG_INFO() << "Stereoscopic: forgetting eye alignment for" << m_videos.size() << "videos";
  m_videos = QJsonObject();
  m_unnamed = QJsonObject();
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
