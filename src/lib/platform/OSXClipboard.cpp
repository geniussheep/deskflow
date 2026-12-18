/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/OSXClipboard.h"

#include "base/Log.h"
#include "platform/OSXClipboardBMPConverter.h"
#include "platform/OSXClipboardHTMLConverter.h"
#include "platform/OSXClipboardTextConverter.h"
#include "platform/OSXClipboardUTF16Converter.h"
#include "platform/OSXClipboardUTF8Converter.h"

#include <ImageIO/ImageIO.h>

namespace {

constexpr int64_t kMaxImagePixels = 32 * 1024 * 1024;

std::string convertImage(const std::string &data, CFStringRef outputFormat)
{
  if (data.empty()) {
    return {};
  }

  auto input = CFDataCreateWithBytesNoCopy(
      kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(data.data()), data.size(), kCFAllocatorNull
  );
  if (!input) {
    return {};
  }
  auto source = CGImageSourceCreateWithData(input, nullptr);
  CFRelease(input);
  if (!source) {
    return {};
  }

  // Check decoded dimensions before expanding a compressed pasteboard image.
  auto properties = CGImageSourceCopyPropertiesAtIndex(source, 0, nullptr);
  int64_t width = 0;
  int64_t height = 0;
  if (properties) {
    auto w = static_cast<CFNumberRef>(CFDictionaryGetValue(properties, kCGImagePropertyPixelWidth));
    auto h = static_cast<CFNumberRef>(CFDictionaryGetValue(properties, kCGImagePropertyPixelHeight));
    if (w && h) {
      CFNumberGetValue(w, kCFNumberSInt64Type, &width);
      CFNumberGetValue(h, kCFNumberSInt64Type, &height);
    }
    CFRelease(properties);
  }
  const bool validSize = width > 0 && height > 0 && width <= kMaxImagePixels / height;
  auto image = validSize ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
  CFRelease(source);
  if (!image) {
    return {};
  }

  std::string result;
  auto output = CFDataCreateMutable(kCFAllocatorDefault, 0);
  if (output) {
    if (auto destination = CGImageDestinationCreateWithData(output, outputFormat, 1, nullptr)) {
      CGImageDestinationAddImage(destination, image, nullptr);
      if (CGImageDestinationFinalize(destination) && CFDataGetLength(output) > 0) {
        result.assign(reinterpret_cast<const char *>(CFDataGetBytePtr(output)), CFDataGetLength(output));
      }
      CFRelease(destination);
    }
    CFRelease(output);
  }
  CGImageRelease(image);
  return result;
}

class OSXClipboardNativeBitmapConverter final : public IOSXClipboardConverter
{
public:
  explicit OSXClipboardNativeBitmapConverter(CFStringRef flavor) : m_flavor(flavor) {}

  IClipboard::Format getFormat() const override
  {
    return IClipboard::Format::Bitmap;
  }

  CFStringRef getOSXFormat() const override
  {
    return m_flavor;
  }

  std::string fromIClipboard(const std::string &data) const override
  {
    return convertImage(m_bmp.fromIClipboard(data), m_flavor);
  }

  std::string toIClipboard(const std::string &data) const override
  {
    return m_bmp.toIClipboard(convertImage(data, m_bmp.getOSXFormat()));
  }

private:
  CFStringRef m_flavor;
  OSXClipboardBMPConverter m_bmp;
};

} // namespace

//
// OSXClipboard
//

OSXClipboard::OSXClipboard(CFStringRef name) : m_time(0), m_pboard(nullptr)
{
  m_converters.push_back(new OSXClipboardHTMLConverter);
  m_converters.push_back(new OSXClipboardNativeBitmapConverter(CFSTR("public.png")));
  m_converters.push_back(new OSXClipboardNativeBitmapConverter(CFSTR("public.tiff")));
  m_converters.push_back(new OSXClipboardBMPConverter);
  m_converters.push_back(new OSXClipboardUTF8Converter);
  m_converters.push_back(new OSXClipboardUTF16Converter);
  m_converters.push_back(new OSXClipboardTextConverter);

  OSStatus createErr = PasteboardCreate(name ? name : kPasteboardClipboard, &m_pboard);
  if (createErr != noErr) {
    LOG_WARN("failed to create clipboard reference: error %i", createErr);
    LOG_ERR("unable to connect to pasteboard, clipboard sharing disabled", createErr);
    m_pboard = nullptr;
    return;
  }

  OSStatus syncErr = PasteboardSynchronize(m_pboard);
  if (syncErr != noErr) {
    LOG_WARN("failed to syncronize clipboard: error %i", syncErr);
  }
}

OSXClipboard::~OSXClipboard()
{
  clearConverters();
  if (m_pboard)
    CFRelease(m_pboard);
}

bool OSXClipboard::empty()
{
  LOG_DEBUG("emptying clipboard");
  if (m_pboard == nullptr)
    return false;

  OSStatus err = PasteboardClear(m_pboard);
  if (err != noErr) {
    LOG_WARN("failed to clear clipboard: error %i", err);
    return false;
  }

  return true;
}

bool OSXClipboard::synchronize()
{
  if (m_pboard == nullptr)
    return false;

  PasteboardSyncFlags flags = PasteboardSynchronize(m_pboard);
  LOG_VERBOSE("flags: %x", flags);

  // A remote pasteboard write must not be announced as a new local copy.
  return (flags & kPasteboardModified) != 0 && (flags & kPasteboardClientIsOwner) == 0;
}

void OSXClipboard::add(Format format, const std::string &data)
{
  if (m_pboard == nullptr)
    return;

  LOG_DEBUG("add %d bytes to clipboard format: %d", data.size(), format);
  if (format == IClipboard::Format::Text) {
    LOG_DEBUG("format of data to be added to clipboard was kText");
  } else if (format == IClipboard::Format::Bitmap) {
    LOG_DEBUG("format of data to be added to clipboard was kBitmap");
  } else if (format == IClipboard::Format::HTML) {
    LOG_DEBUG("format of data to be added to clipboard was kHTML");
  }

  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {

    IOSXClipboardConverter *converter = *index;

    // skip converters for other formats
    if (converter->getFormat() == format) {
      std::string osXData = converter->fromIClipboard(data);
      if (osXData.empty()) {
        continue;
      }
      CFStringRef flavorType = converter->getOSXFormat();
      CFDataRef dataRef = CFDataCreate(kCFAllocatorDefault, (uint8_t *)osXData.data(), osXData.size());
      if (dataRef) {
        const auto error = PasteboardPutItemFlavor(m_pboard, this, flavorType, dataRef, kPasteboardFlavorNoFlags);
        CFRelease(dataRef);
        if (error != noErr) {
          LOG_DEBUG("could not write clipboard format: %d, error: %d", format, error);
        }
      }
    }
  }
}

bool OSXClipboard::open(Time time) const
{
  if (m_pboard == nullptr)
    return false;

  LOG_DEBUG("opening clipboard");
  m_time = time;
  return true;
}

void OSXClipboard::close() const
{
  LOG_DEBUG("closing clipboard");
  /* not needed */
}

IClipboard::Time OSXClipboard::getTime() const
{
  return m_time;
}

bool OSXClipboard::has(Format format) const
{
  if (m_pboard == nullptr)
    return false;

  PasteboardItemID item;
  if (PasteboardGetItemIdentifier(m_pboard, 1, &item) != noErr) {
    return false;
  }

  for (const auto *converter : m_converters) {
    PasteboardFlavorFlags flags;
    if (converter->getFormat() == format &&
        PasteboardGetItemFlavorFlags(m_pboard, item, converter->getOSXFormat(), &flags) == noErr) {
      return true;
    }
  }
  return false;
}

std::string OSXClipboard::get(Format format) const
{
  PasteboardItemID item;
  if (!m_pboard || PasteboardGetItemIdentifier(m_pboard, 1, &item) != noErr) {
    return {};
  }

  for (const auto *converter : m_converters) {
    if (converter->getFormat() != format) {
      continue;
    }
    const auto type = converter->getOSXFormat();
    PasteboardFlavorFlags flags;
    if (PasteboardGetItemFlavorFlags(m_pboard, item, type, &flags) != noErr) {
      continue;
    }

    CFDataRef buffer = nullptr;
    if (PasteboardCopyItemFlavorData(m_pboard, item, type, &buffer) != noErr || !buffer) {
      continue;
    }
    const auto length = CFDataGetLength(buffer);
    std::string data;
    if (length > 0) {
      data.assign(reinterpret_cast<const char *>(CFDataGetBytePtr(buffer)), length);
    }
    CFRelease(buffer);
    if (data.empty()) {
      continue;
    }

    auto result = converter->toIClipboard(data);
    if (!result.empty()) {
      return result;
    }
  }
  return {};
}

void OSXClipboard::clearConverters()
{
  for (ConverterList::iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    delete *index;
  }
  m_converters.clear();
}
