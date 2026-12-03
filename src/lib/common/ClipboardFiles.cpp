/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "common/ClipboardFiles.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <deque>
#include <filesystem>
#include <limits>
#include <optional>
#include <vector>

namespace {

constexpr std::string_view signature = "DFL1";
constexpr size_t maxNameBytes = 255 * 4;
// Directory entries use the length field to mark a child count followed by nested entries.
constexpr quint32 directoryMarker = std::numeric_limits<quint32>::max();
constexpr size_t maxEntryCount = 8192;
constexpr unsigned maxDepth = 64;
constexpr size_t retainedTransfers = 16;
constexpr size_t transferBlockSize = 64 * 1024;
constexpr qsizetype maxBufferedPayloadSize = 64 * 1024 * 1024;

struct FileEntry
{
  QString name;
  std::optional<qint64> offset;
  qint64 size = 0;
  std::vector<FileEntry> children;
};

bool isPortableName(const QString &name)
{
  static const QRegularExpression reserved(
      QStringLiteral("^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³]|CONIN\\$|CONOUT\\$)$"),
      QRegularExpression::CaseInsensitiveOption
  );
  if (name.isEmpty() || name.size() > 255 || name.endsWith(u'.') || name.endsWith(u' ')) {
    return false;
  }
  constexpr QLatin1StringView forbidden("<>:\"/\\|?*");
  return std::ranges::none_of(name, [&](QChar ch) { return ch.unicode() < 32 || forbidden.contains(ch); }) &&
         !reserved.match(name.section(u'.', 0, 0).trimmed()).hasMatch();
}

bool writeSize(QIODevice &output, quint32 size)
{
  char encoded[sizeof(size)];
  qToBigEndian(size, encoded);
  return output.write(encoded, sizeof(encoded)) == sizeof(encoded);
}

bool readSize(QIODevice &input, qint64 end, quint32 &size)
{
  char encoded[sizeof(size)];
  if (end - input.pos() < static_cast<qint64>(sizeof(encoded)) ||
      input.read(encoded, sizeof(encoded)) != sizeof(encoded)) {
    return false;
  }
  size = qFromBigEndian<quint32>(encoded);
  return true;
}

bool copyBytes(QIODevice &input, QIODevice &output, qint64 remaining)
{
  std::array<char, transferBlockSize> buffer;
  while (remaining > 0) {
    const auto size = input.read(buffer.data(), std::min(remaining, static_cast<qint64>(buffer.size())));
    if (size <= 0 || output.write(buffer.data(), size) != size) {
      return false;
    }
    remaining -= size;
  }
  return true;
}

bool packEntry(const QFileInfo &info, QIODevice &output, qint64 end, size_t &entriesLeft, unsigned depth)
{
  const auto name = info.fileName();
  if (depth > maxDepth || entriesLeft == 0 || info.isSymLink() || info.isJunction() || !isPortableName(name)) {
    return false;
  }
  --entriesLeft;

  const auto nameBytes = name.toUtf8();
  const auto headerSize = 2 * static_cast<qint64>(sizeof(quint32)) + nameBytes.size();
  const auto available = end - output.pos() - headerSize;
  if (available < 0 || !writeSize(output, static_cast<quint32>(nameBytes.size()))) {
    return false;
  }

  if (info.isDir()) {
    if (available < static_cast<qint64>(sizeof(quint32)) || !writeSize(output, directoryMarker) ||
        output.write(nameBytes) != nameBytes.size()) {
      return false;
    }
    const auto countOffset = output.pos();
    if (!writeSize(output, 0)) {
      return false;
    }

    quint32 childCount = 0;
    std::error_code error;
    std::filesystem::directory_iterator child(info.filesystemFilePath(), error);
    const std::filesystem::directory_iterator lastChild;
    while (!error && child != lastChild) {
      if (!packEntry(QFileInfo(child->path()), output, end, entriesLeft, depth + 1)) {
        return false;
      }
      ++childCount;
      child.increment(error);
    }
    const auto endOfEntry = output.pos();
    return !error && output.seek(countOffset) && writeSize(output, childCount) && output.seek(endOfEntry);
  }

  QFile file(info.filePath());
  if (!info.isFile() || !file.open(QIODevice::ReadOnly)) {
    return false;
  }
  const auto size = file.size();
  return size >= 0 && size < directoryMarker && size <= available && writeSize(output, static_cast<quint32>(size)) &&
         output.write(nameBytes) == nameBytes.size() && copyBytes(file, output, size) &&
         file.error() == QFileDevice::NoError && file.atEnd();
}

std::optional<FileEntry> unpackEntry(QIODevice &input, qint64 end, size_t &entriesLeft, unsigned depth)
{
  quint32 nameSize, contentSize;
  if (depth > maxDepth || entriesLeft == 0 || !readSize(input, end, nameSize) || !readSize(input, end, contentSize) ||
      nameSize > maxNameBytes || nameSize > end - input.pos()) {
    return {};
  }
  --entriesLeft;

  const auto nameBytes = input.read(nameSize);
  if (nameBytes.size() != nameSize) {
    return {};
  }
  QStringDecoder decode(
      QStringDecoder::Utf8, QStringConverter::Flag::Stateless | QStringConverter::Flag::ConvertInitialBom
  );
  FileEntry entry{decode(nameBytes)};
  if (decode.hasError() || !isPortableName(entry.name)) {
    return {};
  }
  if (contentSize != directoryMarker) {
    const auto offset = input.pos();
    if (contentSize > end - offset || !input.seek(offset + contentSize)) {
      return {};
    }
    entry.offset = offset;
    entry.size = contentSize;
    return entry;
  }

  quint32 childCount;
  if (!readSize(input, end, childCount) || childCount > entriesLeft) {
    return {};
  }
  for (quint32 i = 0; i < childCount; ++i) {
    auto child = unpackEntry(input, end, entriesLeft, depth + 1);
    if (!child) {
      return {};
    }
    entry.children.push_back(std::move(*child));
  }
  return entry;
}

std::vector<FileEntry> unpack(QIODevice &input, qint64 size)
{
  const auto start = input.pos();
  if (input.isSequential() || size < static_cast<qint64>(signature.size()) || size > input.size() - start ||
      input.read(signature.size()) != QByteArrayView(signature.data(), signature.size())) {
    return {};
  }

  const auto end = start + size;
  quint32 count;
  if (!readSize(input, end, count) || count == 0 || count > ClipboardFiles::maxFileCount) {
    return {};
  }
  size_t entriesLeft = maxEntryCount;
  std::vector<FileEntry> files;
  files.reserve(count);
  for (quint32 i = 0; i < count; ++i) {
    auto entry = unpackEntry(input, end, entriesLeft, 0);
    if (!entry) {
      return {};
    }
    files.push_back(std::move(*entry));
  }
  return input.pos() == end ? files : std::vector<FileEntry>{};
}

bool writeEntry(QIODevice &input, const FileEntry &entry, const QDir &parent)
{
  const auto path = parent.filePath(entry.name);
  if (entry.offset) {
    QFile file(path);
    return input.seek(*entry.offset) && file.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
           copyBytes(input, file, entry.size) && file.flush();
  }
  if (!parent.mkdir(entry.name)) {
    return false;
  }
  const QDir directory(path);
  return std::ranges::all_of(entry.children, [&](const auto &child) { return writeEntry(input, child, directory); });
}

QList<QString> writeEntries(QIODevice &input, const std::vector<FileEntry> &files, const QDir &directory)
{
  QList<QString> paths;
  for (const auto &entry : files) {
    // Top-level selections from different parents can have identical names.
    const auto folder = QString::number(paths.size());
    if (!directory.mkdir(folder)) {
      return {};
    }
    const QDir parent(directory.filePath(folder));
    if (!writeEntry(input, entry, parent)) {
      return {};
    }
    paths.push_back(parent.filePath(entry.name));
  }
  return paths;
}

bool stagedEntryExists(const FileEntry &entry, const QString &path)
{
  const QFileInfo info(path);
  if (info.isSymLink() || info.isJunction()) {
    return false;
  }
  if (entry.offset) {
    return info.isFile() && info.size() == entry.size;
  }
  const QDir directory(path);
  return info.isDir() && std::ranges::all_of(entry.children, [&](const auto &child) {
           return stagedEntryExists(child, directory.filePath(child.name));
         });
}

} // namespace

std::string ClipboardFiles::pack(const QList<QString> &paths, qsizetype byteLimit)
{
  QBuffer buffer;
  buffer.open(QIODevice::ReadWrite);
  return packTo(buffer, paths, std::min(byteLimit, maxBufferedPayloadSize)) ? buffer.data().toStdString() : std::string{};
}

bool ClipboardFiles::packTo(QIODevice &output, const QList<QString> &paths, qsizetype byteLimit)
{
  if (paths.empty() || paths.size() > maxFileCount || byteLimit < static_cast<qsizetype>(signature.size() + 4)) {
    return false;
  }
  const auto end = output.pos() + byteLimit;
  constexpr auto signatureSize = static_cast<qint64>(signature.size());
  if (output.isSequential() || output.write(signature.data(), signatureSize) != signatureSize ||
      !writeSize(output, static_cast<quint32>(paths.size()))) {
    return false;
  }
  size_t entriesLeft = maxEntryCount;
  for (const auto &path : paths) {
    if (path.isEmpty() || !packEntry(QFileInfo(QDir::cleanPath(path)), output, end, entriesLeft, 0)) {
      return false;
    }
  }
  return true;
}

qsizetype ClipboardFiles::count(std::string_view data)
{
  if (data.size() > maxBufferedPayloadSize) {
    return 0;
  }
  QBuffer buffer;
  buffer.setData(QByteArray::fromRawData(data.data(), data.size()));
  buffer.open(QIODevice::ReadOnly);
  return static_cast<qsizetype>(unpack(buffer, buffer.size()).size());
}

QList<QString> ClipboardFiles::extract(QIODevice &input, qint64 size, const QDir &directory)
{
  const auto end = input.pos() + size;
  const auto entries = unpack(input, size);
  if (entries.empty()) {
    return {};
  }
  auto paths = writeEntries(input, entries, directory);
  return input.seek(end) ? paths : QList<QString>{};
}

QList<QString> ClipboardFiles::materialize(std::string_view data)
{
  if (data.size() > maxBufferedPayloadSize) {
    return {};
  }
  QBuffer buffer;
  buffer.setData(QByteArray::fromRawData(data.data(), data.size()));
  buffer.open(QIODevice::ReadOnly);
  const auto files = unpack(buffer, buffer.size());
  if (files.empty()) {
    return {};
  }

  static QMutex mutex;
  const QMutexLocker lock(&mutex);
  // The OS clipboard stores paths. Keep the files available for repeated pastes.
  static QTemporaryDir session(QDir::temp().filePath(QStringLiteral("deskflow-clipboard-XXXXXX")));
  static QByteArray lastDigest;
  static QList<QString> lastPaths;
  static std::deque<QString> recentDirectories;
  if (!session.isValid()) {
    return {};
  }
  const auto digest = QCryptographicHash::hash(QByteArrayView(data.data(), data.size()), QCryptographicHash::Sha256);
  if (digest == lastDigest && std::ranges::equal(files, lastPaths, stagedEntryExists)) {
    return lastPaths;
  }

  QTemporaryDir transfer(session.filePath(QStringLiteral("files-XXXXXX")));
  if (!transfer.isValid()) {
    return {};
  }
  auto paths = writeEntries(buffer, files, QDir(transfer.path()));
  if (paths.empty()) {
    return {};
  }
  transfer.setAutoRemove(false);
  recentDirectories.push_back(transfer.path());
  while (recentDirectories.size() > retainedTransfers && QDir(recentDirectories.front()).removeRecursively()) {
    recentDirectories.pop_front();
  }
  lastDigest = digest;
  lastPaths = paths;
  return paths;
}
