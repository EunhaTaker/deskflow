/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_6.h"

#include "base/Log.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/ProtocolUtil.h"
#include "io/IStream.h"
#include "io/StreamFilter.h"
#include "net/SecureSocket.h"
#include "server/Server.h"

#include <cstring>
#include <utility>

//
// ClientProxy1_6
//

ClientProxy1_6::ClientProxy1_6(const std::string &name, deskflow::IStream *stream, Server *server, IEventQueue *events)
    : ClientProxy1_5(name, stream, server, events),
      m_events(events),
      m_clipboardSender(events, getStream())
{
}

void ClientProxy1_6::setClipboard(ClipboardID id, const IClipboard *clipboard)
{
  // ignore if this clipboard is already clean
  if (m_clipboard[id].m_dirty) {
    // this clipboard is now clean
    m_clipboard[id].m_dirty = false;
    Clipboard::copy(&m_clipboard[id].m_clipboard, clipboard);
    if (!supportsClipboardMedia()) {
      m_clipboard[id].m_clipboard.take(IClipboard::Format::Offer);
    }

    std::string data = m_clipboard[id].m_clipboard.marshall();

    LOG_DEBUG("sending clipboard %d to \"%s\"", id, getName().c_str());

    m_clipboardSender.sendClipboard(std::move(data), id, 0);
  }
}

bool ClientProxy1_6::parseMessage(const uint8_t *code)
{
  if (!m_clipboardMediaEnabled || memcmp(code, kMsgMediaPasteRequest, 4) != 0) {
    return ClientProxy1_5::parseMessage(code);
  }
  uint32_t token, request;
  if (!ProtocolUtil::readf(getStream(), kMsgMediaPasteRequest + 4, &token, &request)) {
    return false;
  }
  m_server->requestClipboardPaste(this, token, request);
  return true;
}

void ClientProxy1_6::enableClipboardMedia()
{
  const auto *filter = dynamic_cast<StreamFilter *>(getStream());
  m_clipboardMediaEnabled = filter && dynamic_cast<SecureSocket *>(filter->getStream());
}

bool ClientProxy1_6::supportsClipboardMedia() const
{
  return m_clipboardMediaEnabled;
}

void ClientProxy1_6::requestClipboardUpload(uint32_t token, uint16_t port, const std::string &ticket)
{
  ProtocolUtil::writef(getStream(), kMsgMediaUpload, token, port, &ticket);
}

void ClientProxy1_6::sendClipboardDownload(uint32_t token, uint32_t request, uint16_t port, const std::string &ticket)
{
  ProtocolUtil::writef(getStream(), kMsgMediaDownload, token, request, port, &ticket);
}

bool ClientProxy1_6::recvClipboard()
{
  // parse message
  ClipboardID id;
  uint32_t seq;

  const auto &limits = m_server->clipboardLimits();
  auto r = ClipboardChunk::assemble(
      getStream(), m_clipboardDataCached, id, seq, m_clipboardChunkState, limits.clipboardWireLimit(),
      0
  );

  if (r == TransferState::Started) {
    size_t size = ClipboardChunk::getExpectedSize(m_clipboardChunkState);
    LOG_DEBUG("receiving clipboard %d size=%zu", id, size);
  } else if (r == TransferState::Finished) {
    if (id >= kClipboardEnd) {
      return false;
    }
    LOG(
        (CLOG_DEBUG "received client \"%s\" clipboard %d seqnum=%d, size=%zu", getName().c_str(), id, seq,
         m_clipboardDataCached.size())
    );
    // save clipboard
    m_clipboard[id].m_clipboard.unmarshall(m_clipboardDataCached, 0);
    m_clipboard[id].m_sequenceNumber = seq;
    m_clipboardDataCached.clear();
    m_clipboardDataCached.shrink_to_fit();

    // notify
    auto *info = new ClipboardInfo;
    info->m_id = id;
    info->m_sequenceNumber = seq;
    m_events->addEvent(Event(EventTypes::ClipboardChanged, getEventTarget(), info));
  } else if (r == TransferState::Error) {
    return false;
  }

  return true;
}
