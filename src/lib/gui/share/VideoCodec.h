// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once
#include "ShareQuality.h"
#include <memory>

// One serial codec per sharing session. Jobs retain it until completion,
// including when a user stops and immediately starts a new session.
class VideoCodec final
{
public:
  VideoCodec();
  ~VideoCodec();
  static bool available();
  QByteArray encode(const QImage &image, ShareQuality::Preset quality, bool &key);
  QImage decode(const QByteArray &packet);
  void restart();
private:
  struct State;
  std::unique_ptr<State> d;
};

class WebAudioEncoder final
{
public:
  WebAudioEncoder();
  ~WebAudioEncoder();
  bool available() const;
  QByteArray encode(const QByteArray &pcm);
private:
  struct State;
  std::unique_ptr<State> d;
};
