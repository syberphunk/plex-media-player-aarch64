#include "StereoShift.h"

#include <algorithm>
#include <cmath>

namespace
{
  const int kBlock = 16;
  const int kRise = 1;
  const float kTexture = 10.0f;
  const float kMatch = 8.0f;
  const int kBlocksPerSample = 8;
  const int kSamplesWanted = 5;
  const int kBlocksWanted = 120;
  const int kTriesAllowed = 40;

  float blockError(const QVector<float>& luma, int stride, int lx, int rx, int y, int ry)
  {
    float total = 0.0f;
    for (int row = 0; row < kBlock; ++row)
    {
      const float* a = luma.constData() + (y + row) * stride + lx;
      const float* b = luma.constData() + (ry + row) * stride + rx;
      for (int col = 0; col < kBlock; ++col)
        total += std::fabs(a[col] - b[col]);
    }
    return total / float(kBlock * kBlock);
  }

  int percentile(const QVector<int>& sorted, double p)
  {
    if (sorted.isEmpty())
      return 0;
    const int at = qBound(0, int(std::lround(p * (sorted.size() - 1))), int(sorted.size() - 1));
    return sorted[at];
  }
}

QVector<int> StereoShift::blocks(const uint8_t* rgba, int eyeWidth, int height)
{
  QVector<int> found;
  if (!rgba || eyeWidth < kBlock + 2 * kSearch + 2 || height < 4 * kBlock)
    return found;

  const int stride = eyeWidth * 2;
  QVector<float> luma(stride * height);
  for (int i = 0; i < stride * height; ++i)
    luma[i] = 0.2126f * rgba[i * 4] + 0.7152f * rgba[i * 4 + 1] + 0.0722f * rgba[i * 4 + 2];

  int first = -1;
  int last = -1;
  for (int y = 0; y < height; ++y)
  {
    float sum = 0.0f;
    for (int x = 0; x < eyeWidth; ++x)
      sum += luma[y * stride + x];
    if (sum / float(eyeWidth) > 6.0f)
    {
      if (first < 0)
        first = y;
      last = y;
    }
  }
  if (first < 0 || last - first < 4 * kBlock)
    return found;

  const int top = first + 4 + kRise;
  const int bottom = last - 4 - kRise;

  for (int y = top; y + kBlock <= bottom; y += kBlock)
  {
    for (int x = kSearch; x + kBlock + kSearch <= eyeWidth; x += kBlock)
    {
      float mean = 0.0f;
      for (int row = 0; row < kBlock; ++row)
        for (int col = 0; col < kBlock; ++col)
          mean += luma[(y + row) * stride + x + col];
      mean /= float(kBlock * kBlock);
      float spread = 0.0f;
      for (int row = 0; row < kBlock; ++row)
        for (int col = 0; col < kBlock; ++col)
        {
          const float d = luma[(y + row) * stride + x + col] - mean;
          spread += d * d;
        }
      if (std::sqrt(spread / float(kBlock * kBlock)) < kTexture)
        continue;

      float best = 1e9f;
      int bestDx = 0;
      int bestDy = 0;
      for (int dy = -kRise; dy <= kRise; ++dy)
        for (int dx = -kSearch; dx <= kSearch; dx += 2)
        {
          const float e = blockError(luma, stride, x, eyeWidth + x + dx, y, y + dy);
          if (e < best)
          {
            best = e;
            bestDx = dx;
            bestDy = dy;
          }
        }
      for (int dx = bestDx - 1; dx <= bestDx + 1; dx += 2)
      {
        if (dx < -kSearch || dx > kSearch)
          continue;
        const float e = blockError(luma, stride, x, eyeWidth + x + dx, y, y + bestDy);
        if (e < best)
        {
          best = e;
          bestDx = dx;
        }
      }
      if (best < kMatch)
        found.append(bestDx);
    }
  }

  return found;
}

void StereoShift::Meter::reset()
{
  m_found.clear();
  m_eyeWidth = 0;
  m_tries = 0;
  m_samples = 0;
  m_done = false;
  m_measured = false;
  m_shift = 0.0;
  m_reading.clear();
}

bool StereoShift::Meter::add(const QVector<int>& found, int eyeWidth)
{
  if (m_done || eyeWidth <= 0)
    return false;

  m_tries++;
  m_eyeWidth = eyeWidth;
  if (found.size() >= kBlocksPerSample)
  {
    m_samples++;
    m_found += found;
  }

  if (m_samples >= kSamplesWanted && m_found.size() >= kBlocksWanted)
  {
    QVector<int> sorted = m_found;
    std::sort(sorted.begin(), sorted.end());
    const int low = percentile(sorted, 0.05);
    const int middle = percentile(sorted, 0.5);
    const int high = percentile(sorted, 0.95);
    m_shift = double(middle) / double(eyeWidth);
    m_measured = true;
    m_done = true;
    m_reading = QStringLiteral("%1 blocks over %2 of %3 frames, right eye against left "
                               "p5 %4 median %5 p95 %6 of %7 px, %8%")
                  .arg(sorted.size())
                  .arg(m_samples)
                  .arg(m_tries)
                  .arg(low)
                  .arg(middle)
                  .arg(high)
                  .arg(eyeWidth)
                  .arg(m_shift * 100.0, 0, 'f', 2);
    return true;
  }

  if (m_tries >= kTriesAllowed)
  {
    m_done = true;
    m_reading = QStringLiteral("too little detail: %1 blocks over %2 of %3 frames")
                  .arg(m_found.size())
                  .arg(m_samples)
                  .arg(m_tries);
    return true;
  }

  return false;
}
