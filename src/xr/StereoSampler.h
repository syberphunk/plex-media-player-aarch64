#ifndef STEREOSAMPLER_H
#define STEREOSAMPLER_H

#include <QString>
#include <QVector>

#include <atomic>

#include "StereoFormat.h"
#include "StereoProbe.h"

namespace StereoSampler
{
  struct Source
  {
    QString url;
    QString verifyHost;
    QString userAgent;
    StereoFormat::Packing hint = StereoFormat::Packing::Unknown;
  };

  struct Result
  {
    bool opened = false;
    StereoProbe::Verdict picture = StereoProbe::Verdict::Pending;
    StereoFormat::Packing measuredAs = StereoFormat::Packing::Unknown;
    int frames = 0;
    int measured = 0;
    int flat = 0;
    bool offsetKnown = false;
    double offset = 0.0;
    bool noDepth = false;
    qint64 elapsedMs = 0;
    QString reading;
  };

  struct Eyes
  {
    const uint8_t* first = nullptr;
    const uint8_t* second = nullptr;
    int stride = 0;
    int width = 0;
    int height = 0;
  };

  struct Spread
  {
    int tiles = 0;
    double low = 0.0;
    double middle = 0.0;
    double high = 0.0;
  };

  Spread measure(const Eyes& eyes, QVector<double>* found);

  Result sample(const Source& source, const std::atomic<bool>& cancel);
}

#endif
