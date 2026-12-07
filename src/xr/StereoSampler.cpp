#include "StereoSampler.h"

#include <QElapsedTimer>
#include <QStringList>

#include <algorithm>
#include <cmath>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

namespace
{
  const int kFrames = 12;
  const double kFirst = 0.06;
  const double kLast = 0.88;
  const qint64 kDeadlineMs = 15000;
  const int kPacketsPerSeek = 600;
  const float kTexture = 14.0f;
  const double kUnique = 0.5;
  const int kTilesPerFrame = 8;
  const int kFramesWanted = 4;
  const int kTilesWanted = 60;

  struct Interrupt
  {
    const std::atomic<bool>* cancel = nullptr;
    QElapsedTimer clock;
  };

  int interrupted(void* opaque)
  {
    const Interrupt* state = static_cast<const Interrupt*>(opaque);
    return state->cancel->load() || state->clock.elapsed() > kDeadlineMs ? 1 : 0;
  }

  bool copyLuma(const AVFrame* frame, QVector<uint8_t>* luma)
  {
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(AVPixelFormat(frame->format));
    if (!desc || (desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_HWACCEL |
                                 AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BITSTREAM)))
      return false;

    const AVComponentDescriptor& comp = desc->comp[0];
    if (comp.depth < 8 || comp.depth > 16 || comp.shift != 0)
      return false;

    const int width = frame->width;
    const int height = frame->height;
    const bool wide = comp.depth > 8;
    const bool big = desc->flags & AV_PIX_FMT_FLAG_BE;
    const int drop = comp.depth - 8;

    luma->resize(width * height);
    for (int y = 0; y < height; ++y)
    {
      const uint8_t* row = frame->data[comp.plane] + qint64(y) * frame->linesize[comp.plane] +
                           comp.offset;
      uint8_t* out = luma->data() + y * width;
      if (!wide)
      {
        for (int x = 0; x < width; ++x)
          out[x] = row[x * comp.step];
      }
      else
      {
        for (int x = 0; x < width; ++x)
        {
          const uint8_t* at = row + x * comp.step;
          const int value = big ? (at[0] << 8) | at[1] : at[0] | (at[1] << 8);
          out[x] = uint8_t(qMin(255, value >> drop));
        }
      }
    }
    return true;
  }

  QVector<uint8_t> grid(const QVector<uint8_t>& luma, int width, int height)
  {
    const int gw = StereoProbe::kGridWidth;
    const int gh = StereoProbe::kGridHeight;
    QVector<uint8_t> rgba(gw * gh * 4, 255);
    for (int gy = 0; gy < gh; ++gy)
    {
      const int y0 = gy * height / gh;
      const int y1 = qMax(y0 + 1, (gy + 1) * height / gh);
      for (int gx = 0; gx < gw; ++gx)
      {
        const int x0 = gx * width / gw;
        const int x1 = qMax(x0 + 1, (gx + 1) * width / gw);
        qint64 total = 0;
        for (int y = y0; y < y1; ++y)
        {
          const uint8_t* row = luma.constData() + y * width;
          for (int x = x0; x < x1; ++x)
            total += row[x];
        }
        const uint8_t value = uint8_t(total / (qint64(y1 - y0) * (x1 - x0)));
        uint8_t* out = rgba.data() + (gy * gw + gx) * 4;
        out[0] = value;
        out[1] = value;
        out[2] = value;
      }
    }
    return rgba;
  }

  double percentile(const QVector<double>& sorted, double p)
  {
    if (sorted.isEmpty())
      return 0.0;
    const int at = qBound(0, int(std::lround(p * (sorted.size() - 1))), int(sorted.size() - 1));
    return sorted[at];
  }

  QString packingName(StereoFormat::Packing packing)
  {
    if (packing == StereoFormat::Packing::SideBySide)
      return QStringLiteral("side by side");
    if (packing == StereoFormat::Packing::OverUnder)
      return QStringLiteral("over-under");
    return QStringLiteral("2D");
  }
}

StereoSampler::Spread StereoSampler::measure(const Eyes& eyes, QVector<double>* found)
{
  Spread spread;
  const int tile = qBound(16, eyes.width / 20, 64);
  const int step = tile * 4 / 3;
  const int search = eyes.width / 10;
  if (!eyes.first || !eyes.second || search < 8 || eyes.width < tile + 2 * search ||
      eyes.height < 3 * tile)
    return spread;

  QVector<double> local;
  QVector<qint64> errors(2 * search + 1);
  const int rows = tile / 2;

  for (int y = tile; y + 2 * tile <= eyes.height; y += step)
  {
    for (int x = search; x + tile + search <= eyes.width; x += step)
    {
      qint64 sum = 0;
      qint64 squares = 0;
      for (int r = 0; r < tile; r += 2)
      {
        const uint8_t* a = eyes.first + qint64(y + r) * eyes.stride + x;
        for (int c = 0; c < tile; ++c)
        {
          sum += a[c];
          squares += a[c] * a[c];
        }
      }
      const double count = double(rows * tile);
      const double mean = double(sum) / count;
      if (std::sqrt(qMax(0.0, double(squares) / count - mean * mean)) < kTexture)
        continue;

      for (int s = -search; s <= search; ++s)
      {
        qint64 error = 0;
        for (int r = 0; r < tile; r += 2)
        {
          const uint8_t* a = eyes.first + qint64(y + r) * eyes.stride + x;
          const uint8_t* b = eyes.second + qint64(y + r) * eyes.stride + x + s;
          for (int c = 0; c < tile; ++c)
            error += std::abs(int(a[c]) - int(b[c]));
        }
        errors[s + search] = error;
      }

      int best = 0;
      for (int i = 1; i < errors.size(); ++i)
        if (errors[i] < errors[best])
          best = i;
      qint64 far = -1;
      for (int i = 0; i < errors.size(); ++i)
        if (std::abs(i - best) > 3 && (far < 0 || errors[i] < far))
          far = errors[i];
      if (far <= 0 || double(errors[best]) >= kUnique * double(far))
        continue;

      double at = double(best - search);
      if (best > 0 && best + 1 < errors.size())
      {
        const double before = double(errors[best - 1]);
        const double here = double(errors[best]);
        const double after = double(errors[best + 1]);
        const double bend = before - 2.0 * here + after;
        if (bend > 0.0)
          at += qBound(-0.5, (before - after) / (2.0 * bend), 0.5);
      }
      local.append(at);
    }
  }

  spread.tiles = int(local.size());
  if (local.isEmpty())
    return spread;

  if (found)
    *found += local;
  std::sort(local.begin(), local.end());
  spread.low = percentile(local, 0.05);
  spread.middle = percentile(local, 0.5);
  spread.high = percentile(local, 0.95);
  return spread;
}

StereoSampler::Result StereoSampler::sample(const Source& source, const std::atomic<bool>& cancel)
{
  Result result;
  Interrupt interrupt;
  interrupt.cancel = &cancel;
  interrupt.clock.start();

  AVFormatContext* format = avformat_alloc_context();
  if (!format)
  {
    result.reading = QStringLiteral("out of memory");
    return result;
  }
  format->interrupt_callback.callback = interrupted;
  format->interrupt_callback.opaque = &interrupt;

  AVDictionary* options = nullptr;
  av_dict_set(&options, "rw_timeout", "5000000", 0);
  if (!source.userAgent.isEmpty())
    av_dict_set(&options, "user_agent", source.userAgent.toUtf8().constData(), 0);
  if (!source.verifyHost.isEmpty())
    av_dict_set(&options, "verifyhost", source.verifyHost.toUtf8().constData(), 0);

  const int opened = avformat_open_input(&format, source.url.toUtf8().constData(), nullptr,
                                         &options);
  av_dict_free(&options);
  if (opened < 0)
  {
    char text[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(opened, text, sizeof(text));
    result.reading = QStringLiteral("cannot open the file: %1").arg(QString::fromUtf8(text));
    result.elapsedMs = interrupt.clock.elapsed();
    return result;
  }
  result.opened = true;

  AVStream* stream = nullptr;
  for (unsigned i = 0; i < format->nb_streams; ++i)
  {
    AVStream* candidate = format->streams[i];
    if (candidate->codecpar->codec_type != AVMEDIA_TYPE_VIDEO ||
        (candidate->disposition & AV_DISPOSITION_ATTACHED_PIC))
      continue;
    if (!stream || qint64(candidate->codecpar->width) * candidate->codecpar->height >
                     qint64(stream->codecpar->width) * stream->codecpar->height)
      stream = candidate;
  }

  if (stream && (stream->codecpar->width <= 0 || format->duration <= 0) &&
      avformat_find_stream_info(format, nullptr) < 0)
    stream = nullptr;

  const AVCodec* codec = stream ? avcodec_find_decoder(stream->codecpar->codec_id) : nullptr;
  AVCodecContext* decoder = codec ? avcodec_alloc_context3(codec) : nullptr;
  if (decoder && avcodec_parameters_to_context(decoder, stream->codecpar) >= 0)
  {
    decoder->thread_count = 4;
    decoder->thread_type = FF_THREAD_SLICE;
    decoder->skip_frame = AVDISCARD_NONKEY;
    if (avcodec_open2(decoder, codec, nullptr) < 0)
      avcodec_free_context(&decoder);
  }
  else
  {
    avcodec_free_context(&decoder);
  }

  qint64 duration = format->duration;
  if (duration <= 0 && stream && stream->duration > 0)
    duration = av_rescale_q(stream->duration, stream->time_base, AVRational{1, AV_TIME_BASE});

  if (!decoder || duration <= 0)
  {
    result.reading = !decoder ? QStringLiteral("no video stream it can decode")
                              : QStringLiteral("the file has no known length");
    avcodec_free_context(&decoder);
    avformat_close_input(&format);
    result.elapsedMs = interrupt.clock.elapsed();
    return result;
  }

  for (unsigned i = 0; i < format->nb_streams; ++i)
    format->streams[i]->discard = format->streams[i] == stream ? AVDISCARD_NONKEY : AVDISCARD_ALL;

  QVector<QVector<uint8_t>> frames;
  int width = 0;
  int height = 0;
  StereoProbe::Detector detector;
  AVPacket* packet = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();

  for (int n = 0; n < kFrames && packet && frame && !interrupted(&interrupt); ++n)
  {
    const double at = kFirst + (kLast - kFirst) * double(n) / double(kFrames - 1);
    const qint64 target = format->start_time != AV_NOPTS_VALUE && format->start_time > 0
                            ? format->start_time + qint64(at * double(duration))
                            : qint64(at * double(duration));
    if (av_seek_frame(format, -1, target, AVSEEK_FLAG_BACKWARD) < 0)
      continue;
    avcodec_flush_buffers(decoder);

    bool got = false;
    bool ended = false;
    for (int packets = 0; !got && packets < kPacketsPerSeek; ++packets)
    {
      if (!ended)
      {
        const int read = av_read_frame(format, packet);
        if (read < 0)
        {
          ended = true;
          avcodec_send_packet(decoder, nullptr);
        }
        else
        {
          if (packet->stream_index == stream->index)
            avcodec_send_packet(decoder, packet);
          av_packet_unref(packet);
        }
      }

      const int received = avcodec_receive_frame(decoder, frame);
      if (received == 0)
      {
        QVector<uint8_t> luma;
        if ((width == 0 || (frame->width == width && frame->height == height)) &&
            copyLuma(frame, &luma))
        {
          width = frame->width;
          height = frame->height;
          frames.append(luma);
          got = true;
        }
        av_frame_unref(frame);
      }
      else if (received == AVERROR_EOF || (ended && received == AVERROR(EAGAIN)))
      {
        break;
      }
    }
    result.frames++;

    if (got && width >= 8 && height >= 8)
    {
      const QVector<uint8_t> small = grid(frames.last(), width, height);
      detector.add(small.constData(), StereoProbe::kGridWidth, StereoProbe::kGridHeight);
    }
  }

  av_frame_free(&frame);
  av_packet_free(&packet);
  avcodec_free_context(&decoder);
  avformat_close_input(&format);

  if (cancel.load())
  {
    result.reading = QStringLiteral("cancelled");
    result.elapsedMs = interrupt.clock.elapsed();
    return result;
  }

  if (detector.decided())
    result.picture = detector.verdict();
  else if (detector.samples() >= kFramesWanted)
    result.picture = StereoProbe::Verdict::Mono;

  StereoFormat::Packing packing = StereoFormat::Packing::Unknown;
  if (result.picture == StereoProbe::Verdict::SideBySide)
    packing = StereoFormat::Packing::SideBySide;
  else if (result.picture == StereoProbe::Verdict::OverUnder)
    packing = StereoFormat::Packing::OverUnder;
  else if (source.hint == StereoFormat::Packing::SideBySide ||
           source.hint == StereoFormat::Packing::OverUnder)
    packing = source.hint;

  QString pictureText = QStringLiteral("undecided");
  if (result.picture == StereoProbe::Verdict::SideBySide)
    pictureText = QStringLiteral("side by side");
  else if (result.picture == StereoProbe::Verdict::OverUnder)
    pictureText = QStringLiteral("over-under");
  else if (result.picture == StereoProbe::Verdict::Mono)
    pictureText = QStringLiteral("2D");

  result.reading = QStringLiteral("%1 of %2 frames decoded, picture %3")
                     .arg(frames.size())
                     .arg(result.frames)
                     .arg(pictureText);

  if (packing == StereoFormat::Packing::Unknown || frames.isEmpty())
  {
    result.elapsedMs = interrupt.clock.elapsed();
    return result;
  }

  result.measuredAs = packing;
  const bool across = packing == StereoFormat::Packing::SideBySide;
  const int eyeWidth = across ? width / 2 : width;
  const double tolerance = qMax(1.0, double(eyeWidth) / 960.0);
  QVector<double> flatMiddles;
  QVector<double> pooled;
  QStringList perFrame;

  for (const QVector<uint8_t>& luma : frames)
  {
    if (cancel.load())
      break;
    Eyes eyes;
    eyes.first = luma.constData();
    eyes.second = across ? luma.constData() + width / 2 : luma.constData() + (height / 2) * width;
    eyes.stride = width;
    eyes.width = eyeWidth;
    eyes.height = across ? height : height / 2;

    const Spread spread = measure(eyes, &pooled);
    if (spread.tiles < kTilesPerFrame)
    {
      perFrame << QStringLiteral("-");
      continue;
    }
    result.measured++;
    const bool flat = spread.high - spread.low <= tolerance;
    if (flat)
    {
      result.flat++;
      flatMiddles.append(spread.middle);
    }
    perFrame << QStringLiteral("%1/%2/%3%4")
                  .arg(spread.low, 0, 'f', 1)
                  .arg(spread.middle, 0, 'f', 1)
                  .arg(spread.high, 0, 'f', 1)
                  .arg(flat ? QStringLiteral("=") : QString());
  }

  if (cancel.load())
  {
    result.reading = QStringLiteral("cancelled");
    result.elapsedMs = interrupt.clock.elapsed();
    return result;
  }

  std::sort(pooled.begin(), pooled.end());
  if (result.measured >= kFramesWanted && pooled.size() >= kTilesWanted)
  {
    result.offsetKnown = true;
    result.offset = percentile(pooled, 0.5) / double(eyeWidth);
    const auto range = std::minmax_element(flatMiddles.constBegin(), flatMiddles.constEnd());
    result.noDepth = result.flat * 4 >= result.measured * 3 &&
                     *range.second - *range.first <= tolerance;
  }

  result.elapsedMs = interrupt.clock.elapsed();
  result.reading += QStringLiteral(", measured as %1 over %2 frames, %3 flat within %4 px, "
                                   "%5 tiles, second eye against first p5 %6 median %7 p95 %8 "
                                   "of %9 px, %10; per frame p5/median/p95 %11")
                      .arg(packingName(packing))
                      .arg(result.measured)
                      .arg(result.flat)
                      .arg(tolerance, 0, 'f', 1)
                      .arg(pooled.size())
                      .arg(percentile(pooled, 0.05), 0, 'f', 1)
                      .arg(percentile(pooled, 0.5), 0, 'f', 1)
                      .arg(percentile(pooled, 0.95), 0, 'f', 1)
                      .arg(eyeWidth)
                      .arg(!result.offsetKnown ? QStringLiteral("too little detail")
                           : result.noDepth   ? QStringLiteral("no depth")
                                              : QStringLiteral("has depth"))
                      .arg(perFrame.join(QLatin1Char(' ')));
  return result;
}
