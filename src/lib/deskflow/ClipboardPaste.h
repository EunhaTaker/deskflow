/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "base/Event.h"
#include "deskflow/ClipboardTypes.h"
#include "deskflow/IClipboard.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>

class Clipboard;
class IEventQueue;

struct ClipboardOffer
{
  uint32_t token = 0;
  uint16_t formats = 0;
  uint16_t fileCount = 0;

  bool has(IClipboard::Format) const;
  static ClipboardOffer read(const IClipboard *);
};

// The content stays with the machine that owns the current clipboard.
class ClipboardPasteStore
{
public:
  void offer(Clipboard &, ClipboardID, size_t limit);
  std::string get(uint32_t token) const;
  void clear();

private:
  uint32_t m_token = 0;
  std::string m_content;
};

class ClipboardPasteRequest
{
public:
  explicit ClipboardPasteRequest(uint32_t token);
  uint32_t token() const;
  bool expired() const;
  void complete(std::string data);
  std::string wait();

private:
  uint32_t m_token;
  mutable std::mutex m_mutex;
  std::condition_variable m_ready;
  bool m_done = false;
  std::string m_data;
};

struct ClipboardPasteEvent : EventData
{
  explicit ClipboardPasteEvent(std::shared_ptr<ClipboardPasteRequest> request);
  std::shared_ptr<ClipboardPasteRequest> request;
};

// The system clipboard can keep a provider after its core connection closes.
class ClipboardPasteEndpoint
{
public:
  ClipboardPasteEndpoint(IEventQueue *events, void *target);
  void close();
  bool active();
  std::string fetch(uint32_t token);

private:
  std::mutex m_mutex;
  IEventQueue *m_events;
  void *m_target;
  std::weak_ptr<ClipboardPasteRequest> m_pending;
};
