// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "VideoCodec.h"
#include <QDebug>
#ifdef DC_AVCODEC
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

struct VideoCodec::State
{
  AVCodecContext *ctx = nullptr;
  AVFrame *frame = av_frame_alloc(), *surface = av_frame_alloc();
  AVPacket *packet = av_packet_alloc();
  SwsContext *scale = nullptr;
  bool disabled = false;
  int candidate = 0;
  qint64 pts = 0;
  ~State()
  {
    clear();
    av_frame_free(&frame);
    av_frame_free(&surface);
    av_packet_free(&packet);
  }
  void clear()
  {
    avcodec_free_context(&ctx);
    sws_freeContext(scale);
    scale = nullptr;
    av_frame_unref(frame);
    av_frame_unref(surface);
    av_packet_unref(packet);
    pts = 0;
  }

  bool openEncoder(int w, int h, const QByteArray &name)
  {
    const auto *codec = avcodec_find_encoder_by_name(name.constData());
    if (!codec || !(ctx = avcodec_alloc_context3(codec)))
      return false;
    ctx->width = w;
    ctx->height = h;
    ctx->time_base = {1, 60};
    ctx->framerate = {60, 1};
    ctx->gop_size = 60;
    ctx->max_b_frames = 0;
    ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx->bit_rate = qBound(5000000, w * h * 10, 65000000);
    ctx->rc_max_rate = ctx->bit_rate;
    ctx->rc_buffer_size = int(ctx->bit_rate / 4);
    ctx->thread_count = 2;
    const bool software = name == "libx264" || name == "libopenh264";
    ctx->pix_fmt = software ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
    auto opt = [&](const char *k, const char *v) { av_opt_set(ctx->priv_data, k, v, 0); };
    if (name == "h264_amf") {
      opt("usage", "ultralowlatency");
      opt("quality", "speed");
      opt("async_depth", "1");
      opt("forced_idr", "1");
    } else if (name == "h264_nvenc") {
      opt("preset", "p2");
      opt("tune", "ull");
      opt("zerolatency", "1");
      opt("delay", "0");
    } else if (name == "h264_qsv") {
      opt("async_depth", "1");
      opt("look_ahead", "0");
    } else if (name == "libx264") {
      opt("preset", "ultrafast");
      opt("tune", "zerolatency");
    } else if (name == "h264_vaapi") {
      if (av_hwdevice_ctx_create(&ctx->hw_device_ctx, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0) < 0)
        return false;
      ctx->pix_fmt = AV_PIX_FMT_VAAPI;
      ctx->hw_frames_ctx = av_hwframe_ctx_alloc(ctx->hw_device_ctx);
      if (!ctx->hw_frames_ctx)
        return false;
      auto *pool = reinterpret_cast<AVHWFramesContext *>(ctx->hw_frames_ctx->data);
      pool->format = AV_PIX_FMT_VAAPI;
      pool->sw_format = AV_PIX_FMT_NV12;
      pool->width = w;
      pool->height = h;
      pool->initial_pool_size = 8;
      if (av_hwframe_ctx_init(ctx->hw_frames_ctx) < 0)
        return false;
      opt("async_depth", "1");
    }
    frame->format = software ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
    frame->width = w;
    frame->height = h;
    return av_frame_get_buffer(frame, 32) >= 0 && avcodec_open2(ctx, codec, nullptr) >= 0;
  }

  bool compress(const QImage &rgb)
  {
    if (av_frame_make_writable(frame) < 0)
      return false;
    scale = sws_getCachedContext(scale, rgb.width(), rgb.height(), AV_PIX_FMT_BGRA, ctx->width, ctx->height,
                                 AVPixelFormat(frame->format), SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    const uint8_t *src[4] = {rgb.constBits()};
    const int stride[4] = {int(rgb.bytesPerLine())};
    if (!scale || sws_scale(scale, src, stride, 0, rgb.height(), frame->data, frame->linesize) != ctx->height)
      return false;
    auto *in = frame;
    if (ctx->hw_frames_ctx) {
      av_frame_unref(surface);
      if (av_hwframe_get_buffer(ctx->hw_frames_ctx, surface, 0) < 0 ||
          av_hwframe_transfer_data(surface, frame, 0) < 0)
        return false;
      in = surface;
    }
    in->pts = pts++;
    av_packet_unref(packet);
    // An encoder requiring more input before producing output would add
    // lookahead and break our bounded frame contract. Try the next backend.
    return avcodec_send_frame(ctx, in) >= 0 && avcodec_receive_packet(ctx, packet) >= 0 &&
           packet->size > 0 && packet->size < ShareQuality::maxBytes;
  }

  bool openDecoder(bool hw)
  {
    auto *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec || !(ctx = avcodec_alloc_context3(codec)))
      return false;
    ctx->max_pixels = 4096 * 2560;
    ctx->thread_count = 2;
    ctx->thread_type = FF_THREAD_SLICE;
    ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    if (hw) {
#ifdef Q_OS_WIN
      constexpr auto device = AV_HWDEVICE_TYPE_D3D11VA;
#else
      constexpr auto device = AV_HWDEVICE_TYPE_VAAPI;
#endif
      if (av_hwdevice_ctx_create(&ctx->hw_device_ctx, device, nullptr, nullptr, 0) < 0)
        return false;
      ctx->get_format = [](AVCodecContext *, const AVPixelFormat *list) {
        for (; *list != AV_PIX_FMT_NONE; ++list)
#ifdef Q_OS_WIN
          if (*list == AV_PIX_FMT_D3D11)
#else
          if (*list == AV_PIX_FMT_VAAPI)
#endif
            return *list;
        return AV_PIX_FMT_NONE;
      };
    }
    return avcodec_open2(ctx, codec, nullptr) >= 0;
  }
  QImage decompress(const QByteArray &data)
  {
    av_packet_unref(packet);
    av_frame_unref(frame);
    av_frame_unref(surface);
    if (av_new_packet(packet, int(data.size())) < 0)
      return {};
    memcpy(packet->data, data.constData(), data.size());
    if (avcodec_send_packet(ctx, packet) < 0 || avcodec_receive_frame(ctx, frame) < 0)
      return {};
    auto *out = frame;
    if (frame->hw_frames_ctx) {
      if (av_hwframe_transfer_data(surface, frame, 0) < 0)
        return {};
      out = surface;
    }
    if (out->width < 1 || out->height < 1 || qMax(out->width, out->height) > 4096 ||
        qMin(out->width, out->height) > 2560)
      return {};
    QImage result(out->width, out->height, QImage::Format_RGB32);
    scale = sws_getCachedContext(scale, out->width, out->height, AVPixelFormat(out->format), out->width,
                                 out->height, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    uint8_t *dest[4] = {result.bits()};
    const int stride[4] = {int(result.bytesPerLine())};
    if (result.isNull() || !scale ||
        sws_scale(scale, out->data, out->linesize, 0, out->height, dest, stride) != out->height)
      return {};
    return result;
  }
};

bool VideoCodec::available() { return avcodec_find_decoder(AV_CODEC_ID_H264) != nullptr; }

QByteArray VideoCodec::encode(const QImage &image, ShareQuality::Preset quality, bool &key)
{
  if (d->disabled || image.isNull())
    return {};
  QSize size = image.size();
  const auto limit = ShareQuality::bounds(quality, image.height() > image.width());
  if (size.width() > limit.width() || size.height() > limit.height())
    size.scale(limit, Qt::KeepAspectRatio);
  const int w = size.width() & ~1, h = size.height() & ~1;
  if (w < 32 || h < 32)
    return {};
  if (d->ctx && (d->ctx->width != w || d->ctx->height != h))
    d->clear();
  const auto rgb = image.format() == QImage::Format_RGB32 ? image : image.convertToFormat(QImage::Format_RGB32);
  if (rgb.isNull())
    return {};
  static const QList<QByteArray> names = {
#ifdef Q_OS_WIN
    "h264_amf", "h264_nvenc", "h264_qsv",
#else
    "h264_nvenc", "h264_vaapi",
#endif
    "libx264", "libopenh264"
  };
  for (; d->candidate < names.size(); ++d->candidate) {
    const auto &name = names[d->candidate];
    if ((d->ctx || d->openEncoder(w, h, name)) && d->compress(rgb)) {
      key = d->packet->flags & AV_PKT_FLAG_KEY;
      if (d->pts == 1)
        qInfo() << "Screen video encoder" << name << size << "first key" << key;
      return QByteArray(reinterpret_cast<char *>(d->packet->data), d->packet->size);
    }
    d->clear();
  }
  d->disabled = true;
  qWarning() << "Screen video: no low-delay H.264 encoder, using JPEG";
  return {};
}

QImage VideoCodec::decode(const QByteArray &data)
{
  if (data.isEmpty() || data.size() > ShareQuality::maxBytes)
    return {};
  for (; d->candidate < 2; ++d->candidate) {
    const bool fresh = !d->ctx;
    if (d->ctx || d->openDecoder(!d->candidate)) {
      auto result = d->decompress(data);
      if (!result.isNull()) {
        if (fresh)
          qInfo() << "Screen video decoder" << (d->candidate ? "CPU" : "GPU") << result.size();
        return result;
      }
    }
    d->clear();
  }
  return {};
}
#else
struct VideoCodec::State {};
bool VideoCodec::available() { return false; }
QByteArray VideoCodec::encode(const QImage &, ShareQuality::Preset, bool &) { return {}; }
QImage VideoCodec::decode(const QByteArray &) { return {}; }
#endif

VideoCodec::VideoCodec() { restart(); }
VideoCodec::~VideoCodec() = default;
void VideoCodec::restart() { d = std::make_unique<State>(); }

#ifdef DC_AVCODEC
struct WebAudioEncoder::State
{
  AVCodecContext *ctx = nullptr;
  AVFrame *frame = av_frame_alloc();
  AVPacket *packet = av_packet_alloc();
  int64_t pts = 0;
  bool ready = false;

  State()
  {
    const auto *codec = avcodec_find_encoder_by_name("libopus");
    if (!frame || !packet || !codec || !(ctx = avcodec_alloc_context3(codec)))
      return;
    ctx->bit_rate = 128000;
    ctx->sample_rate = 48000;
    ctx->time_base = {1, 48000};
    ctx->sample_fmt = AV_SAMPLE_FMT_S16;
    av_channel_layout_default(&ctx->ch_layout, 2);
    if (avcodec_open2(ctx, codec, nullptr) < 0 || ctx->frame_size != 960)
      return;
    frame->format = ctx->sample_fmt;
    frame->sample_rate = ctx->sample_rate;
    frame->nb_samples = ctx->frame_size;
    av_channel_layout_default(&frame->ch_layout, 2);
    ready = av_frame_get_buffer(frame, 0) >= 0;
  }

  ~State()
  {
    // Discard the final delayed Opus samples when this share ends.
    if (ready && avcodec_send_frame(ctx, nullptr) >= 0)
      while (avcodec_receive_packet(ctx, packet) >= 0)
        av_packet_unref(packet);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
  }
};

bool WebAudioEncoder::available() const { return d->ready; }

QByteArray WebAudioEncoder::encode(const QByteArray &pcm)
{
  if (!available() || pcm.size() != 3840 || av_frame_make_writable(d->frame) < 0)
    return {};
  memcpy(d->frame->data[0], pcm.constData(), 3840);
  d->frame->pts = d->pts;
  d->pts += 960;
  av_packet_unref(d->packet);
  if (avcodec_send_frame(d->ctx, d->frame) < 0 || avcodec_receive_packet(d->ctx, d->packet) < 0)
    return {};
  return QByteArray(reinterpret_cast<char *>(d->packet->data), d->packet->size);
}
#else
struct WebAudioEncoder::State {};
bool WebAudioEncoder::available() const { return false; }
QByteArray WebAudioEncoder::encode(const QByteArray &) { return {}; }
#endif

WebAudioEncoder::WebAudioEncoder() : d(std::make_unique<State>()) {}
WebAudioEncoder::~WebAudioEncoder() = default;
