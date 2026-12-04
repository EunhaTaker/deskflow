/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2011 Nick Bolton
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "OSXClipboardTests.h"

#include "common/ClipboardFiles.h"
#include "platform/OSXClipboard.h"
#include "platform/OSXClipboardUTF8Converter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUrl>
#include <cstdint>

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

void OSXClipboardTests::preservesEncodedPng()
{
  OSXClipboard clipboard;
  QVERIFY(clipboard.empty());
  const auto png =
      QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DQAAAEgQGALFXOsAAAAABJRU5ErkJggg==")
          .toStdString();
  clipboard.add(IClipboard::Format::PNG, png);
  QVERIFY(clipboard.has(IClipboard::Format::PNG));
  QCOMPARE(clipboard.get(IClipboard::Format::PNG), png);
}

void OSXClipboardTests::roundTripsFilesAndFolderAsNativeUrls()
{
  QTemporaryDir folder;
  QVERIFY(folder.isValid());
  QList<QString> sourcePaths{
      folder.filePath(QStringLiteral("file with spaces.txt")), folder.filePath(QStringLiteral("file-\u6d4b\u8bd5.txt"))
  };
  for (const auto &path : sourcePaths) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("clipboard file"), qint64{14});
  }
  QVERIFY(QDir(folder.path()).mkpath(QStringLiteral("folder with spaces/empty")));
  sourcePaths.append(folder.filePath(QStringLiteral("folder with spaces")));
  constexpr qsizetype byteLimit = 4096;
  const auto packed = ClipboardFiles::pack(sourcePaths, byteLimit);
  QVERIFY(!packed.empty());

  OSXClipboard writer;
  QVERIFY(writer.empty());
  writer.add(IClipboard::Format::Files, packed);
  QVERIFY(writer.hasFileUrls());
  QVERIFY(!writer.has(IClipboard::Format::Files));

  OSXClipboard reader(byteLimit);
  QVERIFY(reader.has(IClipboard::Format::Files));
  const auto pastedPaths = reader.filePaths();
  QCOMPARE(pastedPaths.size(), sourcePaths.size());
  QVERIFY(pastedPaths.back().endsWith(u'/'));
  QVERIFY(QDir(pastedPaths.back()).exists(QStringLiteral("empty")));
  QCOMPARE(reader.get(IClipboard::Format::Files), packed);
  QVERIFY(reader.empty());
}

void OSXClipboardTests::resolvesNativeFileReferenceUrls()
{
  QTemporaryDir folder;
  QVERIFY(folder.isValid());
  const QList<QString> sourcePaths{
      folder.filePath(QStringLiteral("file with spaces.txt")),
      folder.filePath(QStringLiteral("folder-\u6d4b\u8bd5")),
  };
  QFile file(sourcePaths.front());
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write("clipboard file"), qint64{14});
  file.close();
  QVERIFY(QDir(sourcePaths.back()).mkpath(QStringLiteral("empty")));

  PasteboardRef pasteboard = nullptr;
  QCOMPARE(PasteboardCreate(kPasteboardClipboard, &pasteboard), noErr);
  const auto clearPasteboard = qScopeGuard([pasteboard] {
    PasteboardClear(pasteboard);
    CFRelease(pasteboard);
  });
  QCOMPARE(PasteboardClear(pasteboard), noErr);

  for (qsizetype index = 0; index < sourcePaths.size(); ++index) {
    const auto pathUrl = QUrl::fromLocalFile(sourcePaths.at(index)).toCFURL();
    QVERIFY(pathUrl);
    const auto releasePathUrl = qScopeGuard([pathUrl] { CFRelease(pathUrl); });
    const auto referenceUrl = CFURLCreateFileReferenceURL(kCFAllocatorDefault, pathUrl, nullptr);
    QVERIFY(referenceUrl);
    const auto releaseReferenceUrl = qScopeGuard([referenceUrl] { CFRelease(referenceUrl); });
    QVERIFY(CFURLIsFileReferenceURL(referenceUrl));

    const auto data = CFURLCreateData(kCFAllocatorDefault, referenceUrl, kCFStringEncodingUTF8, false);
    QVERIFY(data);
    const auto releaseData = qScopeGuard([data] { CFRelease(data); });
    const QByteArrayView encoded(
        reinterpret_cast<const char *>(CFDataGetBytePtr(data)), CFDataGetLength(data)
    );
    QVERIFY(encoded.startsWith("file:///.file/id="));
    const auto item = reinterpret_cast<PasteboardItemID>(static_cast<std::uintptr_t>(index + 1));
    QCOMPARE(PasteboardPutItemFlavor(pasteboard, item, CFSTR("public.file-url"), data, kPasteboardFlavorNoFlags), noErr);
  }

  constexpr qsizetype byteLimit = 4096;
  OSXClipboard reader(byteLimit);
  QVERIFY(reader.hasFileUrls());
  const auto paths = reader.filePaths();
  QCOMPARE(paths.size(), sourcePaths.size());
  for (qsizetype index = 0; index < paths.size(); ++index) {
    const auto filePath = QFileInfo(paths.at(index)).canonicalFilePath();
    QVERIFY(!filePath.isEmpty());
    QCOMPARE(filePath, QFileInfo(sourcePaths.at(index)).canonicalFilePath());
  }
  const auto packed = ClipboardFiles::pack(sourcePaths, byteLimit);
  QVERIFY(!packed.empty());
  QCOMPARE(reader.get(IClipboard::Format::Files), packed);
}

QTEST_MAIN(OSXClipboardTests)
