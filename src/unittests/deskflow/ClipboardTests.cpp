/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2011 Nick Bolton
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardTests.h"
#include "MockEventQueue.h"
#include "common/ClipboardFiles.h"
#include "deskflow/ClipboardMedia.h"

#include <QFile>
#include <QTemporaryDir>

#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardPaste.h"

void ClipboardTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Verbose);
}

void ClipboardTests::basicFunction()
{
  Clipboard clipboard;

  std::string actual = clipboard.marshall();
  // seems to return "\0\0\0\0" but EXPECT_EQ can't assert this,
  // so instead, just assert that first char is '\0'.
  QCOMPARE((int)actual[0], 0);

  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());
  QCOMPARE(clipboard.getTime(), 0);

  clipboard.close();

  QVERIFY(clipboard.open(1));
  QCOMPARE(clipboard.getTime(), 0);
}

void ClipboardTests::basicText()
{
  using enum IClipboard::Format;

  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  QVERIFY(!clipboard.has(Text));
  QCOMPARE(clipboard.get(Text), "");

  clipboard.add(Text, kTestString1);
  QVERIFY(clipboard.has(Text));
  QCOMPARE(clipboard.get(Text), kTestString1);

  std::string actual = clipboard.marshall();
  // string contains other data, but 8th char should be kText.
  QCOMPARE(static_cast<char>(Text), actual.at(7));
  QCOMPARE((int)actual[11], kTestString1.length());

  // // marshall closes the clipboard
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());

  clipboard.add(Text, kTestString2);
  QCOMPARE(clipboard.get(Text), kTestString2);
  clipboard.close();
}

void ClipboardTests::longerText()
{
  std::string text;
  text.append("Deskflow is Free and Open Source Software that lets you ");
  text.append("easily share your mouse and keyboard between multiple ");
  text.append("computers, where each computer has it's own display. No ");
  text.append("special hardware is required, all you need is a local area ");
  text.append("network. Deskflow is supported on Windows, Mac OS X and Linux.");

  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::Text, text);
  clipboard.close();

  std::string actual = clipboard.marshall();

  // 4 asserts here, but that's ok because we're really just asserting 1
  // thing. the 32-bit size value is split into 4 chars. if the size is 287
  // (31 more than the 8-bit max size), the last char "rolls over" to 31
  // (this is caused by a bit-wise & on 0xff and 8-bit truncation). each
  // char before the last stores a bit-shifted version of the number, each
  // 1 more power than the last, which is done by bit-shifting [0] by 24,
  // [1] by 16, [2] by 8 ([3] is not bit-shifted).
  qInfo() << actual;
  QCOMPARE(actual[8], 0);   // 287 >> 24 = 287 / (256^3) = 0
  QCOMPARE(actual[9], 0);   // 287 >> 16 = 287 / (256^2) = 0
  QCOMPARE(actual[10], 1);  // 287 >> 8 = 287 / (256^1) = 1(.121)
  QCOMPARE(actual[11], 31); // 287 - 256 = 31
}

void ClipboardTests::htmlText()
{
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::HTML, kTestString1);
  clipboard.close();

  std::string actual = clipboard.marshall();

  // string contains other data, but 8th char should be kHTML.
  QCOMPARE(static_cast<int>(IClipboard::Format::HTML), static_cast<int>(actual.at(7)));
}

void ClipboardTests::dualText()
{
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::Text, kTestString1);
  clipboard.add(IClipboard::Format::HTML, kTestString2);
  clipboard.close();

  std::string actual = clipboard.marshall();

  // the number of formats is stored inside the first 4 chars.
  // the writeUInt32 function right-aligns numbers in 4 chars,
  // so if you right align 2, it will be "\0\0\0\2" in a string.
  // we assert that the char at the 4th index is 2 (the number of
  // formats that we've added).
  QCOMPARE((int)actual[3], 2);
}

void ClipboardTests::marshalText()
{
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::Text, kTestString1);
  clipboard.close();

  std::string actual = clipboard.marshall();
  // string contains other data, but should end in the string we added.
  QCOMPARE(actual.substr(12), kTestString1);
}

void ClipboardTests::unMarshalText()
{
  Clipboard clipboard;
  std::string data;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)0; // 0 formats added
  clipboard.unmarshall(data, 0);
  clipboard.open(0);

  QVERIFY(!clipboard.has(IClipboard::Format::Text));
  clipboard.close();
}

void ClipboardTests::unMarshalLongerText()
{
  Clipboard clipboard;

  std::string text;
  text.append("Deskflow is Free and Open Source Software that lets you ");
  text.append("easily share your mouse and keyboard between multiple ");
  text.append("computers, where each computer has it's own display. No ");
  text.append("special hardware is required, all you need is a local area ");
  text.append("network. Deskflow is supported on Windows, Mac OS X and Linux.");

  std::string data;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)1; // 1 format added
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)IClipboard::Format::Text;
  data += (char)0;  // 287 >> 24 = 287 / (256^3) = 0
  data += (char)0;  // 287 >> 16 = 287 / (256^2) = 0
  data += (char)1;  // 287 >> 8 = 287 / (256^1) = 1(.121)
  data += (char)31; // 287 - 256 = 31
  data += text;

  clipboard.unmarshall(data, 0);
  clipboard.open(0);
  QCOMPARE(clipboard.get(IClipboard::Format::Text), text);
  clipboard.close();
}

void ClipboardTests::unMarshalTextAndHtml()
{
  Clipboard clipboard;
  std::string data;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)2; // 2 formats added
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)IClipboard::Format::Text;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)14;
  data += kTestString1;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)IClipboard::Format::HTML;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)10;
  data += kTestString2;

  clipboard.unmarshall(data, 0);
  clipboard.open(0);
  QCOMPARE(clipboard.get(IClipboard::Format::Text), kTestString1);
  QCOMPARE(clipboard.get(IClipboard::Format::HTML), kTestString2);
  clipboard.close();
}

void ClipboardTests::equalClipboards()
{
  Clipboard clipboard1;
  clipboard1.open(0);
  clipboard1.add(IClipboard::Format::Text, kTestString1);
  clipboard1.close();

  Clipboard clipboard2;
  Clipboard::copy(&clipboard2, &clipboard1);

  clipboard2.open(0);
  QCOMPARE(clipboard2.get(IClipboard::Format::Text), kTestString1);
  clipboard2.close();
}

void ClipboardTests::omitsOversizeBitmapWhenEncodedImageFits()
{
  using enum IClipboard::Format;
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(Bitmap, std::string(1024, 'q'));
  clipboard.add(PNG, "small PNG");
  clipboard.close();

  Clipboard receiver;
  receiver.unmarshall(clipboard.marshallForTransfer(2048), 0);
  receiver.open(0);
  QVERIFY(receiver.has(Bitmap));
  QCOMPARE(receiver.get(PNG), "small PNG");
  receiver.close();

  const auto compact = clipboard.marshallForTransfer(100);
  QVERIFY(compact.size() <= 100);
  receiver.unmarshall(compact, 0);
  receiver.open(0);
  QVERIFY(!receiver.has(Bitmap));
  QCOMPARE(receiver.get(PNG), "small PNG");
  receiver.close();
}

void ClipboardTests::keepsMediaAtSourceUntilRequested()
{
  using enum IClipboard::Format;
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(Text, "local text");
  clipboard.add(PNG, "original PNG data");
  clipboard.close();

  ClipboardPasteStore source;
  source.offer(clipboard, kClipboardClipboard, ClipboardLimits{1024, 1024, 1024});
  const auto offer = ClipboardOffer::read(&clipboard);
  QVERIFY(offer.token != 0);
  QVERIFY(offer.has(PNG));
  QCOMPARE(offer.fileCount, 0);
  QCOMPARE(clipboard.marshall().find("original PNG data"), std::string::npos);
  QVERIFY(!source.get(offer.token ^ 1u));

  Clipboard pasted;
  const auto snapshot = source.get(offer.token);
  QVERIFY(snapshot);
  pasted.unmarshall(snapshot->images, 0);
  pasted.open(0);
  QCOMPARE(pasted.get(PNG), "original PNG data");
  QVERIFY(!pasted.has(Text));
  pasted.close();
  source.clear();
  QVERIFY(!source.get(offer.token));
}

void ClipboardTests::enforcesSeparatePasteLimits()
{
  using enum IClipboard::Format;
  const QTemporaryDir directory;
  QVERIFY(directory.isValid());
  QFile file(directory.filePath(QStringLiteral("test.txt")));
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write(QByteArray(256, 'f')), 256);
  file.close();

  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(Text, "text");
  clipboard.add(PNG, std::string(256, 'i'));
  clipboard.setLocalFilePaths({file.fileName()});
  clipboard.close();
  ClipboardPasteStore source;
  const ClipboardLimits onlyFiles{0, 128, 4096};
  source.offer(clipboard, kClipboardClipboard, onlyFiles);
  auto offer = ClipboardOffer::read(&clipboard);
  QVERIFY(offer.has(Files));
  QVERIFY(!offer.has(PNG));
  QCOMPARE(offer.fileCount, 1);
  clipboard.open(0);
  QVERIFY(!clipboard.has(Text));
  clipboard.close();
  const auto fileReply = source.get(offer.token);
  QVERIFY(fileReply);
  QCOMPARE(fileReply->paths, QList<QString>{file.fileName()});
  const auto filePayload = writeClipboardMedia(*fileReply, onlyFiles);
  QVERIFY(filePayload);
  const auto copied = readClipboardMedia(filePayload, onlyFiles);
  QVERIFY(copied);
  QCOMPARE(copied->paths.size(), 1);
  QFile copiedFile(copied->paths.front());
  QVERIFY(copiedFile.open(QIODevice::ReadOnly));
  QCOMPARE(copiedFile.readAll(), QByteArray(256, 'f'));
  const ClipboardLimits fileBudgetTooSmall{0, 4096, 128};
  QVERIFY(!readClipboardMedia(filePayload, fileBudgetTooSmall));

  clipboard.open(0);
  clipboard.empty();
  clipboard.setLocalFilePaths({file.fileName()});
  clipboard.add(PNG, std::string(256, 'i'));
  clipboard.close();
  source.offer(clipboard, kClipboardClipboard, fileBudgetTooSmall);
  offer = ClipboardOffer::read(&clipboard);
  QVERIFY(offer.has(PNG));
  QVERIFY(offer.has(Files));
  const auto imageReply = source.get(offer.token);
  QVERIFY(imageReply);
  const auto imagePayload = writeClipboardMedia(*imageReply, fileBudgetTooSmall);
  QVERIFY(imagePayload);
  const auto pasted = readClipboardMedia(imagePayload, fileBudgetTooSmall);
  QVERIFY(pasted);
  QVERIFY(pasted->paths.empty());
  QVERIFY(!pasted->images.empty());
  QVERIFY(!readClipboardMedia(imagePayload, onlyFiles));

  const auto legacyLimits = ClipboardLimits::fromOptions({kOptionClipboardSharingSize, 3 * 1024});
  QCOMPARE(legacyLimits.pasteWireLimit(), 3u * 1024 * 1024);
  const auto independentLimits = ClipboardLimits::fromOptions(
      {kOptionClipboardFileSize, 128 * 1024, kOptionClipboardSharingSize, 0, kOptionClipboardImageSize, 3 * 1024}
  );
  QCOMPARE(independentLimits.clipboardWireLimit(), 20u);
  QCOMPARE(independentLimits.pasteWireLimit(), 131u * 1024 * 1024);

  constexpr qint64 largeFileSize = 65 * 1024 * 1024;
  QVERIFY(file.open(QIODevice::ReadWrite));
  QVERIFY(file.resize(largeFileSize));
  QVERIFY(file.seek(largeFileSize - 1));
  QCOMPARE(file.write("x", 1), 1);
  file.close();

  const ClipboardMediaSource largeSource{{}, {file.fileName()}};
  const auto defaultFileLimit = ClipboardLimits::fromOptions({kOptionClipboardFileSize, 64 * 1024});
  QVERIFY(!writeClipboardMedia(largeSource, defaultFileLimit));
  const auto largePayload = writeClipboardMedia(largeSource, independentLimits);
  QVERIFY(largePayload);
  QVERIFY(!readClipboardMedia(largePayload, defaultFileLimit));
  const auto largePaste = readClipboardMedia(largePayload, independentLimits);
  QVERIFY(largePaste);
  QCOMPARE(largePaste->paths.size(), 1);
  QFile largeCopy(largePaste->paths.front());
  QVERIFY(largeCopy.open(QIODevice::ReadOnly));
  QCOMPARE(largeCopy.size(), largeFileSize);
  QVERIFY(largeCopy.seek(largeFileSize - 1));
  QCOMPARE(largeCopy.read(1), QByteArray("x"));
}

void ClipboardTests::completesExplicitPasteRequests()
{
  class PasteEventQueue : public MockEventQueue
  {
  public:
    void addEvent(Event &&event) override
    {
      const auto *data = static_cast<const ClipboardPasteEvent *>(event.getDataObject());
      postedRequest = data->request;
      Event::deleteData(event);
    }

    std::shared_ptr<ClipboardPasteRequest> postedRequest;
  } events;

  ClipboardPasteEndpoint endpoint(&events, this);
  int cancelled = 0;
  endpoint.request(1, [&](const auto &data) { cancelled += !data; });
  const auto earlierRequest = events.postedRequest;
  QCOMPARE(earlierRequest->token(), 1u);
  QCOMPARE(cancelled, 0);

  auto contents = std::make_shared<ClipboardMediaContents>();
  int received = 0;
  endpoint.request(2, [&](const auto &data) { received += data == contents; });
  QCOMPARE(cancelled, 1);
  QVERIFY(earlierRequest->expired());
  QCOMPARE(events.postedRequest->token(), 2u);
  QCOMPARE(received, 0);
  events.postedRequest->complete(contents);
  events.postedRequest->complete(contents);
  QCOMPARE(received, 1);

  endpoint.request(3, [&](const auto &data) { cancelled += !data; });
  endpoint.close();
  QCOMPARE(cancelled, 2);
  endpoint.request(4, [&](const auto &data) { cancelled += !data; });
  QCOMPARE(cancelled, 3);
  QCOMPARE(events.postedRequest->token(), 3u);
}

QTEST_MAIN(ClipboardTests)
