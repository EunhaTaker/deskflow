/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "common/ClipboardFiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

class ClipboardFilesTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void roundTrip();
  void roundTripsFoldersWithFiles();
  void rejectsInvalidTransfer();
};

void ClipboardFilesTests::roundTrip()
{
  const QTemporaryDir source;
  QVERIFY(source.isValid());
  QVERIFY(QDir(source.path()).mkdir(QStringLiteral("other")));
  const auto filename = QStringLiteral("图片 😀.png");
  const auto first = source.filePath(filename);
  const auto second = source.filePath(QStringLiteral("other/") + filename);
  const QByteArray data("image\0data", 10);
  {
    QFile file(first);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(data), data.size());
  }
  {
    QFile file(second);
    QVERIFY(file.open(QIODevice::WriteOnly));
  }

  const auto payload = ClipboardFiles::pack({first, second}, 1024);
  QVERIFY(!payload.empty());
  const auto paths = ClipboardFiles::materialize(payload);
  QCOMPARE(paths.size(), 2);
  QVERIFY(paths[0] != paths[1]);
  for (const auto &path : paths) {
    QCOMPARE(QFileInfo(path).fileName(), filename);
  }
  QFile output(paths[0]);
  QVERIFY(output.open(QIODevice::ReadOnly));
  QCOMPARE(output.readAll(), data);
  QCOMPARE(QFileInfo(paths[1]).size(), 0);
  QCOMPARE(ClipboardFiles::materialize(payload), paths);
  QVERIFY(ClipboardFiles::pack({first, second}, static_cast<qsizetype>(payload.size() - 1)).empty());
}

void ClipboardFilesTests::rejectsInvalidTransfer()
{
  const QTemporaryDir source;
  QVERIFY(source.isValid());
  QVERIFY(ClipboardFiles::pack({source.filePath(QStringLiteral("missing"))}, 1024).empty());
  const auto input = source.filePath(QStringLiteral("filename"));
  {
    QFile file(input);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("data"), 4);
  }
  auto payload = ClipboardFiles::pack({input}, 1024);
  QVERIFY(!payload.empty());
  QVERIFY(ClipboardFiles::materialize(std::string_view(payload).substr(0, payload.size() - 1)).empty());
  const auto offset = payload.find("filename");
  QVERIFY(offset != std::string::npos);
  payload.replace(offset, 8, "../other");
  QVERIFY(ClipboardFiles::materialize(payload).empty());
  payload.replace(offset, 8, "CON .bin");
  QVERIFY(ClipboardFiles::materialize(payload).empty());
}

void ClipboardFilesTests::roundTripsFoldersWithFiles()
{
  const QTemporaryDir source;
  QVERIFY(source.isValid());
  const auto folder = source.filePath(QStringLiteral("资料夹"));
  QVERIFY(QDir(folder).mkpath(QStringLiteral("nested/empty")));
  const auto topLevelFile = source.filePath(QStringLiteral("file.txt"));
  for (const auto &path : {topLevelFile, QDir(folder).filePath(QStringLiteral("nested/file.txt"))}) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("contents"), 8);
  }

  const QList<QString> input{folder + u'/', topLevelFile};
  const auto payload = ClipboardFiles::pack(input, 1024);
  QCOMPARE(ClipboardFiles::count(payload), 2);
  const auto output = ClipboardFiles::materialize(payload);
  QCOMPARE(output.size(), 2);
  QCOMPARE(QFileInfo(output.front()).fileName(), QFileInfo(folder).fileName());
  const QDir copied(output.front());
  QVERIFY(QFileInfo(copied.filePath(QStringLiteral("nested/empty"))).isDir());
  for (const auto &path : {copied.filePath(QStringLiteral("nested/file.txt")), output.back()}) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("contents"));
  }
  QVERIFY(ClipboardFiles::pack(input, static_cast<qsizetype>(payload.size() - 1)).empty());
  QCOMPARE(ClipboardFiles::materialize(payload), output);

  QVERIFY(QFile::remove(copied.filePath(QStringLiteral("nested/file.txt"))));
  const auto restored = ClipboardFiles::materialize(payload);
  QCOMPARE(restored.size(), 2);
  QVERIFY(QFileInfo(QDir(restored.front()).filePath(QStringLiteral("nested/file.txt"))).isFile());

  auto malformed = payload;
  const auto nameOffset = malformed.find("nested");
  QVERIFY(nameOffset != std::string::npos);
  malformed.replace(nameOffset, 6, "../bad");
  QCOMPARE(ClipboardFiles::count(malformed), 0);
  QVERIFY(ClipboardFiles::materialize(malformed).empty());
}

QTEST_APPLESS_MAIN(ClipboardFilesTests)

#include "ClipboardFilesTests.moc"
