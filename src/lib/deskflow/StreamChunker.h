/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2013 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardTypes.h"

#include <cstddef>
#include <deque>
#include <optional>
#include <string>

class IEventQueue;

namespace deskflow {
class IStream;
}

class StreamChunker
{
public:
  StreamChunker(IEventQueue *events, deskflow::IStream *stream);
  StreamChunker(const StreamChunker &) = delete;
  StreamChunker &operator=(const StreamChunker &) = delete;
  ~StreamChunker();

  void sendClipboard(std::string data, ClipboardID id, uint32_t sequence);

private:
  struct Transfer
  {
    std::string data;
    ClipboardID id;
    uint32_t sequence;
    size_t sent = 0;
  };

  void sendNextChunk();

  static constexpr size_t kChunkSize = 64 * 1024;

  IEventQueue *m_events;
  deskflow::IStream *m_stream;
  void *m_streamTarget;
  std::optional<Transfer> m_current;
  std::deque<Transfer> m_pending;
};
