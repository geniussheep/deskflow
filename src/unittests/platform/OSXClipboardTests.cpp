/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2011 Nick Bolton
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "OSXClipboardTests.h"

#include "platform/OSXClipboard.h"
#include "platform/OSXClipboardBMPConverter.h"
#include "platform/OSXClipboardUTF8Converter.h"

#include <ImageIO/ImageIO.h>
#include <QImage>

void OSXClipboardTests::open()
{
  OSXClipboard clipboard;
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());
  clipboard.close();
}

void OSXClipboardTests::singleFormat()
{
  using enum IClipboard::Format;

  OSXClipboard clipboard;
  QVERIFY(clipboard.empty());
  clipboard.add(Text, m_testString);
  QVERIFY(clipboard.has(Text));
  QCOMPARE(clipboard.get(Text), m_testString);
}

void OSXClipboardTests::formatConvert_UTF8()
{
  OSXClipboardUTF8Converter converter;
  QCOMPARE(IClipboard::Format::Text, converter.getFormat());
  QCOMPARE(converter.getOSXFormat(), CFSTR("public.utf8-plain-text"));
  QCOMPARE(converter.fromIClipboard("test data\n"), "test data\r");
  QCOMPARE(converter.toIClipboard("test data\r"), "test data\n");
}

void OSXClipboardTests::sharesNativeScreenshot_data()
{
  QTest::addColumn<QByteArray>("type");
  QTest::addColumn<QSize>("dimensions");
  QTest::newRow("Mac PNG screenshot") << QByteArray("public.png") << QSize(3, 2);
  QTest::newRow("Mac TIFF screenshot") << QByteArray("public.tiff") << QSize(3, 2);
  QTest::newRow("Full HD screenshot") << QByteArray("public.png") << QSize(1920, 1080);
}

void OSXClipboardTests::sharesNativeScreenshot()
{
  QFETCH(QByteArray, type);
  QFETCH(QSize, dimensions);
  const auto format = IClipboard::Format::Bitmap;

  // A named test pasteboard keeps the user's regular clipboard untouched.
  PasteboardRef board = nullptr;
  QCOMPARE(PasteboardCreate(nullptr, &board), noErr);
  CFStringRef name = nullptr;
  QCOMPARE(PasteboardCopyName(board, &name), noErr);
  OSXClipboard clipboard(name);
  CFRelease(name);
  auto flavor = CFStringCreateWithCString(kCFAllocatorDefault, type.constData(), kCFStringEncodingASCII);
  QVERIFY(flavor);

  auto colorSpace = CGColorSpaceCreateDeviceRGB();
  auto context = CGBitmapContextCreate(
      nullptr, dimensions.width(), dimensions.height(), 8, 0, colorSpace, kCGImageAlphaNoneSkipLast
  );
  CFRelease(colorSpace);
  QVERIFY(context);
  CGContextSetRGBFillColor(context, 1, 0, 0, 1);
  CGContextFillRect(context, CGRectMake(0, 0, dimensions.width(), dimensions.height()));
  auto image = CGBitmapContextCreateImage(context);
  CGContextRelease(context);
  QVERIFY(image);

  auto encoded = CFDataCreateMutable(kCFAllocatorDefault, 0);
  auto encoder = CGImageDestinationCreateWithData(encoded, flavor, 1, nullptr);
  QVERIFY(encoder);
  CGImageDestinationAddImage(encoder, image, nullptr);
  QVERIFY(CGImageDestinationFinalize(encoder));
  CFRelease(encoder);
  CGImageRelease(image);
  QCOMPARE(PasteboardClear(board), noErr);
  QCOMPARE(PasteboardPutItemFlavor(board, &board, flavor, encoded, kPasteboardFlavorNoFlags), noErr);
  CFRelease(encoded);

  clipboard.synchronize();
  QVERIFY(clipboard.has(format));
  const auto dib = clipboard.get(format);
  QVERIFY(!dib.empty());
  OSXClipboardBMPConverter bmp;
  const auto bmpFile = bmp.fromIClipboard(dib);
  const auto decoded = QImage::fromData(QByteArray::fromStdString(bmpFile), "BMP");
  QCOMPARE(decoded.size(), dimensions);
  if (dimensions.width() == 1920) {
    QVERIFY(dib.size() > 3 * 1024 * 1024);
  }
  QCOMPARE(decoded.pixelColor(1, 1), QColor(Qt::red));

  QVERIFY(clipboard.empty());
  clipboard.add(format, dib);
  const auto text = QString::fromUtf8(u8"\u5FAE\u4FE1\u622A\u56FE\u548C\u6587\u5B57").toUtf8().toStdString();
  clipboard.add(IClipboard::Format::Text, text);
  QCOMPARE(clipboard.get(IClipboard::Format::Text), text);
  PasteboardSynchronize(board);
  PasteboardItemID item;
  QCOMPARE(PasteboardGetItemIdentifier(board, 1, &item), noErr);
  CFDataRef outgoing = nullptr;
  QCOMPARE(PasteboardCopyItemFlavorData(board, item, flavor, &outgoing), noErr);
  auto source = CGImageSourceCreateWithData(outgoing, nullptr);
  QVERIFY(source);
  QVERIFY(CFEqual(CGImageSourceGetType(source), flavor));
  CFRelease(source);
  CFRelease(outgoing);
  CFRelease(flavor);
  CFRelease(board);
}

void OSXClipboardTests::distinguishesRepeatedCopiesFromRemoteWrites()
{
  PasteboardRef external = nullptr;
  QCOMPARE(PasteboardCreate(nullptr, &external), noErr);
  CFStringRef name = nullptr;
  QCOMPARE(PasteboardCopyName(external, &name), noErr);
  OSXClipboard clipboard(name);
  CFRelease(name);

  auto flavor = CFSTR("public.utf8-plain-text");
  for (const auto &value : {QByteArray("first local copy"), QByteArray("second local copy")}) {
    const auto data =
        CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(value.constData()), value.size());
    QCOMPARE(PasteboardClear(external), noErr);
    QCOMPARE(PasteboardPutItemFlavor(external, &external, flavor, data, kPasteboardFlavorNoFlags), noErr);
    CFRelease(data);
    QVERIFY(clipboard.synchronize());
    QCOMPARE(clipboard.get(IClipboard::Format::Text), value.toStdString());
    QVERIFY(!clipboard.synchronize());
  }

  QVERIFY(clipboard.empty());
  clipboard.add(IClipboard::Format::Text, "received from a peer");
  QVERIFY(!clipboard.synchronize()); // Receiving clipboard data must not echo it.
  QCOMPARE(clipboard.get(IClipboard::Format::Text), std::string("received from a peer"));
  CFRelease(external);
}

QTEST_MAIN(OSXClipboardTests)
