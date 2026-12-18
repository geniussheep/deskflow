/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "base/Log.h"
#include "platform/IMSWindowsClipboardFacade.h"
#include "platform/MSWindowsClipboard.h"
#include "platform/MSWindowsClipboardBitmapConverter.h"

#include <QBuffer>
#include <QImage>
#include <QTest>

#include <cstring>
#include <map>

namespace {

class ClipboardRecorder final : public IMSWindowsClipboardFacade
{
public:
  ~ClipboardRecorder() override
  {
    for (const auto &entry : items) {
      GlobalFree(entry.second);
    }
  }

  void write(HANDLE data, UINT format) override
  {
    items.emplace(format, data);
  }

  std::map<UINT, HANDLE> items;
};

} // namespace

class MSWindowsClipboardImageTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void publishesDibAndPngAndPreservesText()
  {
    const QColor screenshotColor(230, 24, 40);
    QImage image(3, 2, QImage::Format_RGB32);
    image.fill(screenshotColor);
    QByteArray original;
    QBuffer output(&original);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY(image.save(&output, "PNG"));

    auto input = GlobalAlloc(GMEM_MOVEABLE, original.size());
    QVERIFY(input);
    auto *bytes = GlobalLock(input);
    QVERIFY(bytes);
    std::memcpy(bytes, original.constData(), original.size());
    GlobalUnlock(input);

    MSWindowsClipboardPNGConverter png;
    const auto dib = png.toIClipboard(input);
    GlobalFree(input);
    QVERIFY(dib.size() >= sizeof(BITMAPINFOHEADER));
    const auto *header = reinterpret_cast<const BITMAPINFOHEADER *>(dib.data());
    QCOMPARE(header->biWidth, LONG(3));
    QCOMPARE(header->biHeight, LONG(2));
    QCOMPARE(header->biCompression, DWORD(BI_RGB));
    QCOMPARE(header->biBitCount, WORD(24));

    ClipboardRecorder recorder;
    MSWindowsClipboard clipboard(nullptr);
    clipboard.setFacade(recorder);
    clipboard.add(IClipboard::Format::Bitmap, dib);
    QVERIFY(recorder.items.contains(CF_DIB));
    QVERIFY(recorder.items.contains(png.getWin32Format()));

    const auto originalText = QString::fromUtf8(u8"\u5FAE\u4FE1\u622A\u56FE\u548C\u6587\u5B57");
    clipboard.add(IClipboard::Format::Text, originalText.toUtf8().toStdString());
    QVERIFY(recorder.items.contains(CF_UNICODETEXT));
    const auto textHandle = recorder.items.at(CF_UNICODETEXT);
    const auto *text = static_cast<const wchar_t *>(GlobalLock(textHandle));
    QVERIFY(text);
    const auto writtenText = QString::fromWCharArray(text);
    GlobalUnlock(textHandle);
    QCOMPARE(writtenText, originalText);

    const auto pngHandle = recorder.items.at(png.getWin32Format());
    const auto *data = static_cast<const uchar *>(GlobalLock(pngHandle));
    QVERIFY(data);
    const auto roundTrip = QImage::fromData(data, GlobalSize(pngHandle), "PNG");
    GlobalUnlock(pngHandle);
    QCOMPARE(roundTrip.size(), image.size());
    QCOMPARE(roundTrip.pixelColor(1, 1), screenshotColor);
  }

private:
  Log m_log;
};

QTEST_GUILESS_MAIN(MSWindowsClipboardImageTests)
#include "MSWindowsClipboardImageTests.moc"
