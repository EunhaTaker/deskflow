/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardMedia.h"

#include "common/ClipboardFiles.h"
#include "deskflow/ClipboardPaste.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <algorithm>
#include <deque>
#include <exception>
#include <mutex>
#include <string_view>
#include <utility>

namespace {

using Format = IClipboard::Format;
constexpr size_t maxBlockSize = 64 * 1024;
constexpr size_t clipboardHeaderSize = sizeof(uint32_t);
constexpr size_t formatHeaderSize = 2 * sizeof(uint32_t);
constexpr auto firstMediaFormat = static_cast<uint32_t>(Format::Bitmap);
constexpr auto fileFormat = static_cast<uint32_t>(Format::Files);

bool writeBytes(QFile &file, std::string_view data)
{
  while (!data.empty()) {
    const auto count = std::min(data.size(), maxBlockSize);
    if (file.write(data.data(), static_cast<qint64>(count)) != static_cast<qint64>(count)) {
      return false;
    }
    data.remove_prefix(count);
  }
  return true;
}

bool readBytes(QFile &file, char *destination, size_t remaining)
{
  while (remaining != 0) {
    const auto count = file.read(destination, static_cast<qint64>(std::min(remaining, maxBlockSize)));
    if (count <= 0) {
      return false;
    }
    destination += count;
    remaining -= static_cast<size_t>(count);
  }
  return true;
}

bool writeFiles(QFile &file, const QList<QString> &paths, size_t limit)
{
  const auto headerOffset = file.pos();
  char header[formatHeaderSize]{};
  if (file.write(header, sizeof(header)) != sizeof(header)) {
    return false;
  }

  const auto filesOffset = file.pos();
  if (!ClipboardFiles::packTo(file, paths, static_cast<qsizetype>(limit))) {
    return false;
  }
  const auto end = file.pos();
  qToBigEndian(fileFormat, header);
  qToBigEndian(static_cast<uint32_t>(end - filesOffset), header + clipboardHeaderSize);
  return file.seek(headerOffset) && file.write(header, sizeof(header)) == sizeof(header) && file.seek(end);
}

} // namespace

void retainClipboardFiles(std::shared_ptr<const QTemporaryDir> directory)
{
  if (!directory) {
    return;
  }

  constexpr size_t retainedTransfers = 16;
  static std::mutex mutex;
  static std::deque<std::shared_ptr<const QTemporaryDir>> recent;
  std::shared_ptr<const QTemporaryDir> expired;
  {
    const std::scoped_lock lock(mutex);
    std::erase(recent, directory);
    recent.push_back(std::move(directory));
    if (recent.size() > retainedTransfers) {
      // Removing a directory may take time. Release it outside the lock.
      expired = std::move(recent.front());
      recent.pop_front();
    }
  }
}

ClipboardMediaPayload writeClipboardMedia(const ClipboardMediaSource &source, const ClipboardLimits &limits)
{
  try {
    auto payload = std::make_shared<ClipboardMediaFile>();
    if (!payload->isValid()) {
      return {};
    }
    QFile file(payload->path());
    if (!file.open(QIODevice::ReadWrite | QIODevice::NewOnly)) {
      return {};
    }

    // Reuse the clipboard format envelope. The Files record is streamed into the spool.
    auto imageLimits = limits;
    imageLimits.fileBytes = 0;
    std::string_view imageData = source.images;
    if (!imageLimits.acceptsPaste(imageData)) {
      imageData = {};
    }
    const char emptyHeader[clipboardHeaderSize]{};
    const auto count = imageData.empty() ? 0 : qFromBigEndian<uint32_t>(imageData.data());
    if (!writeBytes(file, imageData.empty() ? std::string_view(emptyHeader, sizeof(emptyHeader)) : imageData)) {
      return {};
    }

    const auto filesOffset = file.pos();
    if (!source.paths.isEmpty() && limits.fileBytes > clipboardHeaderSize + formatHeaderSize &&
        limits.pasteWireLimit() > static_cast<size_t>(filesOffset) + formatHeaderSize) {
      const auto fileBudget = std::min(
          limits.fileBytes - clipboardHeaderSize - formatHeaderSize,
          limits.pasteWireLimit() - static_cast<size_t>(filesOffset) - formatHeaderSize
      );
      if (writeFiles(file, source.paths, fileBudget)) {
        char header[clipboardHeaderSize];
        qToBigEndian(count + 1u, header);
        return file.seek(0) && file.write(header, sizeof(header)) == sizeof(header) && file.flush() ? payload : nullptr;
      }
      // A file may have been moved or changed since the clipboard was copied.
      if (!file.resize(filesOffset)) {
        return {};
      }
    }
    return count != 0 && file.flush() ? payload : nullptr;
  } catch (const std::exception &) {
    return {};
  }
}

std::shared_ptr<const ClipboardMediaContents>
readClipboardMedia(const ClipboardMediaPayload &payload, const ClipboardLimits &limits)
{
  try {
    if (!payload || !payload->isValid()) {
      return {};
    }
    QFile file(payload->path());
    if (!file.open(QIODevice::ReadOnly) || file.size() < static_cast<qint64>(clipboardHeaderSize) ||
        static_cast<size_t>(file.size()) > limits.pasteWireLimit()) {
      return {};
    }

    char header[formatHeaderSize];
    if (!readBytes(file, header, clipboardHeaderSize)) {
      return {};
    }
    const auto count = qFromBigEndian<uint32_t>(header);
    if (count == 0 || count > fileFormat - firstMediaFormat + 1) {
      return {};
    }

    auto contents = std::make_shared<ClipboardMediaContents>();
    contents->images.resize(clipboardHeaderSize);
    uint32_t imageCount = 0;
    uint32_t seenFormats = 0;
    for (uint32_t i = 0; i < count; ++i) {
      if (!readBytes(file, header, sizeof(header))) {
        return {};
      }
      const auto format = qFromBigEndian<uint32_t>(header);
      const auto size = qFromBigEndian<uint32_t>(header + clipboardHeaderSize);
      if (format < firstMediaFormat || format > fileFormat || size == 0 || size > file.size() - file.pos()) {
        return {};
      }
      const uint32_t bit = 1u << (format - firstMediaFormat);
      if (seenFormats & bit) {
        return {};
      }
      seenFormats |= bit;

      if (format == fileFormat) {
        if (clipboardHeaderSize + formatHeaderSize + size > limits.fileBytes) {
          return {};
        }
        const auto directory =
            std::make_shared<QTemporaryDir>(QDir::temp().filePath(QStringLiteral("deskflow-paste-files-XXXXXX")));
        if (!directory->isValid()) {
          return {};
        }
        contents->paths = ClipboardFiles::extract(file, size, QDir(directory->path()));
        if (contents->paths.isEmpty()) {
          return {};
        }
        contents->directory = directory;
      } else {
        auto &images = contents->images;
        if (images.size() + formatHeaderSize + size > limits.imageBytes) {
          return {};
        }
        images.append(header, sizeof(header));
        const auto offset = images.size();
        images.resize(offset + size);
        if (!readBytes(file, images.data() + offset, size)) {
          return {};
        }
        ++imageCount;
      }
    }
    if (!file.atEnd()) {
      return {};
    }
    if (imageCount != 0) {
      qToBigEndian(imageCount, contents->images.data());
    } else {
      contents->images.clear();
    }
    return contents;
  } catch (const std::exception &) {
    return {};
  }
}
