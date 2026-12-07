#include "KonvergoWindow.h"
#include <QTimer>
#include <QJsonObject>
#include <QScreen>
#include <QQuickItem>
#include <QGuiApplication>

#include "input/InputKeyboard.h"
#include "settings/SettingsComponent.h"
#include "settings/SettingsSection.h"
#include "system/SystemComponent.h"
#include "player/OpenGLDetect.h"
#include "player/PlayerComponent.h"
#include "player/PlayerQuickItem.h"
#include "display/DisplayComponent.h"
#include "system/CapabilityComponent.h"
#include "QsLog.h"
#include "shared/SessionEnv.h"
#include "shared/Watchdog.h"
#include "xr/XrComponent.h"
#include "xr/XrPresenter.h"
#include "utils/Utils.h"
#include "Globals.h"
#include "EventFilter.h"

#ifdef USE_X11EXTRAS
#include <QtGui/qguiapplication_platform.h>
#include <X11/Xlib.h>
#endif

#define SIGN_IN_PROBE_DELAY 20000
#define SIGN_IN_FAILURE_GRACE 5000

///////////////////////////////////////////////////////////////////////////////////////////////////
class ScopedDecrementer
{
  Q_DISABLE_COPY(ScopedDecrementer)

  int* m_value;

public:
  ScopedDecrementer(int* value) : m_value(value) {}
  ~ScopedDecrementer() { (*m_value)--; }
};

///////////////////////////////////////////////////////////////////////////////////////////////////
KonvergoWindow::KonvergoWindow(QWindow* parent) :
  QQuickWindow(parent),
  m_debugLayer(false),
  m_signInProbeDone(false),
  m_signInFailureSeen(false),
  m_ignoreFullscreenSettingsChange(0),
  m_forcedFullscreenCount(0),
  m_closing(false)
{
  setFlags(flags() | Qt::WindowFullscreenButtonHint);

  m_infoTimer = new QTimer(this);
  m_infoTimer->setInterval(1000);
  m_webDesktopMode = (SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "webMode").toString() == "desktop");

  installEventFilter(new EventFilter(this));

  connect(this, &QQuickWindow::frameSwapped, this, [this]() {
    if (m_framesPresented++ > 0)
      return;
    Watchdog::noteFramePresented();
    confirmOpenGLSession();
    QLOG_INFO() << "GL integration: the first frame was presented";
  });

  m_signInProbe = new QTimer(this);
  m_signInProbe->setSingleShot(true);
  m_signInProbe->setInterval(SIGN_IN_PROBE_DELAY);

  connect(m_infoTimer, &QTimer::timeout, this, &KonvergoWindow::updateDebugInfo);
  connect(m_signInProbe, &QTimer::timeout, this, &KonvergoWindow::checkSignInProbe);
  connect(&SystemComponent::Get(), &SystemComponent::webClientReady,
          this, &KonvergoWindow::armSignInProbe);
  connect(&SystemComponent::Get(), &SystemComponent::signInFailed, this, [this]
  {
    if (m_signInProbeDone || SystemComponent::Get().signedIn())
      return;

    m_signInFailureSeen = true;
    m_signInProbe->start(SIGN_IN_FAILURE_GRACE);
  });
  connect(&SystemComponent::Get(), &SystemComponent::signedInChanged, this, [this]
  {
    if (SystemComponent::Get().signedIn())
      m_signInProbe->stop();
  });

  InputComponent::Get().registerHostCommand("close", this, "close");
  InputComponent::Get().registerHostCommand("toggleDebug", this, "toggleDebug");
  InputComponent::Get().registerHostCommand("reload", this, "reloadWeb");
  InputComponent::Get().registerHostCommand("fullscreen", this, "toggleFullscreen");
  InputComponent::Get().registerHostCommand("minimize", this, "minimizeWindow");
  InputComponent::Get().registerHostCommand("switchMode", this, "toggleWebMode");

  setColor(QColor("#000000"));

#ifdef USE_X11EXTRAS
  // On Gnome show a darker title bar
  if (auto* x11App = qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
  {
    Display* dpy = x11App->display();
    if (dpy)
    {
      WId win = winId();
      XChangeProperty(dpy, win,
                      XInternAtom(dpy, "_GTK_THEME_VARIANT", false),
                      XInternAtom(dpy, "UTF8_STRING", false),
                      8, PropModeReplace, (unsigned char *) "dark", 4);
    }
  }
#endif

  loadGeometry();

  connect(SettingsComponent::Get().getSection(SETTINGS_SECTION_MAIN), &SettingsSection::valuesUpdated,
          this, &KonvergoWindow::updateMainSectionSettings);

  connect(this, &KonvergoWindow::visibilityChanged,
          this, &KonvergoWindow::onVisibilityChanged);

  connect(this, &KonvergoWindow::screenChanged,
          this, &KonvergoWindow::updateCurrentScreen, Qt::QueuedConnection);
  connect(this, &KonvergoWindow::xChanged,
          this, &KonvergoWindow::updateCurrentScreen, Qt::QueuedConnection);
  connect(this, &KonvergoWindow::yChanged,
          this, &KonvergoWindow::updateCurrentScreen, Qt::QueuedConnection);
  connect(this, &KonvergoWindow::visibilityChanged,
          this, &KonvergoWindow::updateCurrentScreen, Qt::QueuedConnection);
  connect(this, &KonvergoWindow::windowStateChanged,
          this, &KonvergoWindow::updateCurrentScreen, Qt::QueuedConnection);

  connect(this, &KonvergoWindow::enableVideoWindowSignal,
          this, &KonvergoWindow::enableVideoWindow, Qt::QueuedConnection);

  connect(&PlayerComponent::Get(), &PlayerComponent::windowVisible,
          this, &KonvergoWindow::playerWindowVisible, Qt::QueuedConnection);

  connect(this, &QQuickWindow::closing, this, [this]() { closingWindow(); });

  connect(qApp, &QCoreApplication::aboutToQuit, this, &KonvergoWindow::closingWindow);

  updateWindowState(false);

  updateScreens();

  m_wideWatch = new QTimer(this);
  m_wideWatch->setSingleShot(true);
  m_wideWatch->setInterval(3000);
  connect(m_wideWatch, &QTimer::timeout, this, [this]()
  {
    if (m_heldContent.isValid() && size() != m_heldContent)
      QLOG_WARN() << "Stereoscopic: the window is still" << size() << "after leaving the wide layout,"
                  << "the interface stays at" << m_heldContent;
  });
  connect(&XrPresenter::Get(), &XrPresenter::wideChanged, this, &KonvergoWindow::followWide);

  connect(qApp, &QGuiApplication::screenAdded, this, &KonvergoWindow::onScreenAdded);
  connect(qApp, &QGuiApplication::screenRemoved, this, &KonvergoWindow::onScreenRemoved);

  emit enableVideoWindowSignal();
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::closingWindow()
{
  if (m_closing)
    return;

  m_closing = true;

  QLOG_INFO() << "Shutdown: the window is closing";
  Watchdog::armShutdown(8);

  if (!SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "fullscreen").toBool())
    saveGeometry();

  qApp->quit();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
KonvergoWindow::~KonvergoWindow()
{
  DisplayComponent::Get().setApplicationWindow(nullptr);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
bool KonvergoWindow::fitsInScreens(const QRect& rc)
{
  for(QScreen *screen : QGuiApplication::screens())
  {
    if (screen->virtualGeometry().isValid() && screen->virtualGeometry().contains(rc))
      return true;
  }
  return false;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::saveGeometry()
{
  if (m_heldContent.isValid() || XrPresenter::Get().wideBusy())
    return;

  QLOG_DEBUG() << "Window state when saving geometry:" << visibility();

  QRect rc = geometry();

  // lets make sure we are not saving something craycray
  if (rc.size().width() < windowMinSize().width() || rc.size().height() < windowMinSize().height())
    return;

  if (!fitsInScreens(rc))
    return;

  QLOG_DEBUG() << "Saving window geometry:" << rc;

  QVariantMap map = {{"x", rc.x()}, {"y", rc.y()},
                     {"width", rc.width()}, {"height", rc.height()}};
  SettingsComponent::Get().setValue(SETTINGS_SECTION_STATE, "geometry", map);
  QScreen *curScreen = screen();
  SettingsComponent::Get().setValue(SETTINGS_SECTION_STATE, "lastUsedScreen", curScreen ? curScreen->name() : "");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
QRect KonvergoWindow::loadGeometry()
{
  QRect rc = loadGeometryRect();
  QScreen* myScreen = loadLastScreen();
  if (!myScreen)
    myScreen = screen();

  QRect nsize = rc;

  if (SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "fullscreen").toBool())
  {
    QLOG_DEBUG() << "Load FullScreen geo...";

    if (myScreen)
    {
      nsize = myScreen->geometry();
      setGeometry(nsize);

      setScreen(myScreen);
    }
  }
  else
  {
    setGeometry(nsize);
    saveGeometry();
  }

  return nsize;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
QRect KonvergoWindow::loadGeometryRect()
{
  // if we dont have anything, default to 720p in the middle of the screen
  QScreen *curScreen = screen();
  QRect defaultRect = QRect(0, 0, WEBUI_SIZE.width(), WEBUI_SIZE.height());
  if (curScreen)
  {
    defaultRect = QRect((curScreen->geometry().width() - WEBUI_SIZE.width()) / 2,
                        (curScreen->geometry().height() - WEBUI_SIZE.height()) / 2,
                        WEBUI_SIZE.width(), WEBUI_SIZE.height());
  }

  QVariantMap map = SettingsComponent::Get().valueIfSet(SETTINGS_SECTION_STATE, "geometry").toMap();
  if (map.isEmpty())
    return defaultRect;

  QRect rc(map["x"].toInt(), map["y"].toInt(), map["width"].toInt(), map["height"].toInt());

  QLOG_DEBUG() << "Restoring geo:" << rc;

  if (!rc.isValid() || rc.isEmpty())
  {
    QLOG_DEBUG() << "Geo bad, going for defaults";
    return defaultRect;
  }

  QSize minsz = windowMinSize();

  // Clamp to min size if we have really small values in there
  if (rc.size().width() < minsz.width())
    rc.setWidth(minsz.width());
  if (rc.size().height() < minsz.height())
    rc.setHeight(minsz.height());

  // also make sure we are not putting windows outside the screen somewhere
  if (!fitsInScreens(rc))
  {
    QLOG_DEBUG() << "Could not fit stored geo into current screens";
    return defaultRect;
  }

  return rc;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::enableVideoWindow()
{
  PlayerComponent::Get().setWindow(this);
  DisplayComponent::Get().setApplicationWindow(this);

  CapabilityComponent::Get().survey(QSize(width(), height()), QString(), QString(), 0, false);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::setFullScreen(bool enable)
{
  QLOG_DEBUG() << "setting fullscreen = " << enable;

  SettingsComponent::Get().setValue(SETTINGS_SECTION_MAIN, "fullscreen", enable);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::toggleWebMode()
{
  if (!m_webDesktopMode)
    SettingsComponent::Get().setValue(SETTINGS_SECTION_MAIN, "webMode", "desktop");
  else
    SettingsComponent::Get().setValue(SETTINGS_SECTION_MAIN, "webMode", "tv");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::setAlwaysOnTop(bool enable)
{
  QLOG_DEBUG() << "setting always on top = " << enable;

  // Update the settings value.
  SettingsComponent::Get().setValue(SETTINGS_SECTION_MAIN, "alwaysOnTop", enable);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::playerWindowVisible(bool visible)
{
  // adjust webengineview transparecy depending on player visibility
  QQuickItem *web = findChild<QQuickItem *>("web");
  if (web)
    web->setProperty("backgroundColor", visible ? "transparent" : "#000000");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::updateMainSectionSettings(const QVariantMap& values)
{
  // update mouse visibility if needed
  if (values.find("disablemouse") != values.end())
  {
    SystemComponent::Get().setCursorVisibility(!SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "disablemouse").toBool());
  }

  if (values.contains("alwaysOnTop"))
    updateWindowState();

  if (values.contains("fullscreen") && !m_ignoreFullscreenSettingsChange)
    updateWindowState();

  if (values.contains("webMode"))
  {
    InputComponent::Get().cancelAutoRepeat();
    bool oldDesktopMode = m_webDesktopMode;
    bool newDesktopMode = (SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "webMode").toString() == "desktop");

    if (SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "layout").toString() != "auto")
    {
      if (oldDesktopMode != newDesktopMode)
      {
        PlayerComponent::Get().stop();
        m_webDesktopMode = newDesktopMode;
        emit webDesktopModeChanged();
        emit webUrlChanged();
      }
    }
    else
    {
      if (oldDesktopMode != newDesktopMode)
      {
        QTimer::singleShot(0, [this, newDesktopMode]
        {
          PlayerComponent::Get().stop();
          m_webDesktopMode = newDesktopMode;
          emit webDesktopModeChanged();
          emit webUrlChanged();

          if (m_webDesktopMode)
            SystemComponent::Get().setCursorVisibility(true);
        });
      }
    }
  }

  if (values.contains("startupurl"))
    emit webUrlChanged();

  if (values.contains("forceFSScreen"))
    updateForcedScreen();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::updateForcedScreen()
{
  QString screenName = SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "forceFSScreen").toString();

  if (screenName.isEmpty())
    return;

  for (QScreen* scr : QGuiApplication::screens())
  {
    if (scr->name() == screenName)
    {
      QLOG_DEBUG() << "Forcing screen to" << scr->name();
      setScreen(scr);
      setGeometry(scr->geometry());
      setVisibility(QWindow::FullScreen);
      InputComponent::Get().cancelAutoRepeat();
      return;
    }
  }
}

static const int kMaxForcedFullscreenAttempts = 5;

static bool alwaysFullscreenSession()
{
  return SessionEnv::insideGamescope()
      || SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "forceAlwaysFS").toBool();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::updateWindowState(bool saveGeo)
{
  if (SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "fullscreen").toBool() || alwaysFullscreenSession())
  {
    // if we were go from windowed to fullscreen
    // we want to store our current windowed position
    if (!isFullScreen() && saveGeo)
      saveGeometry();

    setVisibility(QWindow::FullScreen);

    // When fullscreening explicitly, we might have to move the window to a
    // different screen, as Qt will fullscreen to the current screen.
    QTimer::singleShot(200, [=]
    {
      updateForcedScreen();
    });
  }
  else
  {
    setVisibility(QWindow::Windowed);
    loadGeometry();

    Qt::WindowFlags forceOnTopFlags = Qt::WindowStaysOnTopHint;
#ifdef Q_WS_X11
    forceOnTopFlags = forceOnTopFlags | Qt::X11BypassWindowManagerHint;
#endif

    if (SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "alwaysOnTop").toBool())
      setFlags(flags() | forceOnTopFlags);
    else
      setFlags(flags() &~ forceOnTopFlags);
  }

  InputComponent::Get().cancelAutoRepeat();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
QScreen* KonvergoWindow::findCurrentScreen()
{
  // Return the screen that contains most of the window. Quite possible that
  // screen() would be sufficient, at least once the Qt bug returning a wrong
  // QScreen on Windows is fixed.
  QScreen *best = nullptr;
  qint64 bestArea = 0;
  for(QScreen* screen : qApp->screens())
  {
    QRect areaRC = screen->geometry().intersected(geometry());
    qint64 area = areaRC.width() * (qint64)areaRC.height();
    if (!best || area > bestArea)
    {
      best = screen;
      bestArea = area;
    }
  }
  return best ? best : screen();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::onVisibilityChanged(QWindow::Visibility visibility)
{
  QLOG_DEBUG() << "QWindow visibility set to" << visibility;

  if (visibility == QWindow::Windowed && alwaysFullscreenSession())
  {
    if (++m_forcedFullscreenCount > kMaxForcedFullscreenAttempts)
    {
      QLOG_ERROR() << "Window manager will not keep us fullscreen after"
                   << kMaxForcedFullscreenAttempts << "attempts; giving up and staying windowed";
    }
    else
    {
      QLOG_WARN() << "Forcing re-entering fullscreen: this session has no usable windowed mode";
      updateForcedScreen();
      setVisibility(QWindow::FullScreen);
      return;
    }
  }
  else if (visibility == QWindow::FullScreen)
  {
    m_forcedFullscreenCount = 0;
  }

  if (visibility == QWindow::FullScreen || visibility == QWindow::Windowed)
  {
    m_ignoreFullscreenSettingsChange++;
    ScopedDecrementer decrement(&m_ignoreFullscreenSettingsChange);

    if (!alwaysFullscreenSession())
    {
      bool fs = visibility == QWindow::FullScreen;
      SettingsComponent::Get().setValue(SETTINGS_SECTION_MAIN, "fullscreen", fs);
    }

    SystemComponent::Get().setCursorVisibility(false);
  }

  InputComponent::Get().cancelAutoRepeat();
}

/////////////////////////////////////////////////////////////////////////////////////////
bool KonvergoWindow::event(QEvent* ev)
{
  switch (ev->type())
  {
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
      if (XrPresenter::exists() && XrPresenter::Get().wanted())
        XrComponent::Get().noteActivity();
      break;
    default:
      break;
  }

  return QQuickWindow::event(ev);
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::focusOutEvent(QFocusEvent * ev)
{
  QQuickWindow::focusOutEvent(ev);
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::RegisterClass()
{
  qmlRegisterType<KonvergoWindow>("Konvergo", 1, 0, "KonvergoWindow");
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::updateDebugInfo()
{
  if (m_systemDebugInfo.size() == 0)
    m_systemDebugInfo = SystemComponent::Get().debugInformation();
  m_debugInfo = m_systemDebugInfo;
  m_debugInfo += DisplayComponent::Get().debugInformation();
  PlayerQuickItem* video = findChild<PlayerQuickItem*>("video");
  if (video)
    m_debugInfo += video->debugInfo();
  QString infoString;
  QDebug info(&infoString);
  info << "Qt windowing info:\n";
  info << "  FS: " << visibility() << "\n";
  info << "  Geo: " << geometry() << "\n";
  for (QScreen* scr : QGuiApplication::screens())
  {
    info << "  Screen" << scr->name() << scr->geometry() << "\n";
  }

  info << "\n";
  m_debugInfo += infoString;
  m_videoInfo = PlayerComponent::Get().videoInformation();
  emit debugInfoChanged();
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::toggleDebug()
{
  if (property("showDebugLayer").toBool())
  {
    m_infoTimer->stop();
    setProperty("showDebugLayer", false);
  }
  else
  {
    m_infoTimer->start();
    updateDebugInfo();
    setProperty("showDebugLayer", true);
  }
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::resizeEvent(QResizeEvent* event)
{
  QLOG_DEBUG() << "resize event:" << event->size();

  CapabilityComponent::Get().resurvey();

  // This next block was added at some point to workaround a problem with
  // resizing on windows. Unfortunately it broke the desktop client behavior
  // and when retried on Windows 10 with Qt5.7 the original bug seems to be
  // gone. I'll keep this code around until such a time that we dont get any
  // complaints about it.
  //
  #if 0
  // This next block should never really be needed in a prefect world...
  // Unfortunatly this is an imperfect world and on windows sometimes what
  // would happen on startup is that we got a resize event that would make
  // the window much smaller than fullscreen.
  //

  if (isFullScreen())
  {
    QSize fsSize = screen()->size();
    if (event->size().width() < fsSize.width() || event->size().height() < fsSize.height())
    {
      QLOG_DEBUG() << "Ignoring resize event when in fullscreen...";
      return;
    }
  }
  #endif

  QQuickWindow::resizeEvent(event);

  if (!m_heldContent.isValid())
    return;

  if (XrPresenter::Get().wideLeaving() && event->size() == m_heldContent)
    XrPresenter::Get().endWide();
  else
    holdContent();
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::holdContent()
{
  if (m_heldContent.isValid() && contentItem() && contentItem()->size() != QSizeF(m_heldContent))
    contentItem()->setSize(m_heldContent);
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::followWide()
{
  XrPresenter& presenter = XrPresenter::Get();
  const QSize held = presenter.wideInterface();

  if (!held.isValid())
  {
    m_wideWatch->stop();
    if (!m_heldContent.isValid())
      return;
    m_heldContent = QSize();
    if (contentItem())
      contentItem()->setSize(size());
    QLOG_INFO() << "Stereoscopic: the interface follows the window at" << size();
    return;
  }

  if (!m_heldContent.isValid())
  {
    m_heldContent = held;
    QLOG_INFO() << "Stereoscopic: the interface stays at" << held << "while the window is" << size();
  }
  holdContent();

  if (presenter.wideLeaving())
  {
    if (size() == m_heldContent)
      presenter.endWide();
    else
      m_wideWatch->start();
  }
}

/////////////////////////////////////////////////////////////////////////////////////////
QScreen* KonvergoWindow::loadLastScreen()
{
  QString screenName = SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "forceFSScreen").toString();
  if (screenName.isEmpty())
    screenName = SettingsComponent::Get().valueIfSet(SETTINGS_SECTION_STATE, "lastUsedScreen").toString();
  if (screenName.isEmpty())
    return nullptr;

  for (QScreen* scr : QGuiApplication::screens())
  {
    if (scr->name() == screenName)
      return scr;
  }

  QLOG_DEBUG() << "Tried to find screen:" << screenName << "but it was not present";

  return nullptr;
}

/////////////////////////////////////////////////////////////////////////////////////////
QString KonvergoWindow::webUrl()
{
  return SettingsComponent::Get().getWebClientUrl(m_webDesktopMode);
}

void KonvergoWindow::webClientNavigated(const QUrl& url)
{
  auto& settings = SettingsComponent::Get();

  const QUrl ours(settings.getWebClientUrl(m_webDesktopMode));
  if (url.adjusted(QUrl::RemoveFragment) != ours.adjusted(QUrl::RemoveFragment))
    return;

  const bool onLogin = url.fragment().startsWith(QStringLiteral(WEB_CLIENT_LOGIN_FRAGMENT).mid(1));

  if (onLogin != settings.value(SETTINGS_SECTION_MAIN, "signInPending").toBool())
  {
    QLOG_DEBUG() << "Web client" << (onLogin ? "is on" : "has left") << "the sign-in page.";
    settings.setValue(SETTINGS_SECTION_MAIN, "signInPending", onLogin);
  }
}

void KonvergoWindow::armSignInProbe()
{
  if (m_signInProbeDone || SystemComponent::Get().signedIn())
    return;

  m_signInProbe->start();
}

void KonvergoWindow::checkSignInProbe()
{
  if (m_signInFailureSeen)
    considerSignIn(QString("the web client could not restore the session, and none appeared in "
                           "the %1 seconds after").arg(SIGN_IN_FAILURE_GRACE / 1000));
  else
    considerSignIn(QString("no Plex account session %1 seconds after the web client was ready")
                     .arg(SIGN_IN_PROBE_DELAY / 1000));
}

void KonvergoWindow::considerSignIn(const QString& reason)
{
  auto& system = SystemComponent::Get();

  if (m_signInProbeDone || system.signedIn())
    return;

  m_signInProbeDone = true;
  m_signInProbe->stop();

  if (system.signInSkipped())
  {
    QLOG_INFO() << "Sign-in needed (" << qPrintable(reason)
                << "), but the web client was told to skip sign-in.";
    return;
  }

  if (SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "signInPending").toBool())
  {
    QLOG_INFO() << "Sign-in needed (" << qPrintable(reason)
                << "), and the web client is already on the sign-in page.";
    return;
  }

  QLOG_INFO() << "Sign-in needed (" << qPrintable(reason)
              << "). Sending the web client to the sign-in page.";
  requestSignIn();
}

void KonvergoWindow::requestSignIn()
{
  auto& settings = SettingsComponent::Get();

  m_signInProbeDone = true;
  m_signInProbe->stop();

  QLOG_INFO() << "Sending the web client to the sign-in page on request.";
  settings.setValue(SETTINGS_SECTION_MAIN, "signInPending", true);
  emit webUrlChanged();
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::updateScreens()
{
  QScreen* windowScreen = findCurrentScreen();
  QString screenName = SettingsComponent::Get().value(SETTINGS_SECTION_MAIN, "forceFSScreen").toString();

  QVariantList settingList;

  QVariantMap defentry;
  defentry["value"] = "";
  defentry["title"] = "Auto";

  settingList << defentry;

  bool currentPresent = false;
  int num = 0;
  for(QScreen* screen : qApp->screens())
  {
    QRect rc = screen->geometry();
    bool active = screen == windowScreen;

    QVariantMap entry;
    entry["value"] = screen->name();
    entry["title"] =
      QString("%1,%2 %3x%4").arg(rc.left()).arg(rc.top()).arg(rc.right()).arg(rc.bottom()) +
      " (" + screen->name() + ")" +
      (active ? " *" : "");

    settingList << entry;

    bool selected = screen->name() == screenName;
    if (selected)
      currentPresent = true;

    QLOG_DEBUG() << "Screen" << (num++) << screen << screen->geometry()
                 << screen->virtualGeometry() << "active:" << active
                 << "selected:" << selected;
  }

  if (!currentPresent && !screenName.isEmpty())
  {
    QVariantMap entry;
    entry["value"] = screenName;
    entry["title"] = "[Disconnected: " + screenName + "]";

    settingList << entry;
  }

  SettingsComponent::Get().updatePossibleValues(SETTINGS_SECTION_MAIN, "forceFSScreen", settingList);

  m_currentScreenName = windowScreen ? windowScreen->name() : "";
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::onScreenAdded(QScreen *screen)
{
  updateScreens();
  // The timer is out of fear for chaotic mid-change states.
  QTimer::singleShot(200, [this]
  {
    updateForcedScreen();
  });
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::onScreenRemoved(QScreen *screen)
{
  updateScreens();
}

/////////////////////////////////////////////////////////////////////////////////////////
void KonvergoWindow::updateCurrentScreen()
{
  QScreen* current = findCurrentScreen();
  QString currentName = current ? current->name() : "";
  if (currentName != m_currentScreenName)
    updateScreens();
}
