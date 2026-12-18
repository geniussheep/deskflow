/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/MSWindowsClipboardBitmapConverter.h"

#include "base/Log.h"

#include <QBuffer>
#include <QImage>
#include <QImageReader>
#include <QtEndian>

#include <cstdlib>
#include <cstring>
#include <limits>

namespace {
bool normaliseMalformedMacDib(const std::string &data, std::string &normalisedData)
{
  if (data.size() < sizeof(BITMAPINFOHEADER)) {
    return false;
  }

  const auto *header = reinterpret_cast<const BITMAPINFOHEADER *>(data.data());
  if (header->biWidth <= 0) {
    return false;
  }

  const auto width = static_cast<size_t>(header->biWidth);
  const auto height = static_cast<size_t>(std::abs(static_cast<int64_t>(header->biHeight)));
  if (height == 0 || width > (std::numeric_limits<size_t>::max() - sizeof(BITMAPINFOHEADER)) / 4 / height) {
    return false;
  }
  const auto expectedSize = sizeof(BITMAPINFOHEADER) + width * height * 4;

  // macOS can describe an INFOHEADER-sized 32-bit pixel payload as a V5 DIB.
  // Windows then interprets the first pixels as V5 colour masks. The pixel
  // bytes are ordinary BGRA, so publish a canonical BI_RGB DIB instead.
  if (header->biSize <= sizeof(BITMAPINFOHEADER) || header->biPlanes != 1 || header->biBitCount != 32 ||
      header->biCompression != BI_BITFIELDS || expectedSize != data.size()) {
    return false;
  }

  normalisedData = data.substr(0, sizeof(BITMAPINFOHEADER));
  qToLittleEndian<quint32>(sizeof(BITMAPINFOHEADER), reinterpret_cast<quint8 *>(&normalisedData[0]));
  qToLittleEndian<quint32>(BI_RGB, reinterpret_cast<quint8 *>(&normalisedData[0]) + 16);
  normalisedData += data.substr(sizeof(BITMAPINFOHEADER));
  LOG_INFO("normalised malformed macOS clipboard image to BI_RGB");
  return true;
}

constexpr qsizetype kBmpFileHeaderSize = 14;
constexpr size_t kMaxEncodedImageBytes = 64 * 1024 * 1024;
constexpr qint64 kMaxImagePixels = 32 * 1024 * 1024;

QImage readImage(QByteArray &data, const char *format)
{
  QBuffer source(&data);
  if (!source.open(QIODevice::ReadOnly)) {
    return {};
  }
  QImageReader reader(&source, format);
  const auto dimensions = reader.size();
  if (dimensions.isEmpty() || qint64(dimensions.width()) * dimensions.height() > kMaxImagePixels) {
    return {};
  }
  return reader.read();
}

QByteArray wrapScreenshotDib(const std::string &data)
{
  if (data.size() < sizeof(BITMAPINFOHEADER) || data.size() > kMaxEncodedImageBytes) {
    return {};
  }
  const auto *raw = reinterpret_cast<const quint8 *>(data.data());
  const auto headerSize = qFromLittleEndian<quint32>(raw);
  if (headerSize < sizeof(BITMAPINFOHEADER) || headerSize >= data.size()) {
    return {};
  }
  const auto bits = qFromLittleEndian<quint16>(raw + 14);
  if (bits != 24 && bits != 32) {
    return {}; // Only add PNG for true-colour screenshots. Other DIBs still pass through unchanged.
  }
  const auto compression = qFromLittleEndian<quint32>(raw + 16);
  if (compression != BI_RGB && compression != BI_BITFIELDS) {
    return {};
  }
  auto offset = quint64(headerSize) + quint64(qFromLittleEndian<quint32>(raw + 32)) * sizeof(RGBQUAD);
  if (headerSize == sizeof(BITMAPINFOHEADER) && compression == BI_BITFIELDS) {
    offset += 3 * sizeof(DWORD);
  }
  if (offset >= data.size()) {
    return {};
  }

  QByteArray bmp(kBmpFileHeaderSize, '\0');
  auto *header = reinterpret_cast<quint8 *>(bmp.data());
  header[0] = 'B';
  header[1] = 'M';
  qToLittleEndian<quint32>(quint32(kBmpFileHeaderSize + data.size()), header + 2);
  qToLittleEndian<quint32>(quint32(kBmpFileHeaderSize + offset), header + 10);
  bmp.append(data.data(), static_cast<qsizetype>(data.size()));
  return bmp;
}
} // namespace

//
// MSWindowsClipboardBitmapConverter
//

IClipboard::Format MSWindowsClipboardBitmapConverter::getFormat() const
{
  return IClipboard::Format::Bitmap;
}

UINT MSWindowsClipboardBitmapConverter::getWin32Format() const
{
  return CF_DIB;
}

HANDLE
MSWindowsClipboardBitmapConverter::fromIClipboard(const std::string &data) const
{
  std::string normalisedData;
  const auto *clipboardData = &data;
  if (normaliseMalformedMacDib(data, normalisedData)) {
    clipboardData = &normalisedData;
  }

  // copy to memory handle
  HGLOBAL gData = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, clipboardData->size());
  if (gData != nullptr) {
    // get a pointer to the allocated memory
    char *dst = (char *)GlobalLock(gData);
    if (dst != nullptr) {
      memcpy(dst, clipboardData->data(), clipboardData->size());
      GlobalUnlock(gData);
    } else {
      GlobalFree(gData);
      gData = nullptr;
    }
  }

  return gData;
}

std::string MSWindowsClipboardBitmapConverter::toIClipboard(HANDLE data) const
{
  // get datator
  LPVOID src = GlobalLock(data);
  if (src == nullptr) {
    return std::string();
  }
  uint32_t srcSize = (uint32_t)GlobalSize(data);

  // check image type
  const BITMAPINFO *bitmap = static_cast<const BITMAPINFO *>(src);
  LOG(
      (CLOG_INFO "bitmap: %dx%d %d", bitmap->bmiHeader.biWidth, bitmap->bmiHeader.biHeight,
       (int)bitmap->bmiHeader.biBitCount)
  );
  if (bitmap->bmiHeader.biPlanes == 1 && (bitmap->bmiHeader.biBitCount == 24 || bitmap->bmiHeader.biBitCount == 32) &&
      bitmap->bmiHeader.biCompression == BI_RGB) {
    // already in canonical form
    std::string image(static_cast<char const *>(src), srcSize);
    GlobalUnlock(data);
    return image;
  }

  // create a destination DIB section
  LOG_INFO("convert image from: depth=%d comp=%d", bitmap->bmiHeader.biBitCount, bitmap->bmiHeader.biCompression);
  void *raw;
  BITMAPINFOHEADER info;
  LONG w = bitmap->bmiHeader.biWidth;
  LONG h = bitmap->bmiHeader.biHeight;
  const LONG absHeight = (h < 0) ? -h : h;
  info.biSize = sizeof(BITMAPINFOHEADER);
  info.biWidth = w;
  info.biHeight = h;
  info.biPlanes = 1;
  info.biBitCount = 32;
  info.biCompression = BI_RGB;
  info.biSizeImage = 0;
  info.biXPelsPerMeter = 1000;
  info.biYPelsPerMeter = 1000;
  info.biClrUsed = 0;
  info.biClrImportant = 0;
  HDC dc = GetDC(nullptr);
  HBITMAP dst = CreateDIBSection(dc, (BITMAPINFO *)&info, DIB_RGB_COLORS, &raw, nullptr, 0);
  if (dst == nullptr || raw == nullptr) {
    LOG_WARN("failed to allocate destination bitmap for clipboard image");
    ReleaseDC(nullptr, dc);
    GlobalUnlock(data);
    return std::string();
  }

  // find the start of the pixel data
  const char *srcBits = (const char *)bitmap + bitmap->bmiHeader.biSize;
  if (bitmap->bmiHeader.biBitCount >= 16) {
    if (bitmap->bmiHeader.biCompression == BI_BITFIELDS &&
        (bitmap->bmiHeader.biBitCount == 16 || bitmap->bmiHeader.biBitCount == 32)) {
      srcBits += 3 * sizeof(DWORD);
    }
  } else if (bitmap->bmiHeader.biClrUsed != 0) {
    srcBits += bitmap->bmiHeader.biClrUsed * sizeof(RGBQUAD);
  } else {
    // http://msdn.microsoft.com/en-us/library/ke55d167(VS.80).aspx
    srcBits += (1i64 << bitmap->bmiHeader.biBitCount) * sizeof(RGBQUAD);
  }

  // copy source image to destination image
  HDC dstDC = CreateCompatibleDC(dc);
  HGDIOBJ oldBitmap = SelectObject(dstDC, dst);
  SetDIBitsToDevice(dstDC, 0, 0, w, absHeight, 0, 0, 0, absHeight, srcBits, bitmap, DIB_RGB_COLORS);
  SelectObject(dstDC, oldBitmap);
  DeleteDC(dstDC);
  GdiFlush();

  // extract data
  std::string image((const char *)&info, info.biSize);
  image.append((const char *)raw, static_cast<size_t>(4) * static_cast<size_t>(w) * static_cast<size_t>(absHeight));

  // clean up GDI
  DeleteObject(dst);
  ReleaseDC(nullptr, dc);

  // release handle
  GlobalUnlock(data);

  return image;
}

IClipboard::Format MSWindowsClipboardPNGConverter::getFormat() const
{
  return IClipboard::Format::Bitmap;
}

UINT MSWindowsClipboardPNGConverter::getWin32Format() const
{
  static const UINT format = RegisterClipboardFormatW(L"PNG");
  return format;
}

HANDLE MSWindowsClipboardPNGConverter::fromIClipboard(const std::string &data) const
{
  std::string corrected;
  const auto &dib = normaliseMalformedMacDib(data, corrected) ? corrected : data;
  auto bmp = wrapScreenshotDib(dib);
  if (bmp.isEmpty()) {
    return nullptr;
  }
  const auto image = readImage(bmp, "bmp");
  QByteArray png;
  QBuffer destination(&png);
  if (image.isNull() || !destination.open(QIODevice::WriteOnly) || !image.save(&destination, "PNG")) {
    return nullptr;
  }

  const auto handle = GlobalAlloc(GMEM_MOVEABLE, png.size());
  if (!handle) {
    return nullptr;
  }
  auto *out = GlobalLock(handle);
  if (!out) {
    GlobalFree(handle);
    return nullptr;
  }
  std::memcpy(out, png.constData(), png.size());
  GlobalUnlock(handle);
  return handle;
}

std::string MSWindowsClipboardPNGConverter::toIClipboard(HANDLE data) const
{
  const auto size = GlobalSize(data);
  if (size == 0 || size > kMaxEncodedImageBytes) {
    return {};
  }
  const auto *raw = static_cast<const char *>(GlobalLock(data));
  if (!raw) {
    return {};
  }
  QByteArray png(raw, static_cast<qsizetype>(size));
  GlobalUnlock(data);

  const auto image = readImage(png, "png");
  QByteArray bmp;
  QBuffer destination(&bmp);
  if (image.isNull() || !destination.open(QIODevice::WriteOnly) ||
      !image.convertToFormat(QImage::Format_RGB888).save(&destination, "BMP") || bmp.size() <= kBmpFileHeaderSize) {
    return {};
  }
  // The protocol carries a DIB, without the BMP file header.
  return std::string(bmp.constData() + kBmpFileHeaderSize, bmp.size() - kBmpFileHeaderSize);
}
