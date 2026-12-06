#ifndef STEREOSHIFT_H
#define STEREOSHIFT_H

#include <QString>
#include <QVector>

#include <stdint.h>

namespace StereoShift
{
  const int kEyeWidth = 320;
  const int kSearch = 48;
  const double kFloor = 0.02;

  QVector<int> blocks(const uint8_t* rgba, int eyeWidth, int height);

  class Meter
  {
  public:
    void reset();

    bool add(const QVector<int>& found, int eyeWidth);

    bool done() const { return m_done; }
    bool measured() const { return m_measured; }
    double shift() const { return m_shift; }
    const QString& reading() const { return m_reading; }

  private:
    QVector<int> m_found;
    int m_eyeWidth = 0;
    int m_tries = 0;
    int m_samples = 0;
    bool m_done = false;
    bool m_measured = false;
    double m_shift = 0.0;
    QString m_reading;
  };
}

#endif
