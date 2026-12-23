// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#include "DesktopDuplication.h"
#include <QDebug>
#include <QPainter>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

struct DesktopDuplication::State
{
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGIOutputDuplication> duplication;
  ComPtr<ID3D11Texture2D> staging;
  QImage latest;

  QPoint origin;

  bool initialize(const QString &displayName)
  {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
      return false;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf())); ++i) {
      ComPtr<IDXGIOutput> output;
      for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf())); ++j) {
        DXGI_OUTPUT_DESC desc{};
        if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop)
          continue;
        if (displayName.isEmpty() ? desc.Monitor != MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY)
                                  : displayName.compare(QString::fromWCharArray(desc.DeviceName), Qt::CaseInsensitive))
          continue;
        origin = QPoint(desc.DesktopCoordinates.left, desc.DesktopCoordinates.top);
        // Rotated desktops use the existing GDI path for correct coordinates.
        ComPtr<IDXGIOutput1> primary;
        if (desc.Rotation != DXGI_MODE_ROTATION_IDENTITY || FAILED(output.As(&primary)) ||
            FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &device, nullptr, &context)) ||
            FAILED(primary->DuplicateOutput(device.Get(), &duplication)))
          return false;
        qInfo("Screen video capture: DXGI Desktop Duplication");
        return true;
      }
    }
    return false;
  }

  bool update()
  {
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    const auto status = duplication->AcquireNextFrame(latest.isNull() ? 20 : 0, &info, &resource);
    if (status == DXGI_ERROR_WAIT_TIMEOUT)
      return true;
    if (FAILED(status))
      return false;
    struct Release {
      IDXGIOutputDuplication *p;
      ~Release() { p->ReleaseFrame(); }
    } release{duplication.Get()};
    if (!info.LastPresentTime.QuadPart && !latest.isNull())
      return true;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture)))
      return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || quint64(desc.Width) * desc.Height > 64000000)
      return false;
    if (!staging) {
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = desc.MiscFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
        return false;
    }
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
      return false;
    latest = QImage(static_cast<uchar *>(mapped.pData), int(desc.Width), int(desc.Height),
                    mapped.RowPitch, QImage::Format_RGB32).copy();
    context->Unmap(staging.Get(), 0);
    return !latest.isNull();
  }
};

DesktopDuplication::DesktopDuplication(const QString &displayName) : m_displayName(displayName) {}
DesktopDuplication::~DesktopDuplication() = default;

QImage DesktopDuplication::grab()
{
  if (!attempted) {
    attempted = true;
    d = std::make_unique<State>();
    if (!d->initialize(m_displayName)) {
      qInfo("Screen video capture: using GDI compatibility path");
      d.reset();
    }
  }
  if (!d)
    return {};
  if (!d->update()) {
    d.reset();
    qInfo("Screen video capture: DXGI unavailable, switching to GDI");
    return {};
  }
  auto image = d->latest;
  POINT cursor{};
  if (!image.isNull() && GetCursorPos(&cursor)) {
    const auto pos = QPoint(cursor.x, cursor.y) - d->origin;
    if (!image.rect().contains(pos))
      return image;
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Qt::black, 3));
    p.drawEllipse(pos, 7, 7);
    p.setPen(QPen(Qt::white, 1.5));
    p.drawEllipse(pos, 7, 7);
  }
  return image;
}
