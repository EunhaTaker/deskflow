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
#include <vector>

namespace {

constexpr std::string_view signature = "DFL1";
constexpr size_t maxNameBytes = 255 * 4;
constexpr size_t retainedTransfers = 16;

struct FileEntry
{
  QString name;
  std::string_view contents;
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
  std::vector<FileEntry> files;
  files.reserve(count);
  for (quint32 i = 0; i < count; ++i) {
    quint32 nameSize, contentSize;
    if (!readSize(data, nameSize) || !readSize(data, contentSize) || nameSize > maxNameBytes ||
        nameSize > data.size() || contentSize > data.size() - nameSize) {
      return {};
    }
    QStringDecoder decode(QStringDecoder::Utf8, QStringConverter::Flag::Stateless | QStringConverter::Flag::ConvertInitialBom);
    QString name = decode(QByteArrayView(data.data(), nameSize));
    if (decode.hasError() || !isPortableName(name)) {
      return {};
    }
    files.push_back({std::move(name), data.substr(nameSize, contentSize)});
    data.remove_prefix(static_cast<size_t>(nameSize) + contentSize);
  }
  return data.empty() ? files : std::vector<FileEntry>{};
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
  for (const auto &path : paths) {
    const QFileInfo info(path);
    const auto name = info.fileName();
    if (!info.isFile() || info.isSymLink() || !isPortableName(name)) {
      return {};
    }

    const auto nameBytes = name.toUtf8();
    const auto headerSize = 2 * sizeof(quint32) + static_cast<size_t>(nameBytes.size());
    QFile file(path);
    if (headerSize > limit - data.size() || !file.open(QIODevice::ReadOnly)) {
      return {};
    }
    const auto size = file.size();
    if (size < 0 || static_cast<size_t>(size) > limit - data.size() - headerSize) {
      return {};
    }
    const auto contents = file.read(size);
    if (contents.size() != size || file.error() != QFileDevice::NoError || !file.atEnd()) {
      return {};
    }
    appendSize(data, static_cast<quint32>(nameBytes.size()));
    appendSize(data, static_cast<quint32>(size));
    data.append(nameBytes.constData(), static_cast<size_t>(nameBytes.size()));
    data.append(contents.constData(), static_cast<size_t>(size));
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
  if (digest == lastDigest && std::ranges::all_of(lastPaths, [](const auto &path) { return QFileInfo::exists(path); })) {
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
    const auto path = transfer.filePath(folder + u'/' + entry.name);
    QFile file(path);
    const auto size = static_cast<qint64>(entry.contents.size());
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) || file.write(entry.contents.data(), size) != size ||
        !file.flush()) {
      return {};
    }
    paths.push_back(path);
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
