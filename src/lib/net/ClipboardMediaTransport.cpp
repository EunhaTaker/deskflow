/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "net/ClipboardMediaTransport.h"

#include "base/Log.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostInfo>
#include <QNetworkProxy>
#include <QSet>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QTcpServer>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <optional>
#include <utility>

namespace {

constexpr QByteArrayView protocolMagic("DFM1");
constexpr qint64 chunkSize = 64 * 1024;
constexpr qint64 bufferLimit = chunkSize * 2;
constexpr int handshakeTimeout = 10000;
constexpr int idleTimeout = 15000;
constexpr int transferTimeout = 120000;
constexpr int ticketTimeout = transferTimeout;
constexpr qsizetype maxConnections = 16;
constexpr qsizetype maxPendingTickets = 32;

enum class Direction
{
  Send,
  Receive
};

struct Operation
{
  Direction direction;
  size_t limit = 0;
  ClipboardMediaPayload payload;
  ClipboardMediaCallback callback;
};

template <typename T> QByteArray encoded(T value)
{
  QByteArray result(sizeof(T), Qt::Uninitialized);
  qToBigEndian(value, result.data());
  return result;
}

class MediaConnection final : public QObject
{
public:
  using ClaimTicket = std::function<std::optional<Operation>(const QByteArray &)>;

  explicit MediaConnection(QObject *parent) : QObject(parent)
  {
    m_idleTimer.setSingleShot(true);
    m_deadline.setSingleShot(true);
    m_socket.setProxy(QNetworkProxy::NoProxy);
    m_socket.setReadBufferSize(bufferLimit);
    connect(&m_idleTimer, &QTimer::timeout, this, &MediaConnection::fail);
    connect(&m_deadline, &QTimer::timeout, this, &MediaConnection::fail);
    connect(&m_socket, &QSslSocket::encrypted, this, &MediaConnection::authenticated);
    connect(&m_socket, &QSslSocket::readyRead, this, &MediaConnection::read);
    connect(&m_socket, &QSslSocket::bytesWritten, this, &MediaConnection::socketProgress);
    connect(&m_socket, &QSslSocket::encryptedBytesWritten, this, &MediaConnection::socketProgress);
    connect(&m_socket, &QSslSocket::errorOccurred, this, &MediaConnection::fail);
    connect(&m_socket, &QSslSocket::disconnected, this, [this] {
      fail();
      deleteLater();
    });
  }

  bool accept(qintptr descriptor, const QSslConfiguration &configuration, ClaimTicket claim)
  {
    if (!m_socket.setSocketDescriptor(descriptor)) {
      return false;
    }
    m_claim = std::move(claim);
    m_socket.setSslConfiguration(configuration);
    m_idleTimer.start(handshakeTimeout);
    m_deadline.start(transferTimeout);
    m_socket.startServerEncryption();
    return true;
  }

  void connectToHost(QString host, quint16 port, QByteArray fingerprint, QByteArray ticket, Operation operation)
  {
    m_ticket = std::move(ticket);
    m_fingerprint = std::move(fingerprint);
    m_operation = std::move(operation);
    if (m_ticket.size() != ClipboardMediaTransport::ticketSize || m_fingerprint.size() != 32 || host.isEmpty() ||
        port == 0) {
      fail();
      return;
    }
    m_socket.setProtocol(QSsl::TlsV1_2OrLater);
    // Verify the certificate from the authenticated control connection before sending the ticket.
    m_socket.setPeerVerifyMode(QSslSocket::VerifyNone);
    m_idleTimer.start(handshakeTimeout);
    m_deadline.start(transferTimeout);
    m_socket.connectToHostEncrypted(host, port);
  }

  bool hasTicket(const QByteArray &ticket) const
  {
    return ticket == m_ticket;
  }

  void fail()
  {
    if (m_state != State::Finished) {
      finish({});
    }
    m_socket.abort();
    deleteLater();
  }

private:
  enum class State
  {
    Handshake,
    Ticket,
    Starting,
    Receiving,
    Sending,
    AwaitingAcknowledgment,
    Finished,
  };

  void authenticated()
  {
    if (m_claim) {
      m_state = State::Ticket;
      m_idleTimer.start(handshakeTimeout);
      read();
      return;
    }
    if (m_socket.peerCertificate().digest(QCryptographicHash::Sha256) != m_fingerprint ||
        !write(QByteArray(protocolMagic.data(), protocolMagic.size()) + m_ticket)) {
      fail();
      return;
    }
    startTransfer();
    read();
  }

  void startTransfer()
  {
    m_idleTimer.start(idleTimeout);
    if (m_operation.direction == Direction::Receive) {
      m_state = State::Starting;
      return;
    }

    quint64 size = 0;
    if (m_operation.payload) {
      m_file.setFileName(m_operation.payload->path());
      if (m_file.open(QIODevice::ReadOnly) && m_file.size() > 0) {
        size = static_cast<quint64>(m_file.size());
      }
    }
    m_remaining = size;
    if (write(encoded(size))) {
      m_state = State::Sending;
      scheduleSend();
    }
  }

  bool claimTicket()
  {
    constexpr auto headerSize = protocolMagic.size() + ClipboardMediaTransport::ticketSize;
    if (m_socket.bytesAvailable() < headerSize) {
      return false;
    }
    const auto header = m_socket.read(headerSize);
    if (!header.startsWith(protocolMagic)) {
      fail();
      return false;
    }
    m_ticket = header.sliced(protocolMagic.size());
    auto operation = m_claim(m_ticket);
    if (!operation) {
      fail();
      return false;
    }
    m_operation = std::move(*operation);
    startTransfer();
    return true;
  }

  bool startReceiving()
  {
    if (m_socket.bytesAvailable() < static_cast<qint64>(sizeof(quint64))) {
      return false;
    }
    m_remaining = qFromBigEndian<quint64>(m_socket.read(sizeof(quint64)).constData());
    if (m_remaining == 0 || m_remaining > m_operation.limit) {
      fail();
      return false;
    }
    m_received = std::make_shared<ClipboardMediaFile>();
    m_file.setFileName(m_received->path());
    if (!m_received->isValid() || !m_file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
      fail();
      return false;
    }
    m_state = State::Receiving;
    return true;
  }

  void read()
  {
    if (m_state == State::Ticket && !claimTicket()) {
      return;
    }
    if (m_state == State::Starting && !startReceiving()) {
      return;
    }
    if (m_state == State::Receiving) {
      receiveChunks();
    } else if (m_state == State::AwaitingAcknowledgment && m_socket.bytesAvailable() > 0) {
      if (m_socket.read(1) == QByteArray(1, '\1')) {
        finish({});
        m_socket.disconnectFromHost();
      } else {
        fail();
      }
    }
  }

  void receiveChunks()
  {
    for (;;) {
      if (m_frameRemaining == 0) {
        if (m_socket.bytesAvailable() < static_cast<qint64>(sizeof(quint32))) {
          return;
        }
        m_frameRemaining = qFromBigEndian<quint32>(m_socket.read(sizeof(quint32)).constData());
        if (m_frameRemaining == 0) {
          if (m_remaining != 0 || m_socket.bytesAvailable() != 0 || !m_file.flush()) {
            fail();
            return;
          }
          m_file.close();
          if (write(QByteArray(1, '\1'))) {
            finish(std::move(m_received));
            m_socket.disconnectFromHost();
          }
          return;
        }
        if (m_frameRemaining > chunkSize || m_frameRemaining > m_remaining) {
          fail();
          return;
        }
      }
      if (m_socket.bytesAvailable() == 0) {
        return;
      }
      const auto data = m_socket.read(m_frameRemaining);
      if (data.isEmpty() || m_file.write(data) != data.size()) {
        fail();
        return;
      }
      m_idleTimer.start(idleTimeout);
      m_frameRemaining -= static_cast<quint32>(data.size());
      m_remaining -= static_cast<quint64>(data.size());
    }
  }

  void socketProgress(qint64 bytes)
  {
    if (bytes > 0 && (m_state == State::Sending || m_state == State::AwaitingAcknowledgment)) {
      m_idleTimer.start(idleTimeout);
      scheduleSend();
    }
  }

  void scheduleSend()
  {
    if (m_sendQueued || m_state != State::Sending) {
      return;
    }
    m_sendQueued = true;
    QMetaObject::invokeMethod(
        this,
        [this] {
          m_sendQueued = false;
          sendChunk();
        },
        Qt::QueuedConnection
    );
  }

  void sendChunk()
  {
    if (m_state != State::Sending || m_socket.bytesToWrite() + m_socket.encryptedBytesToWrite() > chunkSize) {
      return;
    }
    if (m_remaining == 0) {
      m_state = State::AwaitingAcknowledgment;
      write(encoded(quint32{0}));
      return;
    }
    const auto size = static_cast<qint64>(std::min<quint64>(chunkSize, m_remaining));
    const auto data = m_file.read(size);
    if (data.size() != size) {
      fail();
      return;
    }
    if (write(encoded(static_cast<quint32>(size)) + data)) {
      m_remaining -= static_cast<quint64>(size);
      scheduleSend();
    }
  }

  bool write(const QByteArray &bytes)
  {
    if (m_socket.write(bytes) != bytes.size()) {
      fail();
      return false;
    }
    return m_state != State::Finished;
  }

  void finish(ClipboardMediaPayload result)
  {
    m_state = State::Finished;
    m_idleTimer.stop();
    m_deadline.stop();
    m_file.close();
    m_received.reset();
    if (auto callback = std::exchange(m_operation.callback, {})) {
      callback(std::move(result));
    }
  }

  QSslSocket m_socket;
  QTimer m_idleTimer;
  QTimer m_deadline;
  QFile m_file;
  QByteArray m_ticket;
  QByteArray m_fingerprint;
  ClaimTicket m_claim;
  Operation m_operation{Direction::Receive};
  ClipboardMediaPayload m_received;
  quint64 m_remaining = 0;
  quint32 m_frameRemaining = 0;
  State m_state = State::Handshake;
  bool m_sendQueued = false;
};

} // namespace

class ClipboardMediaTransport::Worker final : public QTcpServer
{
public:
  quint16 startListening(const QString &address, const QString &certificatePath)
  {
    if (isListening()) {
      return serverPort();
    }
    if (!QSslSocket::supportsSsl()) {
      LOG_WARN("clipboard media TLS backend is unavailable");
      return 0;
    }
    QFile file(certificatePath);
    if (!file.open(QIODevice::ReadOnly)) {
      LOG_WARN("unable to open clipboard media TLS certificate");
      return 0;
    }
    const auto pem = file.readAll();
    const auto certificates = QSslCertificate::fromData(pem, QSsl::Pem);
    QSslKey key(pem, QSsl::Rsa);
    if (key.isNull()) {
      key = QSslKey(pem, QSsl::Ec);
    }
    if (certificates.isEmpty() || key.isNull()) {
      LOG_WARN("unable to load clipboard media TLS identity");
      return 0;
    }
    m_configuration = QSslConfiguration::defaultConfiguration();
    m_configuration.setLocalCertificateChain(certificates);
    m_configuration.setPrivateKey(key);
    m_configuration.setProtocol(QSsl::TlsV1_2OrLater);
    m_configuration.setPeerVerifyMode(QSslSocket::VerifyNone);

    if (address.isEmpty()) {
      listen(QHostAddress::Any, 0);
    } else if (const QHostAddress numeric(address); !numeric.isNull()) {
      listen(numeric, 0);
    } else {
      for (const auto &resolved : QHostInfo::fromName(address).addresses()) {
        if (listen(resolved, 0)) {
          break;
        }
      }
    }
    if (!isListening()) {
      LOG_WARN("unable to listen for clipboard media: %s", qPrintable(errorString()));
    }
    return serverPort();
  }

  void reserve(QByteArray ticket, Operation operation)
  {
    if (!isListening() || ticket.size() != ClipboardMediaTransport::ticketSize ||
        m_pending.size() >= maxPendingTickets || m_pending.contains(ticket)) {
      if (operation.callback) {
        operation.callback({});
      }
      return;
    }
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, ticket] { cancel(ticket); });
    m_pending.insert(std::move(ticket), Pending{std::move(operation), timer});
    timer->start(ticketTimeout);
  }

  void cancel(const QByteArray &ticket)
  {
    if (auto operation = take(ticket); operation && operation->callback) {
      operation->callback({});
    }
    for (auto *connection : std::as_const(m_connections)) {
      if (connection->hasTicket(ticket)) {
        connection->fail();
      }
    }
  }

  void connectToHost(QString hostname, quint16 port, QByteArray fingerprint, QByteArray ticket, Operation operation)
  {
    auto *connection = createConnection();
    if (!connection) {
      if (operation.callback) {
        operation.callback({});
      }
      return;
    }
    connection->connectToHost(
        std::move(hostname), port, std::move(fingerprint), std::move(ticket), std::move(operation)
    );
  }

protected:
  void incomingConnection(qintptr descriptor) override
  {
    auto *connection = createConnection();
    if (!connection) {
      QTcpSocket socket;
      socket.setSocketDescriptor(descriptor);
      socket.abort();
      return;
    }
    if (!connection->accept(descriptor, m_configuration, [this](const auto &ticket) { return take(ticket); })) {
      connection->fail();
    }
  }

private:
  struct Pending
  {
    Operation operation;
    QTimer *timer = nullptr;
  };

  std::optional<Operation> take(const QByteArray &ticket)
  {
    const auto it = m_pending.find(ticket);
    if (it == m_pending.end()) {
      return {};
    }
    it->timer->stop();
    it->timer->deleteLater();
    auto operation = std::move(it->operation);
    m_pending.erase(it);
    return operation;
  }

  MediaConnection *createConnection()
  {
    if (m_connections.size() >= maxConnections) {
      return nullptr;
    }
    auto *connection = new MediaConnection(this);
    m_connections.insert(connection);
    connect(connection, &QObject::destroyed, this, [this, connection] { m_connections.remove(connection); });
    return connection;
  }

  QSslConfiguration m_configuration;
  QHash<QByteArray, Pending> m_pending;
  QSet<MediaConnection *> m_connections;
};

ClipboardMediaFile::ClipboardMediaFile() : m_directory(QDir::temp().filePath(QStringLiteral("deskflow-media-XXXXXX")))
{
}

bool ClipboardMediaFile::isValid() const
{
  return m_directory.isValid();
}

QString ClipboardMediaFile::path() const
{
  return m_directory.filePath(QStringLiteral("payload"));
}

ClipboardMediaTransport::ClipboardMediaTransport() : m_worker(new Worker)
{
  m_worker->moveToThread(&m_thread);
  QObject::connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
  m_thread.setObjectName(QStringLiteral("ClipboardMedia"));
  m_thread.start();
}

ClipboardMediaTransport::~ClipboardMediaTransport()
{
  m_thread.quit();
  m_thread.wait();
}

quint16 ClipboardMediaTransport::listen(const QString &address, const QString &certificatePath)
{
  quint16 port = 0;
  QMetaObject::invokeMethod(
      m_worker, [&] { port = m_worker->startListening(address, certificatePath); }, Qt::BlockingQueuedConnection
  );
  return port;
}

void ClipboardMediaTransport::expectUpload(QByteArray ticket, size_t limit, ClipboardMediaCallback callback)
{
  QMetaObject::invokeMethod(
      m_worker,
      [worker = m_worker, ticket = std::move(ticket), limit, callback = std::move(callback)]() mutable {
        worker->reserve(std::move(ticket), Operation{Direction::Receive, limit, {}, std::move(callback)});
      },
      Qt::QueuedConnection
  );
}

void ClipboardMediaTransport::provideDownload(
    QByteArray ticket, ClipboardMediaPayload payload, std::function<void()> completion
)
{
  ClipboardMediaCallback callback;
  if (completion) {
    callback = [completion = std::move(completion)](ClipboardMediaPayload) { completion(); };
  }
  QMetaObject::invokeMethod(
      m_worker,
      [worker = m_worker, ticket = std::move(ticket), payload = std::move(payload),
       callback = std::move(callback)]() mutable {
        worker->reserve(std::move(ticket), Operation{Direction::Send, 0, std::move(payload), std::move(callback)});
      },
      Qt::QueuedConnection
  );
}

void ClipboardMediaTransport::cancel(QByteArray ticket)
{
  if (ticket.size() != ticketSize) {
    return;
  }
  QMetaObject::invokeMethod(
      m_worker, [worker = m_worker, ticket = std::move(ticket)] { worker->cancel(ticket); }, Qt::QueuedConnection
  );
}

void ClipboardMediaTransport::upload(
    QString hostname, quint16 port, QByteArray fingerprint, QByteArray ticket, ClipboardMediaPayload payload
)
{
  QMetaObject::invokeMethod(
      m_worker,
      [worker = m_worker, hostname = std::move(hostname), port, fingerprint = std::move(fingerprint),
       ticket = std::move(ticket), payload = std::move(payload)]() mutable {
        worker->connectToHost(
            std::move(hostname), port, std::move(fingerprint), std::move(ticket),
            Operation{Direction::Send, 0, std::move(payload), {}}
        );
      },
      Qt::QueuedConnection
  );
}

void ClipboardMediaTransport::download(
    QString hostname, quint16 port, QByteArray fingerprint, QByteArray ticket, size_t limit,
    ClipboardMediaCallback callback
)
{
  QMetaObject::invokeMethod(
      m_worker,
      [worker = m_worker, hostname = std::move(hostname), port, fingerprint = std::move(fingerprint),
       ticket = std::move(ticket), limit, callback = std::move(callback)]() mutable {
        worker->connectToHost(
            std::move(hostname), port, std::move(fingerprint), std::move(ticket),
            Operation{Direction::Receive, limit, {}, std::move(callback)}
        );
      },
      Qt::QueuedConnection
  );
}
