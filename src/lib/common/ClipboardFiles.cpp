/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "common/ClipboardFiles.h"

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

struct FileEntry
{
  QString name;
  std::optional<std::string_view> contents;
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

void appendSize(std::string &data, quint32 size)
{
  char encoded[sizeof(size)];
  qToBigEndian(size, encoded);
  data.append(encoded, sizeof(encoded));
}

bool readSize(std::string_view &data, quint32 &size)
{
  if (data.size() < sizeof(size)) {
    return false;
  }
  size = qFromBigEndian<quint32>(data.data());
  data.remove_prefix(sizeof(size));
  return true;
}

bool packEntry(const QFileInfo &info, std::string &data, size_t limit, size_t &entriesLeft, unsigned depth)
{
  const auto name = info.fileName();
  if (depth > maxDepth || entriesLeft == 0 || info.isSymLink() || info.isJunction() || !isPortableName(name)) {
    return false;
  }
  --entriesLeft;

  const auto nameBytes = name.toUtf8();
  const auto headerSize = 2 * sizeof(quint32) + static_cast<size_t>(nameBytes.size());
  if (headerSize > limit - data.size()) {
    return false;
  }
  const auto available = limit - data.size() - headerSize;
  appendSize(data, static_cast<quint32>(nameBytes.size()));

  if (info.isDir()) {
    if (sizeof(quint32) > available) {
      return false;
    }
    appendSize(data, directoryMarker);
    data.append(nameBytes.constData(), static_cast<size_t>(nameBytes.size()));
    const auto countOffset = data.size();
    appendSize(data, 0);

    quint32 childCount = 0;
    std::error_code error;
    std::filesystem::directory_iterator child(info.filesystemFilePath(), error);
    const std::filesystem::directory_iterator end;
    while (!error && child != end) {
      if (!packEntry(QFileInfo(child->path()), data, limit, entriesLeft, depth + 1)) {
        return false;
      }
      ++childCount;
      child.increment(error);
    }
    qToBigEndian(childCount, data.data() + countOffset);
    return !error;
  }

  QFile file(info.filePath());
  if (!info.isFile() || !file.open(QIODevice::ReadOnly)) {
    return false;
  }
  const auto size = file.size();
  if (size < 0 || static_cast<size_t>(size) > available) {
    return false;
  }
  const auto contents = file.read(size);
  if (contents.size() != size || file.error() != QFileDevice::NoError || !file.atEnd()) {
    return false;
  }
  appendSize(data, static_cast<quint32>(size));
  data.append(nameBytes.constData(), static_cast<size_t>(nameBytes.size()));
  data.append(contents.constData(), static_cast<size_t>(size));
  return true;
}

std::optional<FileEntry> unpackEntry(std::string_view &data, size_t &entriesLeft, unsigned depth)
{
  quint32 nameSize, contentSize;
  if (depth > maxDepth || entriesLeft == 0 || !readSize(data, nameSize) || !readSize(data, contentSize) ||
      nameSize > maxNameBytes || nameSize > data.size()) {
    return {};
  }
  --entriesLeft;

  QStringDecoder decode(
      QStringDecoder::Utf8, QStringConverter::Flag::Stateless | QStringConverter::Flag::ConvertInitialBom
  );
  FileEntry entry{decode(QByteArrayView(data.data(), nameSize)), {}, {}};
  if (decode.hasError() || !isPortableName(entry.name)) {
    return {};
  }
  data.remove_prefix(nameSize);
  if (contentSize != directoryMarker) {
    if (contentSize > data.size()) {
      return {};
    }
    entry.contents = data.substr(0, contentSize);
    data.remove_prefix(contentSize);
    return entry;
  }

  quint32 childCount;
  if (!readSize(data, childCount) || childCount > entriesLeft) {
    return {};
  }
  for (quint32 i = 0; i < childCount; ++i) {
    auto child = unpackEntry(data, entriesLeft, depth + 1);
    if (!child) {
      return {};
    }
    entry.children.push_back(std::move(*child));
  }
  return entry;
}

std::vector<FileEntry> unpack(std::string_view data)
{
  if (data.size() > ClipboardFiles::maxPayloadSize || !data.starts_with(signature)) {
    return {};
  }
  data.remove_prefix(signature.size());

  quint32 count;
  if (!readSize(data, count) || count == 0 || count > ClipboardFiles::maxFileCount) {
    return {};
  }
  size_t entriesLeft = maxEntryCount;
  std::vector<FileEntry> files;
  files.reserve(count);
  for (quint32 i = 0; i < count; ++i) {
    auto entry = unpackEntry(data, entriesLeft, 0);
    if (!entry) {
      return {};
    }
    files.push_back(std::move(*entry));
  }
  return data.empty() ? files : std::vector<FileEntry>{};
}

bool writeEntry(const FileEntry &entry, const QDir &parent)
{
  const auto path = parent.filePath(entry.name);
  if (entry.contents) {
    QFile file(path);
    const auto size = static_cast<qint64>(entry.contents->size());
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(entry.contents->data(), size) == size &&
           file.flush();
  }
  if (!parent.mkdir(entry.name)) {
    return false;
  }
  const QDir directory(path);
  return std::ranges::all_of(entry.children, [&](const auto &child) { return writeEntry(child, directory); });
}

bool stagedEntryExists(const FileEntry &entry, const QString &path)
{
  const QFileInfo info(path);
  if (info.isSymLink() || info.isJunction()) {
    return false;
  }
  if (entry.contents) {
    return info.isFile() && info.size() == static_cast<qint64>(entry.contents->size());
  }
  const QDir directory(path);
  return info.isDir() && std::ranges::all_of(entry.children, [&](const auto &child) {
           return stagedEntryExists(child, directory.filePath(child.name));
         });
}

} // namespace

std::string ClipboardFiles::pack(const QList<QString> &paths, qsizetype byteLimit)
{
  if (paths.empty() || paths.size() > maxFileCount || byteLimit < static_cast<qsizetype>(signature.size() + 4)) {
    return {};
  }
  std::string data(signature);
  appendSize(data, static_cast<quint32>(paths.size()));
  const auto limit = static_cast<size_t>(std::min(byteLimit, maxPayloadSize));
  size_t entriesLeft = maxEntryCount;
  for (const auto &path : paths) {
    if (path.isEmpty() || !packEntry(QFileInfo(QDir::cleanPath(path)), data, limit, entriesLeft, 0)) {
      return {};
    }
  }
  return data;
}

qsizetype ClipboardFiles::count(std::string_view data)
{
  return static_cast<qsizetype>(unpack(data).size());
}

QList<QString> ClipboardFiles::materialize(std::string_view data)
{
  const auto files = unpack(data);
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
  QList<QString> paths;
  for (const auto &entry : files) {
    const auto folder = QString::number(paths.size());
    if (!QDir(transfer.path()).mkdir(folder)) {
      return {};
    }
    const QDir parent(transfer.filePath(folder));
    if (!writeEntry(entry, parent)) {
      return {};
    }
    paths.push_back(parent.filePath(entry.name));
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
