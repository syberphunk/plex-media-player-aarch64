#include "SessionEnv.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QSysInfo>
#include <QVector>

#include <cstring>

#if defined(Q_OS_LINUX) && __has_include(<linux/videodev2.h>)
#define PMP_HAVE_V4L2 1
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static QMap<QString, QString>* g_hostOsRelease = nullptr;

static QString g_graphicsEnvReport;
static QString g_v4l2DecodeReport;
static QStringList g_v4l2DecodeExcluded;
static int g_v4l2DecodeBitDepth = -1;

bool SessionEnv::insideGamescope()
{
  if (!qgetenv("GAMESCOPE_WAYLAND_DISPLAY").isEmpty())
    return true;

  const QString desktops = QString::fromLocal8Bit(qgetenv("XDG_CURRENT_DESKTOP"));
  for (const QString& name : desktops.split(':', Qt::SkipEmptyParts))
  {
    if (name.compare("gamescope", Qt::CaseInsensitive) == 0)
      return true;
  }

  return false;
}

bool SessionEnv::haveX11Display()
{
  return !qgetenv("DISPLAY").isEmpty();
}

bool SessionEnv::haveWaylandDisplay()
{
  return !qgetenv("WAYLAND_DISPLAY").isEmpty();
}

bool SessionEnv::insideFlatpak()
{
  return qEnvironmentVariableIsSet("FLATPAK_ID") || QFile::exists("/.flatpak-info");
}

QString SessionEnv::drmDriver()
{
  const QDir drm("/sys/class/drm");
  QStringList cards = drm.entryList({"card[0-9]*"}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
  for (const QString& card : cards)
  {
    const QString device = drm.absoluteFilePath(card) + "/device";
    const QString driver = QFileInfo(device + "/driver").symLinkTarget();
    if (!driver.isEmpty())
      return QFileInfo(driver).fileName();

    QFile uevent(device + "/uevent");
    if (uevent.open(QIODevice::ReadOnly | QIODevice::Text))
    {
      for (const QByteArray& line : uevent.readAll().split('\n'))
      {
        if (line.startsWith("DRIVER="))
          return QString::fromLatin1(line.mid(7)).trimmed();
      }
    }
  }
  return QString();
}

static int g_msmImportFixed = -2;
static QString g_msmImportReport;

static quint32 btfWord(const QByteArray& data, qsizetype at)
{
  quint32 value = 0;
  if (at >= 0 && at + 4 <= data.size())
    memcpy(&value, data.constData() + at, 4);
  return value;
}

static void readMsmImportFromRelease(const QString& why)
{
  static const char* const k_fixedBuilds[] = {"g72c2485b7cd2", "gf5f94df90970"};

  const QString release = QSysInfo::kernelVersion();
  const QStringList parts = release.section('-', 0, 0).split('.');
  const int major = parts.value(0).toInt();
  const int minor = parts.value(1).toInt();

  if (major > 7 || (major == 7 && minor >= 3))
  {
    g_msmImportFixed = 1;
    g_msmImportReport = QStringLiteral("kernel %1 is 7.3 or later, so it has the msm dma-buf import fix (%2)").arg(release, why);
    return;
  }
  for (const char* build : k_fixedBuilds)
  {
    if (release.contains(QLatin1String(build)))
    {
      g_msmImportFixed = 1;
      g_msmImportReport = QStringLiteral("kernel %1 is a build known to have the msm dma-buf import fix (%2)").arg(release, why);
      return;
    }
  }
  g_msmImportFixed = -1;
  g_msmImportReport = QStringLiteral("kernel %1 is not known to have the msm dma-buf import fix (%2)").arg(release, why);
}

static void readMsmImport()
{
  g_msmImportFixed = -1;

  QFile file("/sys/kernel/btf/vmlinux");
  if (!file.open(QIODevice::ReadOnly))
  {
    readMsmImportFromRelease(QStringLiteral("no kernel type information: %1").arg(file.errorString()));
    return;
  }
  const QByteArray data = file.readAll();
  if (data.size() < 24 || (btfWord(data, 0) & 0xffff) != 0xeb9f)
  {
    g_msmImportReport = QStringLiteral("kernel type information is unreadable");
    return;
  }

  const quint32 hdrLen = btfWord(data, 4);
  const qsizetype typeStart = hdrLen + btfWord(data, 8);
  const qsizetype typeEnd = typeStart + btfWord(data, 12);
  const qsizetype strStart = hdrLen + btfWord(data, 16);
  const qsizetype strEnd = strStart + btfWord(data, 20);
  if (typeEnd > data.size() || strEnd > data.size())
  {
    g_msmImportReport = QStringLiteral("kernel type information is truncated");
    return;
  }

  auto name = [&](quint32 off) -> QByteArray {
    if (strStart + off >= strEnd)
      return QByteArray();
    return QByteArray(data.constData() + strStart + off);
  };

  QVector<qsizetype> types;
  types << 0;
  qsizetype funcAt = -1;
  for (qsizetype at = typeStart; at + 12 <= typeEnd;)
  {
    types << at;
    const quint32 info = btfWord(data, at + 4);
    const quint32 kind = (info >> 24) & 0x1f;
    const quint32 vlen = info & 0xffff;
    if (kind == 12 && funcAt < 0 && name(btfWord(data, at)) == "msm_gem_import")
      funcAt = at;
    at += 12;
    switch (kind)
    {
      case 1: case 14: case 17: at += 4; break;
      case 3: at += 12; break;
      case 4: case 5: case 15: case 19: at += 12 * qsizetype(vlen); break;
      case 6: case 13: at += 8 * qsizetype(vlen); break;
      case 2: case 7: case 8: case 9: case 10: case 11: case 12: case 16: case 18: break;
      default:
        g_msmImportReport = QStringLiteral("kernel type information has an unknown kind %1").arg(kind);
        return;
    }
  }

  if (funcAt < 0)
  {
    g_msmImportReport = QStringLiteral("the kernel has no msm_gem_import");
    return;
  }

  auto type = [&](quint32 id) -> qsizetype { return id < quint32(types.size()) ? types[id] : -1; };
  auto kindOf = [&](qsizetype at) -> quint32 { return (btfWord(data, at + 4) >> 24) & 0x1f; };

  const qsizetype proto = type(btfWord(data, funcAt + 8));
  if (proto < 0 || kindOf(proto) != 13 || (btfWord(data, proto + 4) & 0xffff) < 2)
  {
    g_msmImportReport = QStringLiteral("msm_gem_import has an unexpected prototype");
    return;
  }

  qsizetype arg = type(btfWord(data, proto + 12 + 8 + 4));
  bool pointer = false;
  while (arg >= 0)
  {
    const quint32 kind = kindOf(arg);
    if (kind == 2 && !pointer)
      pointer = true;
    else if ((kind < 8 || kind > 11) && kind != 18)
      break;
    arg = type(btfWord(data, arg + 8));
  }

  const quint32 kind = arg >= 0 ? kindOf(arg) : 0;
  const QByteArray target = (pointer && (kind == 4 || kind == 7)) ? name(btfWord(data, arg)) : QByteArray();
  if (target == "dma_buf_attachment")
  {
    g_msmImportFixed = 1;
    g_msmImportReport = QStringLiteral("msm_gem_import takes struct dma_buf_attachment *, the dma-buf import fix is present");
  }
  else if (target == "dma_buf")
  {
    g_msmImportFixed = 0;
    g_msmImportReport = QStringLiteral("msm_gem_import takes struct dma_buf *, the dma-buf import fix is absent");
  }
  else
  {
    g_msmImportReport = QStringLiteral("msm_gem_import's second argument is %1").arg(
      target.isEmpty() ? QStringLiteral("unrecognised") : QString::fromLatin1(target));
  }
}

int SessionEnv::msmImportFixed()
{
  if (g_msmImportFixed == -2)
    readMsmImport();
  return g_msmImportFixed;
}

QString SessionEnv::msmImportReport()
{
  msmImportFixed();
  return g_msmImportReport;
}

#ifdef PMP_HAVE_V4L2

#ifndef V4L2_PIX_FMT_AV1
#define V4L2_PIX_FMT_AV1 v4l2_fourcc('A', 'V', '0', '1')
#endif

static const struct { unsigned int fourcc; const char* codec; } k_v4l2CodedFormats[] = {
#ifdef V4L2_PIX_FMT_H264
  {V4L2_PIX_FMT_H264, "h264"},
#endif
#ifdef V4L2_PIX_FMT_HEVC
  {V4L2_PIX_FMT_HEVC, "hevc"},
#endif
#ifdef V4L2_PIX_FMT_VP9
  {V4L2_PIX_FMT_VP9, "vp9"},
#endif
  {V4L2_PIX_FMT_AV1, "av1"},
#ifdef V4L2_PIX_FMT_VP8
  {V4L2_PIX_FMT_VP8, "vp8"},
#endif
#ifdef V4L2_PIX_FMT_MPEG2
  {V4L2_PIX_FMT_MPEG2, "mpeg2"},
#endif
#ifdef V4L2_PIX_FMT_MPEG4
  {V4L2_PIX_FMT_MPEG4, "mpeg4"},
#endif
#ifdef V4L2_PIX_FMT_MPEG1
  {V4L2_PIX_FMT_MPEG1, "mpeg1"},
#endif
#ifdef V4L2_PIX_FMT_H263
  {V4L2_PIX_FMT_H263, "h263"},
#endif
#ifdef V4L2_PIX_FMT_VC1_ANNEX_G
  {V4L2_PIX_FMT_VC1_ANNEX_G, "vc1"},
#endif
};

#define PMP_FOURCC(a, b, c, d) \
  ((unsigned int)(a) | ((unsigned int)(b) << 8) | ((unsigned int)(c) << 16) | ((unsigned int)(d) << 24))

static const struct { unsigned int fourcc; int depth; } k_v4l2DeepRawFormats[] = {
  {PMP_FOURCC('Q', '1', '0', 'C'), 10},
  {PMP_FOURCC('P', '0', '1', '0'), 10},
  {PMP_FOURCC('P', 'M', '1', '0'), 10},
  {PMP_FOURCC('N', 'V', '1', '5'), 10},
  {PMP_FOURCC('R', 'K', '2', '0'), 10},
  {PMP_FOURCC('Y', '0', '1', '0'), 10},
  {PMP_FOURCC('A', 'R', '3', '0'), 10},
  {PMP_FOURCC('A', 'B', '3', '0'), 10},
  {PMP_FOURCC('X', 'R', '3', '0'), 10},
  {PMP_FOURCC('X', 'B', '3', '0'), 10},
  {PMP_FOURCC('P', '0', '1', '2'), 12},
  {PMP_FOURCC('P', 'M', '1', '2'), 12},
  {PMP_FOURCC('Y', '0', '1', '2'), 12},
  {PMP_FOURCC('P', '0', '1', '6'), 16},
  {PMP_FOURCC('P', 'M', '1', '6'), 16},
};

static int v4l2Ioctl(int fd, unsigned long request, void* arg)
{
  int result;
  do
  {
    result = ioctl(fd, request, arg);
  } while (result == -1 && errno == EINTR);
  return result;
}

static void collectV4l2CodedFormats(int fd, unsigned int bufferType, QSet<unsigned int>& formats)
{
  for (unsigned int index = 0;; index++)
  {
    struct v4l2_fmtdesc desc = {};
    desc.index = index;
    desc.type = bufferType;
    if (v4l2Ioctl(fd, VIDIOC_ENUM_FMT, &desc) == -1)
      return;
    formats.insert(desc.pixelformat);
  }
}

static QStringList probeV4l2DecodeCodecs(QStringList& report, QStringList& problems, int& bitDepth)
{
  QStringList codecs;
  bitDepth = 0;

  DIR* dev = opendir("/dev");
  if (!dev)
  {
    problems << QString("cannot read /dev: %1").arg(QString::fromLocal8Bit(strerror(errno)));
    return codecs;
  }

  QStringList nodes;
  for (struct dirent* entry = readdir(dev); entry; entry = readdir(dev))
  {
    if (strncmp(entry->d_name, "video", 5) == 0)
      nodes << QString("/dev/") + QString::fromLocal8Bit(entry->d_name);
  }
  closedir(dev);
  nodes.sort();

  if (nodes.isEmpty())
  {
    problems << QString("no /dev/video* nodes present");
    return codecs;
  }

  QSet<quint64> devices;
  QMap<QString, int> openErrors;

  for (const QString& path : nodes)
  {
    struct stat info = {};
    if (stat(QFile::encodeName(path).constData(), &info) == 0 && S_ISCHR(info.st_mode))
    {
      const quint64 rdev = (quint64)info.st_rdev;
      if (devices.contains(rdev))
        continue;
      devices.insert(rdev);
    }

    const int fd = open(QFile::encodeName(path).constData(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
      openErrors[QString::fromLocal8Bit(strerror(errno))]++;
      continue;
    }

    struct v4l2_capability cap = {};
    if (v4l2Ioctl(fd, VIDIOC_QUERYCAP, &cap) == -1)
    {
      close(fd);
      continue;
    }

    const unsigned int caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps
                                                                       : cap.capabilities;
    if (!(caps & (V4L2_CAP_VIDEO_M2M | V4L2_CAP_VIDEO_M2M_MPLANE)))
    {
      close(fd);
      continue;
    }

    QSet<unsigned int> formats;
    collectV4l2CodedFormats(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT, formats);
    collectV4l2CodedFormats(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, formats);

    QSet<unsigned int> rawFormats;
    collectV4l2CodedFormats(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE, rawFormats);
    collectV4l2CodedFormats(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, rawFormats);
    close(fd);

    QStringList found;
    for (const auto& entry : k_v4l2CodedFormats)
    {
      if (!formats.contains(entry.fourcc))
        continue;
      found << QString::fromLatin1(entry.codec);
      if (!codecs.contains(QString::fromLatin1(entry.codec)))
        codecs << QString::fromLatin1(entry.codec);
    }

    if (found.isEmpty())
      continue;

    int depth = rawFormats.isEmpty() ? 0 : 8;
    for (const auto& entry : k_v4l2DeepRawFormats)
    {
      if (rawFormats.contains(entry.fourcc) && entry.depth > depth)
        depth = entry.depth;
    }
    if (depth > bitDepth)
      bitDepth = depth;

    report << QString("%1 (%2) %3 up to %4 bit").arg(path,
                                                     QString::fromLatin1((const char*)cap.driver),
                                                     found.join(','),
                                                     QString::number(depth));
  }

  for (auto it = openErrors.constBegin(); it != openErrors.constEnd(); ++it)
  {
    problems << QString("%1 node%2: %3").arg(QString::number(it.value()),
                                             it.value() == 1 ? QString() : QString("s"),
                                             it.key());
  }

  return codecs;
}

#endif

QStringList SessionEnv::v4l2DecodeCodecs()
{
  static bool probed = false;
  static QStringList codecs;

  if (probed)
    return codecs;
  probed = true;

  g_v4l2DecodeBitDepth = 0;

  if (qEnvironmentVariableIsSet("PMP_NO_V4L2_DECODE"))
  {
    g_v4l2DecodeReport = "disabled by PMP_NO_V4L2_DECODE";
    return codecs;
  }

#ifdef PMP_HAVE_V4L2
  QStringList report;
  QStringList problems;
  codecs = probeV4l2DecodeCodecs(report, problems, g_v4l2DecodeBitDepth);

  const QString only = QString::fromLatin1(qgetenv("PMP_V4L2_DECODE_CODECS")).trimmed();
  if (!only.isEmpty())
  {
    const QStringList wanted = only.split(',', Qt::SkipEmptyParts);
    for (const QString& codec : codecs)
    {
      if (!wanted.contains(codec, Qt::CaseInsensitive))
        g_v4l2DecodeExcluded << codec;
    }
  }

  for (const QString& codec : g_v4l2DecodeExcluded)
    codecs.removeAll(codec);

  if (!report.isEmpty())
    g_v4l2DecodeReport = report.join("; ");
  else if (!problems.isEmpty())
    g_v4l2DecodeReport = QString("no stateful decoder found (%1)").arg(problems.join("; "));
  else
    g_v4l2DecodeReport = "no stateful decoder found";
#else
  g_v4l2DecodeReport = "not built with V4L2 support";
#endif

  return codecs;
}

int SessionEnv::v4l2DecodeBitDepth()
{
  v4l2DecodeCodecs();
  return g_v4l2DecodeBitDepth < 0 ? 0 : g_v4l2DecodeBitDepth;
}

QString SessionEnv::v4l2DecodeReport()
{
  v4l2DecodeCodecs();
  return g_v4l2DecodeReport;
}

QStringList SessionEnv::v4l2DecodeExcludedCodecs()
{
  v4l2DecodeCodecs();
  return g_v4l2DecodeExcluded;
}

static bool haveVulkanIcd(const QString& nameFilter)
{
  QStringList dirs = {"/usr/share/vulkan/icd.d", "/usr/lib/vulkan/icd.d",
                      "/usr/local/share/vulkan/icd.d"};

  const QString dataDirs = QString::fromLocal8Bit(qgetenv("XDG_DATA_DIRS"));
  for (const QString& dir : dataDirs.split(':', Qt::SkipEmptyParts))
    dirs << dir + "/vulkan/icd.d";

  const QDir libDir("/usr/lib");
  for (const QString& triplet : libDir.entryList({"*-linux-gnu*"}, QDir::Dirs | QDir::NoDotAndDotDot))
  {
    const QDir glDir("/usr/lib/" + triplet + "/GL");
    for (const QString& variant : glDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
      const QString base = glDir.absoluteFilePath(variant);
      dirs << base + "/vulkan/icd.d" << base + "/lib/vulkan/icd.d"
           << base + "/share/vulkan/icd.d";
    }
  }

  for (const QString& dir : dirs)
  {
    if (!QDir(dir).entryList({nameFilter}, QDir::Files).isEmpty())
      return true;
  }
  return false;
}

void SessionEnv::sanitizeGraphicsEnv()
{
  QStringList report;

  const QString driver = drmDriver();
  const bool adreno = driver.startsWith("msm");
  const bool armFlatpak = insideFlatpak() && QSysInfo::buildCpuArchitecture() == "arm64";
  const bool clampTarget = adreno || armFlatpak;
  const bool driverFromEnv = qEnvironmentVariableIsSet("MESA_LOADER_DRIVER_OVERRIDE");

  if (insideFlatpak() && !qEnvironmentVariableIsSet("PMP_KEEP_MESA_OVERRIDES"))
  {
    if (clampTarget)
    {
      const struct { const char* name; const char* value; } clamps[] = {
        {"MESA_GL_VERSION_OVERRIDE", "4.3"},
        {"MESA_GLSL_VERSION_OVERRIDE", "430"},
      };

      for (const auto& clamp : clamps)
      {
        if (qEnvironmentVariableIsSet(clamp.name))
          continue;
        qputenv(clamp.name, clamp.value);
        report << QString("%1=%2 (the GL version the platform exposes to every "
                          "other client)").arg(clamp.name, clamp.value);
      }
    }
    else
    {
      for (const char* var : {"MESA_GL_VERSION_OVERRIDE", "MESA_GLSL_VERSION_OVERRIDE"})
      {
        if (qEnvironmentVariableIsSet(var))
        {
          report << QString("unset %1 (was %2; host value, foreign driver)")
                      .arg(var, QString::fromLocal8Bit(qgetenv(var)));
          qunsetenv(var);
        }
      }
    }

    for (const char* var : {"VK_ICD_FILENAMES", "VK_DRIVER_FILES"})
    {
      const QString value = QString::fromLocal8Bit(qgetenv(var));
      if (!value.isEmpty())
      {
        bool resolves = false;
        for (const QString& path : value.split(':', Qt::SkipEmptyParts))
          resolves = resolves || QFile::exists(path);
        if (!resolves)
        {
          report << QString("unset %1 (was %2; no such file in the sandbox)").arg(var, value);
          qunsetenv(var);
        }
      }
    }
  }

  if (clampTarget && !driverFromEnv && !qEnvironmentVariableIsSet("PMP_KEEP_MESA_OVERRIDES"))
  {
    const QString icd = haveVulkanIcd("*freedreno*.json") ? QString("freedreno")
                      : haveVulkanIcd("*_icd*.json") ? QString("generic")
                      : QString();
    if (!icd.isEmpty())
    {
      qputenv("MESA_LOADER_DRIVER_OVERRIDE", "zink");
      report << QString("MESA_LOADER_DRIVER_OVERRIDE=zink (%1 Vulkan ICD; the "
                        "gallium driver mis-renders the compositor)").arg(icd);
    }
    else
    {
      report << "no Vulkan ICD in the sandbox, leaving the GL driver to Mesa";
    }
  }

  report << QString("drm-driver=%1").arg(driver.isEmpty() ? QString("(none)") : driver);
  report << QString("arch=%1").arg(QSysInfo::buildCpuArchitecture());

  if (driverFromEnv)
  {
    report << QString("MESA_LOADER_DRIVER_OVERRIDE=%1 (from the environment)")
                .arg(QString::fromLocal8Bit(qgetenv("MESA_LOADER_DRIVER_OVERRIDE")));
  }

  g_graphicsEnvReport = report.join("; ");
}

QString SessionEnv::graphicsEnvReport()
{
  return g_graphicsEnvReport;
}

static const char* const g_steamLaunchVars[] = {
  "SteamGameId", "SteamOverlayGameId", "SteamClientLaunch", "SteamAppId"
};

bool SessionEnv::launchedFromSteam()
{
  for (const char* var : g_steamLaunchVars)
  {
    const QString value = QString::fromLocal8Bit(qgetenv(var)).trimmed();
    if (!value.isEmpty() && value != QLatin1String("0"))
      return true;
  }
  return false;
}

QString SessionEnv::steamGameId()
{
  for (const char* var : {"SteamGameId", "SteamOverlayGameId"})
  {
    const QString value = QString::fromLocal8Bit(qgetenv(var)).trimmed();
    if (!value.isEmpty() && value != QLatin1String("0"))
      return value;
  }
  return QString();
}

QString SessionEnv::steamEnvReport()
{
  QStringList parts;
  for (const char* var : g_steamLaunchVars)
  {
    if (qEnvironmentVariableIsSet(var))
      parts << QString("%1=%2").arg(var, QString::fromLocal8Bit(qgetenv(var)));
  }
  for (const char* var : {"SteamEnv", "SteamStreamingHardwareEncodingNVIDIA",
                          "STEAM_COMPAT_APP_ID", "STEAM_COMPAT_CLIENT_INSTALL_PATH",
                          "SDL_GAMECONTROLLERCONFIG"})
  {
    if (qEnvironmentVariableIsSet(var))
      parts << QString("%1=set").arg(var);
  }
  return parts.join(" ");
}

QString SessionEnv::hostOsRelease(const QString& key)
{
  if (!g_hostOsRelease)
  {
    g_hostOsRelease = new QMap<QString, QString>();

    QStringList candidates;
    if (insideFlatpak())
      candidates << QStringLiteral("/run/host/os-release");
    candidates << QStringLiteral("/etc/os-release")
               << QStringLiteral("/usr/lib/os-release");

    for (const QString& path : candidates)
    {
      QFile file(path);
      if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        continue;

      while (!file.atEnd())
      {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        const int split = line.indexOf('=');
        if (split < 1 || line.startsWith('#'))
          continue;

        QString value = line.mid(split + 1).trimmed();
        if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"'))
          value = value.mid(1, value.size() - 2);

        g_hostOsRelease->insert(line.left(split).trimmed(), value);
      }

      if (!g_hostOsRelease->isEmpty())
        break;
    }
  }

  return g_hostOsRelease->value(key);
}

QString SessionEnv::hostOsVersion()
{
  return hostOsRelease(QStringLiteral("VERSION_ID"));
}

QString SessionEnv::hostOsBuild()
{
  return hostOsRelease(QStringLiteral("BUILD_ID"));
}

QString SessionEnv::hostOsReport()
{
  const QString name = hostOsRelease(QStringLiteral("NAME"));
  const QString version = hostOsVersion();
  const QString build = hostOsBuild();
  const QString variant = hostOsRelease(QStringLiteral("VARIANT_ID"));

  if (name.isEmpty() && version.isEmpty())
    return QStringLiteral("unreadable");

  QStringList parts;
  parts << QString("%1 %2").arg(name.isEmpty() ? QStringLiteral("unnamed") : name,
                                version.isEmpty() ? QStringLiteral("(no VERSION_ID)") : version)
             .trimmed();
  if (!build.isEmpty())
    parts << QString("build %1").arg(build);
  if (!variant.isEmpty())
    parts << QString("variant %1").arg(variant);
  return parts.join(", ");
}

QString SessionEnv::description()
{
  QStringList parts;
  parts << QString("session-type=%1").arg(QString::fromLocal8Bit(qgetenv("XDG_SESSION_TYPE")));
  parts << QString("desktop=%1").arg(QString::fromLocal8Bit(qgetenv("XDG_CURRENT_DESKTOP")));
  parts << QString("DISPLAY=%1").arg(QString::fromLocal8Bit(qgetenv("DISPLAY")));
  parts << QString("WAYLAND_DISPLAY=%1").arg(QString::fromLocal8Bit(qgetenv("WAYLAND_DISPLAY")));
  parts << QString("gamescope=%1").arg(insideGamescope() ? "yes" : "no");
  parts << QString("steam-launch=%1").arg(launchedFromSteam() ? "yes" : "no");
  parts << QString("host-os=%1").arg(hostOsReport());
  const QString steam = steamEnvReport();
  if (!steam.isEmpty())
    parts << steam;
  return parts.join(" ");
}
