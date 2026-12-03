/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QByteArray>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <cstddef>
#include <functional>
#include <memory>

class ClipboardMediaFile
{
public:
  ClipboardMediaFile();
  bool isValid() const;
  QString path() const;

private:
  QTemporaryDir m_directory;
};

using ClipboardMediaPayload = std::shared_ptr<const ClipboardMediaFile>;
using ClipboardMediaCallback = std::function<void(ClipboardMediaPayload)>;

class ClipboardMediaTransport
{
public:
  static constexpr qsizetype ticketSize = 32;

  ClipboardMediaTransport();
  ~ClipboardMediaTransport();
  ClipboardMediaTransport(const ClipboardMediaTransport &) = delete;
  ClipboardMediaTransport &operator=(const ClipboardMediaTransport &) = delete;

  quint16 listen(const QString &address, const QString &certificatePath);
  // Callbacks run on the transport thread. The control session supplies single-use tickets.
  void expectUpload(QByteArray ticket, size_t limit, ClipboardMediaCallback callback);
  void provideDownload(QByteArray ticket, ClipboardMediaPayload payload, std::function<void()> completion = {});
  void cancel(QByteArray ticket);
  void upload(QString hostname, quint16 port, QByteArray fingerprint, QByteArray ticket, ClipboardMediaPayload payload);
  void download(
      QString hostname, quint16 port, QByteArray fingerprint, QByteArray ticket, size_t limit,
      ClipboardMediaCallback callback
  );

private:
  class Worker;
  QThread m_thread;
  Worker *m_worker;
};
