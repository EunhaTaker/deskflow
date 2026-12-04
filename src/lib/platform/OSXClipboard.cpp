/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/OSXClipboard.h"

#include "arch/ArchException.h"
#include "base/Log.h"
#include "common/ClipboardFiles.h"
#include "platform/OSXClipboardBMPConverter.h"
#include "platform/OSXClipboardHTMLConverter.h"
#include "platform/OSXClipboardTextConverter.h"
#include "platform/OSXClipboardUTF16Converter.h"
#include "platform/OSXClipboardUTF8Converter.h"

#include <QFileInfo>
#include <QUrl>

#include <algorithm>
#include <cstdint>
#include <memory>

namespace {

using FileUrlData = std::unique_ptr<const __CFData, decltype(&CFRelease)>;
using NativeFileUrl = std::unique_ptr<const __CFURL, decltype(&CFRelease)>;

bool hasFileUrl(PasteboardRef pasteboard, PasteboardItemID item)
{
  PasteboardFlavorFlags flags;
  return PasteboardGetItemFlavorFlags(pasteboard, item, CFSTR("public.file-url"), &flags) == noErr;
}

void putFileUrls(PasteboardRef pasteboard, const QList<QString> &paths)
{
  for (qsizetype index = 0; index < paths.size(); ++index) {
    const auto url = OSXClipboard::encodeFileUrl(paths.at(index));
    const FileUrlData data(
        CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(url.constData()), url.size()), &CFRelease
    );
    if (!data) {
      break;
    }

    const auto item = reinterpret_cast<PasteboardItemID>(static_cast<std::uintptr_t>(index + 1));
    const auto result = PasteboardPutItemFlavor(pasteboard, item, CFSTR("public.file-url"), data.get(), kPasteboardFlavorNoFlags);
    if (result != noErr) {
      LOG_WARN("failed to write file URL to pasteboard: error %i", result);
      break;
    }
  }
}

} // namespace

namespace {

using Format = IClipboard::Format;

bool isEncodedImage(Format format)
{
  return format >= Format::PNG && format <= Format::SVG;
}

class OSXImageConverter final : public IOSXClipboardConverter
{
public:
  OSXImageConverter(CFStringRef flavor, Format format) : m_flavor(flavor), m_format(format)
  {
  }

  Format getFormat() const override
  {
    return m_format;
  }

  CFStringRef getOSXFormat() const override
  {
    return m_flavor;
  }

  std::string fromIClipboard(const std::string &data) const override
  {
    return data;
  }

  std::string toIClipboard(const std::string &data) const override
  {
    return data;
  }

private:
  CFStringRef m_flavor;
  Format m_format;
};

bool hasFlavor(PasteboardRef board, PasteboardItemID item, const IOSXClipboardConverter &converter)
{
  PasteboardFlavorFlags flags;
  return PasteboardGetItemFlavorFlags(board, item, converter.getOSXFormat(), &flags) == noErr &&
         (!isEncodedImage(converter.getFormat()) || (flags & kPasteboardFlavorSystemTranslated) == 0);
}

} // namespace

//
// OSXClipboard
//

OSXClipboard::OSXClipboard(qsizetype fileLimit) : m_time(0), m_pboard(nullptr), m_fileLimit(fileLimit)
{
  m_converters.push_back(new OSXClipboardHTMLConverter);
  m_converters.push_back(new OSXClipboardBMPConverter);
  m_converters.push_back(new OSXClipboardUTF8Converter);
  m_converters.push_back(new OSXClipboardUTF16Converter);
  m_converters.push_back(new OSXClipboardTextConverter);
  m_converters.push_back(new OSXImageConverter(CFSTR("public.png"), Format::PNG));
  m_converters.push_back(new OSXImageConverter(CFSTR("com.trolltech.anymime.image--png"), Format::PNG));
  m_converters.push_back(new OSXImageConverter(CFSTR("public.jpeg"), Format::JPEG));
  m_converters.push_back(new OSXImageConverter(CFSTR("com.trolltech.anymime.image--jpeg"), Format::JPEG));
  m_converters.push_back(new OSXImageConverter(CFSTR("com.compuserve.gif"), Format::GIF));
  m_converters.push_back(new OSXImageConverter(CFSTR("com.trolltech.anymime.image--gif"), Format::GIF));
  m_converters.push_back(new OSXImageConverter(CFSTR("public.tiff"), Format::TIFF));
  m_converters.push_back(new OSXImageConverter(CFSTR("com.trolltech.anymime.image--tiff"), Format::TIFF));
  m_converters.push_back(new OSXImageConverter(CFSTR("org.webmproject.webp"), Format::WebP));
  m_converters.push_back(new OSXImageConverter(CFSTR("com.trolltech.anymime.image--webp"), Format::WebP));
  m_converters.push_back(new OSXImageConverter(CFSTR("public.svg-image"), Format::SVG));
  m_converters.push_back(new OSXImageConverter(CFSTR("com.trolltech.anymime.image--svg+xml"), Format::SVG));

  OSStatus createErr = PasteboardCreate(kPasteboardClipboard, &m_pboard);
  if (createErr != noErr) {
    LOG_WARN("failed to create clipboard reference: error %i", createErr);
    LOG_ERR("unable to connect to pasteboard, clipboard sharing disabled", createErr);
    m_pboard = nullptr;
    return;
  }

  PasteboardSynchronize(m_pboard);
}

OSXClipboard::~OSXClipboard()
{
  clearConverters();
  if (m_pboard != nullptr) {
    CFRelease(m_pboard);
  }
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

  if (flags & kPasteboardModified) {
    return true;
  }
  return false;
}

void OSXClipboard::add(Format format, const std::string &data)
{
  if (format == Format::Files) {
    if (m_pboard != nullptr && !data.empty()) {
      putFileUrls(m_pboard, ClipboardFiles::materialize(data));
    }
    return;
  }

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
      CFStringRef flavorType = converter->getOSXFormat();
      CFDataRef dataRef = CFDataCreate(kCFAllocatorDefault, (uint8_t *)osXData.data(), osXData.size());
      PasteboardItemID itemID = 0;

      if (dataRef) {
        PasteboardPutItemFlavor(m_pboard, itemID, flavorType, dataRef, kPasteboardFlavorNoFlags);

        CFRelease(dataRef);
        LOG_DEBUG("added %d bytes to clipboard format: %d", data.size(), format);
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
  if (format == Format::Files) {
    return m_fileLimit > 0 && hasFileUrls();
  }

  if (m_pboard == nullptr)
    return false;

  PasteboardItemID item;
  if (PasteboardGetItemIdentifier(m_pboard, 1, &item) != noErr) {
    return false;
  }

  for (const auto *converter : m_converters) {
    if (converter->getFormat() == format && hasFlavor(m_pboard, item, *converter)) {
      return true;
    }
  }

  return false;
}

std::string OSXClipboard::get(Format format) const
{
  if (format == Format::Files) {
    return m_fileLimit > 0 ? ClipboardFiles::pack(filePaths(), m_fileLimit) : std::string{};
  }

  CFStringRef type;
  PasteboardItemID item;
  std::string result;

  if (m_pboard == nullptr)
    return result;

  if (PasteboardGetItemIdentifier(m_pboard, 1, &item) != noErr) {
    return result;
  }

  // find the converter for the first clipboard format we can handle
  IOSXClipboardConverter *converter = nullptr;
  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    converter = *index;

    type = converter->getOSXFormat();

    if (converter->getFormat() == format && hasFlavor(m_pboard, item, *converter)) {
      break;
    }
    converter = nullptr;
  }

  // if no converter then we don't recognize any formats
  if (converter == nullptr) {
    LOG_DEBUG("unable to find converter for data");
    return result;
  }

  // get the clipboard data.
  CFDataRef buffer = nullptr;
  try {
    OSStatus err = PasteboardCopyItemFlavorData(m_pboard, item, type, &buffer);

    if (err != noErr) {
      throw err;
    }

    result = std::string((char *)CFDataGetBytePtr(buffer), CFDataGetLength(buffer));
  } catch (OSStatus err) {
    LOG_DEBUG("exception thrown in OSXClipboard::get MacError (%d)", err);
  } catch (...) {
    LOG_DEBUG("unknown exception in OSXClipboard::get");
    RETHROW_THREADEXCEPTION
  }

  if (buffer != nullptr)
    CFRelease(buffer);

  return converter->toIClipboard(result);
}

bool OSXClipboard::hasFileUrls() const
{
  ItemCount count = 0;
  if (m_pboard == nullptr || PasteboardGetItemCount(m_pboard, &count) != noErr) {
    return false;
  }
  const auto maxItems = std::min<CFIndex>(count, ClipboardFiles::maxFileCount);
  for (CFIndex index = 1; index <= maxItems; ++index) {
    PasteboardItemID item;
    if (PasteboardGetItemIdentifier(m_pboard, index, &item) == noErr && hasFileUrl(m_pboard, item)) {
      return true;
    }
  }
  return false;
}

QByteArray OSXClipboard::encodeFileUrl(const QString &path)
{
  return QUrl::fromLocalFile(QFileInfo(path).isDir() ? path + u'/' : path).toEncoded();
}

QList<QString> OSXClipboard::filePaths() const
{
  ItemCount count = 0;
  if (m_pboard == nullptr || PasteboardGetItemCount(m_pboard, &count) != noErr ||
      count > ClipboardFiles::maxFileCount) {
    return {};
  }

  QList<QString> paths;
  for (CFIndex index = 1; index <= count; ++index) {
    PasteboardItemID item;
    if (PasteboardGetItemIdentifier(m_pboard, index, &item) != noErr || !hasFileUrl(m_pboard, item)) {
      continue;
    }
    CFDataRef buffer = nullptr;
    const auto result = PasteboardCopyItemFlavorData(m_pboard, item, CFSTR("public.file-url"), &buffer);
    const FileUrlData data(buffer, &CFRelease);
    if (result != noErr || !data) {
      return {};
    }
    auto url = QUrl::fromEncoded(
        QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(data.get())), CFDataGetLength(data.get())),
        QUrl::StrictMode
    );
    if (!url.isLocalFile() || (!url.host().isEmpty() && url.host() != QStringLiteral("localhost"))) {
      return {};
    }
    url.setHost(QString{});

    // Finder can put a file reference URL on the pasteboard instead of a filesystem path.
    const NativeFileUrl nativeUrl(url.toCFURL(), &CFRelease);
    if (!nativeUrl) {
      return {};
    }
    if (CFURLIsFileReferenceURL(nativeUrl.get())) {
      const NativeFileUrl pathUrl(CFURLCreateFilePathURL(kCFAllocatorDefault, nativeUrl.get(), nullptr), &CFRelease);
      if (!pathUrl) {
        return {};
      }
      url = QUrl::fromCFURL(pathUrl.get());
    }

    const auto path = url.toLocalFile();
    if (!path.startsWith(QLatin1Char('/'))) {
      return {};
    }
    paths.append(path);
  }
  return paths;
}

void OSXClipboard::clearConverters()
{

  for (ConverterList::iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    delete *index;
  }
  m_converters.clear();
}
