/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "MSWindowsClipboardTests.h"

#include "arch/Arch.h"
#include "base/EventQueue.h"
#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardMedia.h"
#include "platform/IMSWindowsClipboardFacade.h"
#include "platform/MSWindowsClipboard.h"
#include "platform/MSWindowsClipboardBitmapConverter.h"
#include "platform/MSWindowsClipboardFiles.h"

#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtEndian>
#include <atomic>
#include <cstdio>
#include <string_view>
#include <thread>

void MSWindowsClipboardTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Verbose);

  m_window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  QVERIFY(m_window != nullptr);
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));
  const bool emptied = clipboard.empty();
  clipboard.close();
  QVERIFY(emptied);
}

void MSWindowsClipboardTests::cleanupTestCase()
{
  if (m_window == nullptr) {
    return;
  }
  MSWindowsClipboard clipboard(m_window);
  if (clipboard.open(0)) {
    clipboard.emptyUnowned();
    clipboard.close();
  }
  DestroyWindow(m_window);
}

void MSWindowsClipboardTests::cleanup()
{
  CloseClipboard();
}

void MSWindowsClipboardTests::emptyUnusedClipboard()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.emptyUnowned());
}

void MSWindowsClipboardTests::emptyOpenCalled()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());
}

void MSWindowsClipboardTests::emptySingleFormat()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));

  clipboard.add(IClipboard::Format::Text, m_testString);
  QVERIFY(clipboard.empty());
  QVERIFY(!clipboard.has(IClipboard::Format::Text));
}

void MSWindowsClipboardTests::addValue()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));

  clipboard.add(IClipboard::Format::Text, m_testString);
  QCOMPARE(clipboard.get(IClipboard::Format::Text), m_testString);
}

void MSWindowsClipboardTests::replaceValue()
{
  using enum IClipboard::Format;

  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));

  clipboard.add(Text, m_testString);
  clipboard.add(Text, m_testString2);

  QCOMPARE(clipboard.get(Text), m_testString2);
}

void MSWindowsClipboardTests::openTimeIsOne()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(1));
}

void MSWindowsClipboardTests::closeIsOpen()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(1));
  clipboard.close();
}

void MSWindowsClipboardTests::getTimeOpenWithNoEmpty()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(1));
  // this behavior is different to that of Clipboard which only
  // returns the value passed into open(t) after empty() is called.
  QCOMPARE(clipboard.getTime(), 1);
}

void MSWindowsClipboardTests::getTimeOpenAndEmpty()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(1));
  QVERIFY(clipboard.empty());
  QCOMPARE(clipboard.getTime(), 1);
}

void MSWindowsClipboardTests::has_withFormatAdded()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());

  clipboard.add(IClipboard::Format::Text, m_testString);
  QVERIFY(clipboard.has(IClipboard::Format::Text));
}

void MSWindowsClipboardTests::has_withNoFormatAdded()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());
  QCOMPARE(clipboard.get(IClipboard::Format::Text), "");
}

void MSWindowsClipboardTests::getNonEmptyText()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());

  clipboard.add(IClipboard::Format::Text, m_testString);
  QCOMPARE(clipboard.get(IClipboard::Format::Text), m_testString);
}

void MSWindowsClipboardTests::isOwnedByDeskflow()
{
  MSWindowsClipboard clipboard(m_window);
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.isOwnedByDeskflow());
}

void MSWindowsClipboardTests::normalisesMalformedMacBitmap()
{
  // A 1x1 top-down macOS DIB that incorrectly declares a V5 header.
  constexpr qsizetype headerSize = sizeof(BITMAPINFOHEADER);
  std::string dib(headerSize + 4, '\0');
  auto *raw = reinterpret_cast<quint8 *>(&dib[0]);
  qToLittleEndian<quint32>(sizeof(BITMAPV5HEADER), raw); // claims V5 but only has an INFOHEADER
  qToLittleEndian<quint32>(1, raw + 4);
  qToLittleEndian<quint32>(-1, raw + 8);
  qToLittleEndian<quint16>(1, raw + 12);
  qToLittleEndian<quint16>(32, raw + 14);
  qToLittleEndian<quint32>(BI_BITFIELDS, raw + 16);
  raw[headerSize + 3] = 0xff;

  MSWindowsClipboardBitmapConverter converter;
  const auto handle = converter.fromIClipboard(dib);
  QVERIFY(handle != nullptr);
  QCOMPARE(GlobalSize(handle), SIZE_T(headerSize + 4));
  const auto *result = static_cast<const quint8 *>(GlobalLock(handle));
  QVERIFY(result != nullptr);
  QCOMPARE(qFromLittleEndian<quint32>(result), quint32(headerSize));
  QCOMPARE(qFromLittleEndian<quint32>(result + 16), quint32(BI_RGB));
  QCOMPARE(result[headerSize + 3], quint8(0xff));
  GlobalUnlock(handle);
  GlobalFree(handle);
}

void MSWindowsClipboardTests::preservesHealthyMacV5Bitmap()
{
  // A complete 1x1 top-down macOS V5 DIB with BGRA colour masks and one pixel.
  constexpr qsizetype headerSize = sizeof(BITMAPV5HEADER);
  std::string dib(headerSize + 4, '\0');
  auto *raw = reinterpret_cast<quint8 *>(&dib[0]);
  qToLittleEndian<quint32>(headerSize, raw);
  qToLittleEndian<quint32>(1, raw + 4);
  qToLittleEndian<quint32>(-1, raw + 8);
  qToLittleEndian<quint16>(1, raw + 12);
  qToLittleEndian<quint16>(32, raw + 14);
  qToLittleEndian<quint32>(BI_BITFIELDS, raw + 16);
  qToLittleEndian<quint32>(0x00ff0000, raw + 40);
  qToLittleEndian<quint32>(0x0000ff00, raw + 44);
  qToLittleEndian<quint32>(0x000000ff, raw + 48);
  qToLittleEndian<quint32>(0xff000000, raw + 52);
  raw[headerSize] = 0x12;
  raw[headerSize + 1] = 0x34;
  raw[headerSize + 2] = 0x56;
  raw[headerSize + 3] = 0x78;

  MSWindowsClipboardBitmapConverter converter;
  const auto handle = converter.fromIClipboard(dib);
  QVERIFY(handle != nullptr);
  QCOMPARE(GlobalSize(handle), SIZE_T(dib.size()));
  const auto *result = static_cast<const char *>(GlobalLock(handle));
  QVERIFY(result != nullptr);
  QCOMPARE(std::string(result, GlobalSize(handle)), dib);
  GlobalUnlock(handle);
  GlobalFree(handle);
}

void MSWindowsClipboardTests::publishesPngUnderBothNativeNames()
{
  class ClipboardWrites final : public IMSWindowsClipboardFacade
  {
  public:
    void write(HANDLE data, UINT format) override
    {
      const auto *pixels = static_cast<const char *>(GlobalLock(data));
      if (pixels != nullptr) {
        bytes.insert(format, QByteArray(pixels, static_cast<qsizetype>(GlobalSize(data))));
        GlobalUnlock(data);
      }
      GlobalFree(data);
    }

    QHash<UINT, QByteArray> bytes;
  };

  ClipboardWrites writes;
  MSWindowsClipboard clipboard(nullptr);
  clipboard.setFacade(writes);
  const auto png =
      QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DQAAAEgQGALFXOsAAAAABJRU5ErkJggg==");
  clipboard.add(IClipboard::Format::PNG, png.toStdString());

  QCOMPARE(writes.bytes.value(RegisterClipboardFormatW(L"PNG")), png);
  QCOMPARE(writes.bytes.value(RegisterClipboardFormatW(L"image/png")), png);
}

void MSWindowsClipboardTests::requestsMediaWhenAnotherProcessReadsIt_data()
{
  QTest::addColumn<bool>("files");
  QTest::newRow("PNG") << false;
  QTest::newRow("file") << true;
}

void MSWindowsClipboardTests::requestsMediaWhenAnotherProcessReadsIt()
{
  QFETCH(bool, files);
  Arch arch;
  arch.init();
  EventQueue events;
  auto endpoint = std::make_shared<ClipboardPasteEndpoint>(&events, this);

  const std::string expected = "deferred media bytes";
  auto media = std::make_shared<ClipboardMediaContents>();
  Clipboard clipboard;
  if (files) {
    auto directory = std::make_shared<QTemporaryDir>();
    QVERIFY(directory->isValid());
    QFile file(directory->filePath(QStringLiteral("sample.txt")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(expected.data(), expected.size()), expected.size());
    file.close();
    media->paths = {file.fileName()};
    media->directory = std::move(directory);
    clipboard.setLocalFilePaths(media->paths);
  } else {
    clipboard.open(0);
    clipboard.add(IClipboard::Format::PNG, expected);
    clipboard.close();
    media->images = clipboard.marshall();
  }
  ClipboardPasteStore store;
  store.offer(clipboard, kClipboardClipboard, ClipboardLimits{1024, 1024, 1024});
  const auto offer = ClipboardOffer::read(&clipboard);
  QVERIFY(offer.token != 0);

  std::atomic<int> requests = 0;
  events.addHandler(EventTypes::ClipboardPasteRequested, this, [&](const Event &event) {
    const auto &request = static_cast<ClipboardPasteEvent *>(event.getDataObject())->request;
    ++requests;
    request->complete(request->token() == offer.token ? media : nullptr);
  });
  std::thread core([&] { events.loop(); });
  const auto stop = qScopeGuard([&] {
    endpoint->close();
    events.addEvent(Event(EventTypes::Quit));
    core.join();
  });
  events.waitForReady();

  MSWindowsClipboard::installOffer(&clipboard, offer, endpoint);
  const UINT format = files ? CF_HDROP : RegisterClipboardFormatW(L"PNG");
  QTRY_VERIFY(MSWindowsClipboard::ownsOffer() && IsClipboardFormatAvailable(format));
  QCOMPARE(requests.load(), 0);

  QProcess reader;
  const QStringList arguments{
      QStringLiteral("--read-deferred-clipboard"), files ? QStringLiteral("files") : QStringLiteral("png")
  };
  reader.start(QCoreApplication::applicationFilePath(), arguments);
  QVERIFY(reader.waitForStarted());
  QTRY_COMPARE(reader.state(), QProcess::NotRunning);
  QVERIFY2(reader.exitCode() == 2, reader.readAllStandardError().constData());
  QCOMPARE(requests.load(), 0);
  QVERIFY(IsClipboardFormatAvailable(format));

  MSWindowsClipboard::notifyPasteShortcut();
  reader.start(QCoreApplication::applicationFilePath(), arguments);
  QVERIFY(reader.waitForStarted());
  QTRY_COMPARE(reader.state(), QProcess::NotRunning);
  QVERIFY2(reader.exitCode() == 0, reader.readAllStandardError().constData());
  QCOMPARE(requests.load(), 1);
  QCOMPARE(reader.readAllStandardOutput().toStdString(), expected);

  reader.start(QCoreApplication::applicationFilePath(), arguments);
  QVERIFY(reader.waitForStarted());
  QTRY_COMPARE(reader.state(), QProcess::NotRunning);
  QVERIFY2(reader.exitCode() == 0, reader.readAllStandardError().constData());
  QCOMPARE(requests.load(), 1);

  if (files) {
    const auto path = media->paths.front();
    media.reset();
    MSWindowsClipboard replacement(m_window);
    QVERIFY(replacement.open(0));
    const bool emptied = replacement.empty();
    replacement.close();
    QVERIFY(emptied);
    QVERIFY(QFileInfo::exists(path));
  }
}

int main(int argc, char **argv)
{
  if (argc == 3 && std::string_view(argv[1]) == "--read-deferred-clipboard") {
    const bool files = std::string_view(argv[2]) == "files";
    const QDeadlineTimer deadline(1000);
    while (!OpenClipboard(nullptr)) {
      const DWORD error = GetLastError();
      if (error != ERROR_ACCESS_DENIED || deadline.hasExpired()) {
        std::fprintf(stderr, "OpenClipboard: %lu\n", error);
        return 1;
      }
      Sleep(10);
    }
    const auto close = qScopeGuard([] { CloseClipboard(); });
    const auto handle = GetClipboardData(files ? CF_HDROP : RegisterClipboardFormatW(L"PNG"));
    if (!handle) {
      std::fprintf(stderr, "GetClipboardData: %lu\n", GetLastError());
      return 2;
    }
    if (files) {
      const auto paths = MSWindowsClipboardFiles::pathsFromHandle(handle);
      if (paths.size() != 1) {
        return 3;
      }
      QFile file(paths.front());
      if (!file.open(QIODevice::ReadOnly)) {
        return 4;
      }
      const auto data = file.readAll();
      std::fwrite(data.constData(), 1, data.size(), stdout);
      return 0;
    }
    const auto *data = static_cast<const char *>(GlobalLock(handle));
    if (!data) {
      return 3;
    }
    std::fwrite(data, 1, GlobalSize(handle), stdout);
    GlobalUnlock(handle);
    return 0;
  }
  QCoreApplication app(argc, argv);
  MSWindowsClipboardTests tests;
  return QTest::qExec(&tests, argc, argv);
}
