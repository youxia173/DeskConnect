// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "SystemAudio.h"
#ifdef Q_OS_WIN
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <wrl/client.h>
#elif defined(Q_OS_LINUX)
#include <QProcess>
#endif

SystemAudio::~SystemAudio()
{
  stop();
}

void SystemAudio::stop()
{
  requestInterruption();
  wait();
}

void SystemAudio::publish(QByteArray pcm)
{
  if (m_pending.load() >= 8 || pcm.isEmpty())
    return;
  ++m_pending;
  Q_EMIT samples(pcm);
}

void SystemAudio::run()
{
#ifdef Q_OS_WIN
  using Microsoft::WRL::ComPtr;
  const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(result)) {
    Q_EMIT failed();
    return;
  }
  auto capture = [this] {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> output;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> reader;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) ||
        FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &output)) ||
        FAILED(output->Activate(
            __uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(client.GetAddressOf())
        )))
      return;
    WAVEFORMATEX format{WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    const DWORD flags =
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0, &format, nullptr)) ||
        FAILED(client->GetService(IID_PPV_ARGS(&reader))) || FAILED(client->Start()))
      return;
    while (!isInterruptionRequested()) {
      UINT32 available = 0;
      if (FAILED(reader->GetNextPacketSize(&available)))
        break;
      if (!available) {
        msleep(8);
        continue;
      }
      BYTE *data = nullptr;
      UINT32 frames = 0;
      DWORD state = 0;
      if (FAILED(reader->GetBuffer(&data, &frames, &state, nullptr, nullptr)))
        break;
      const auto bytes = qsizetype(frames) * 4;
      QByteArray pcm = state & AUDCLNT_BUFFERFLAGS_SILENT ? QByteArray(bytes, 0)
                                                          : QByteArray(reinterpret_cast<const char *>(data), bytes);
      if (FAILED(reader->ReleaseBuffer(frames)))
        break;
      publish(std::move(pcm));
    }
    client->Stop();
  };
  capture();
  CoUninitialize();
#elif defined(Q_OS_LINUX)
  QProcess monitor;
  monitor.start(
      "parec",
      {"--device=@DEFAULT_MONITOR@", "--format=s16le", "--channels=2", "--rate=48000", "--latency-msec=40", "--raw"}
  );
  if (monitor.waitForStarted(2000)) {
    QByteArray pending;
    while (!isInterruptionRequested() && monitor.state() == QProcess::Running) {
      monitor.waitForReadyRead(40);
      pending += monitor.readAllStandardOutput();
      const auto n = pending.size() / 4 * 4;
      if (n) {
        publish(pending.left(n));
        pending.remove(0, n);
      }
    }
    if (monitor.state() != QProcess::NotRunning) {
      monitor.kill();
      monitor.waitForFinished(1000);
    }
  }
#endif
  if (!isInterruptionRequested())
    Q_EMIT failed();
}
