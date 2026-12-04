/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "base/Event.h"
#include "deskflow/ClipboardTypes.h"
#include "deskflow/IClipboard.h"
#include "deskflow/OptionTypes.h"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

class Clipboard;
class IEventQueue;
struct ClipboardMediaSource;
struct ClipboardMediaContents;
using ClipboardPasteCompletion = std::function<void(std::shared_ptr<const ClipboardMediaContents>)>;

struct ClipboardLimits
{
  size_t textBytes = 3 * 1024 * 1024;
  size_t imageBytes = textBytes;
  size_t fileBytes = textBytes;
  std::optional<size_t> legacyPasteLimit;

  static ClipboardLimits fromOptions(const OptionsList &options);
  size_t clipboardWireLimit() const;
  size_t pasteWireLimit() const;
  void trimText(Clipboard &) const;
  bool acceptsPaste(std::string_view data) const;
};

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
  void offer(Clipboard &, ClipboardID, const ClipboardLimits &, bool mediaEnabled = true);
  std::shared_ptr<const ClipboardMediaSource> get(uint32_t token) const;
  void clear();

private:
  uint32_t m_token = 0;
  std::shared_ptr<const ClipboardMediaSource> m_content;
};

class ClipboardPasteRequest
{
public:
  explicit ClipboardPasteRequest(uint32_t token, ClipboardPasteCompletion completion = {});
  uint32_t token() const;
  uint32_t id() const;
  bool expired() const;
  void complete(std::shared_ptr<const ClipboardMediaContents> data);
  std::shared_ptr<const ClipboardMediaContents> wait();

private:
  uint32_t m_token;
  uint32_t m_id;
  mutable std::mutex m_mutex;
  std::condition_variable m_ready;
  bool m_done = false;
  std::shared_ptr<const ClipboardMediaContents> m_data;
  ClipboardPasteCompletion m_completion;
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
  std::shared_ptr<const ClipboardMediaContents> fetch(uint32_t token);
  void request(uint32_t token, ClipboardPasteCompletion completion);

private:
  void post(const std::shared_ptr<ClipboardPasteRequest> &request);
  std::mutex m_mutex;
  IEventQueue *m_events;
  void *m_target;
  std::weak_ptr<ClipboardPasteRequest> m_pending;
};
