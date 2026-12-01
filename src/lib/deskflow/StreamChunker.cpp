/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2013 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/StreamChunker.h"

#include "base/IEventQueue.h"
#include "base/Log.h"
#include "deskflow/ClipboardChunk.h"
#include "io/IStream.h"

#include <algorithm>
#include <memory>
#include <utility>

StreamChunker::StreamChunker(IEventQueue *events, deskflow::IStream *stream)
    : m_events(events),
      m_stream(stream),
      m_streamTarget(stream->getEventTarget())
{
  m_events->addHandler(EventTypes::StreamOutputFlushed, m_streamTarget, [this](const auto &) { sendNextChunk(); });
}

StreamChunker::~StreamChunker()
{
  m_events->removeHandler(EventTypes::StreamOutputFlushed, m_streamTarget);
}

void StreamChunker::sendClipboard(std::string data, ClipboardID id, uint32_t sequence)
{
  // The receiver assembles one transfer at a time. Keep its current transfer intact.
  if (const auto pending = std::ranges::find(m_pending, id, &Transfer::id); pending != m_pending.end()) {
    *pending = Transfer{std::move(data), id, sequence};
  } else {
    m_pending.push_back(Transfer{std::move(data), id, sequence});
  }

  if (!m_current) {
    sendNextChunk();
  }
}

void StreamChunker::sendNextChunk()
{
  if ((!m_current && m_pending.empty()) || m_stream->hasPendingOutput()) {
    return;
  }

  if (!m_current) {
    m_current.emplace(std::move(m_pending.front()));
    m_pending.pop_front();

    const std::unique_ptr<ClipboardChunk> start(
        ClipboardChunk::start(m_current->id, m_current->sequence, std::to_string(m_current->data.size()))
    );
    ClipboardChunk::send(m_stream, *start);
  }

  auto &transfer = *m_current;
  if (transfer.sent < transfer.data.size()) {
    const auto size = std::min(kChunkSize, transfer.data.size() - transfer.sent);
    const std::unique_ptr<ClipboardChunk> chunk(
        ClipboardChunk::data(transfer.id, transfer.sequence, transfer.data.substr(transfer.sent, size))
    );
    ClipboardChunk::send(m_stream, *chunk);
    transfer.sent += size;
    return;
  }

  const std::unique_ptr<ClipboardChunk> end(ClipboardChunk::end(transfer.id, transfer.sequence));
  ClipboardChunk::send(m_stream, *end);
  LOG_DEBUG("sent clipboard %d, size: %zu", transfer.id, transfer.data.size());
  m_current.reset();
}
