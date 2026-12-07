#ifndef XRCOMPONENT_H
#define XRCOMPONENT_H

#include <QJsonObject>
#include <QSize>
#include <QString>

#include "ComponentManager.h"
#include "StereoFormat.h"
#include "StereoSampler.h"
#include "utils/Utils.h"

class QProcess;
class QTimer;

class XrComponent : public ComponentBase
{
  Q_OBJECT
  DEFINE_SINGLETON(XrComponent);

public:
  const char* componentName() override { return "xr"; }
  bool componentExport() override { return false; }
  bool componentInitialize() override;

  Q_PROPERTY(bool supported READ supported CONSTANT)
  Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY stateChanged)
  Q_PROPERTY(bool runtimeFound READ runtimeFound NOTIFY stateChanged)
  Q_PROPERTY(bool headsetPresent READ headsetPresent NOTIFY stateChanged)
  Q_PROPERTY(bool sessionReady READ sessionReady NOTIFY stateChanged)
  Q_PROPERTY(bool checked READ checked NOTIFY stateChanged)
  Q_PROPERTY(bool sessionTested READ sessionTested NOTIFY stateChanged)
  Q_PROPERTY(bool viaHost READ viaHost NOTIFY stateChanged)
  Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
  Q_PROPERTY(QString runtimeName READ runtimeName NOTIFY stateChanged)
  Q_PROPERTY(QString headsetName READ headsetName NOTIFY stateChanged)
  Q_PROPERTY(QString perEye READ perEye NOTIFY stateChanged)
  Q_PROPERTY(QString lastError READ lastError NOTIFY stateChanged)
  Q_PROPERTY(QString presentError READ presentError NOTIFY stateChanged)
  Q_PROPERTY(QString formatOverride READ formatOverride WRITE setFormatOverride
               NOTIFY formatChanged)
  Q_PROPERTY(bool swapEyes READ swapEyes WRITE setSwapEyes NOTIFY formatChanged)
  Q_PROPERTY(QString detectedLabel READ detectedLabel NOTIFY formatChanged)
  Q_PROPERTY(QString detectedSource READ detectedSource NOTIFY formatChanged)
  Q_PROPERTY(bool detectedStereo READ detectedStereo NOTIFY formatChanged)
  Q_PROPERTY(QString alignment READ alignment WRITE setAlignment NOTIFY alignmentChanged)
  Q_PROPERTY(QString alignmentMeasured READ alignmentMeasured NOTIFY alignmentChanged)
  Q_PROPERTY(bool alignmentFlat READ alignmentFlat NOTIFY alignmentChanged)
  Q_PROPERTY(int storedVideos READ storedVideos NOTIFY alignmentChanged)

  bool supported() const;
  bool enabled() const;
  void setEnabled(bool enabled);
  bool runtimeFound() const;
  bool headsetPresent() const;
  bool sessionReady() const;
  bool checked() const { return m_checked; }
  bool sessionTested() const { return m_sessionTested; }
  bool viaHost() const;
  bool busy() const { return m_process != nullptr; }
  QString runtimeName() const;
  QString headsetName() const;
  QString perEye() const;
  QString lastError() const;
  QString presentError() const;
  QString formatOverride() const;
  void setFormatOverride(const QString& value);
  bool swapEyes() const;
  void setSwapEyes(bool value);
  QString detectedLabel() const { return m_detectedLabel; }
  QString detectedSource() const { return m_detectedSource; }
  bool detectedStereo() const { return m_detectedStereo; }

  QString alignment() const;
  void setAlignment(const QString& value);
  QString alignmentMeasured() const;
  bool alignmentFlat() const;
  int storedVideos() const { return int(m_videos.size()); }
  Q_INVOKABLE void forgetVideos();
  void setVideo(const QString& key);
  bool sampled() const;
  StereoFormat::Packing sampledPicture() const;
  void takeSample(const StereoSampler::Result& result);

  void setDetected(const QString& label, const QString& source, bool stereo);
  void clearDetected();

  Q_INVOKABLE void ensureProbed();

  Q_INVOKABLE void refresh();

  Q_INVOKABLE void testOutput();


  Q_INVOKABLE QString report() const;

  Q_SIGNAL void stateChanged();

  Q_SIGNAL void formatChanged();

  Q_SIGNAL void overrideChanged();

  Q_SIGNAL void alignmentChanged();

  void noteActivity();

private:
  explicit XrComponent(QObject* parent = nullptr);

  void probe(bool withSession);
  void loadVideos();
  void saveVideos();
  QJsonObject currentEntry() const;
  void storeEntry(const QJsonObject& entry);
  void applyAlignment();
  void finish(const QString& error);

  QProcess* m_process = nullptr;
  QTimer* m_timeout = nullptr;
  QTimer* m_idle = nullptr;
  bool m_withSession = false;
  bool m_checked = false;
  bool m_sessionTested = false;
  bool m_timedOut = false;
  int m_timeoutMs = 0;
  QString m_detectedLabel;
  QString m_detectedSource;
  bool m_detectedStereo = false;
  QJsonObject m_videos;
  QString m_video;
  QJsonObject m_unnamed;
};

#endif
