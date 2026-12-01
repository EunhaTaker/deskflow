/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardPaste.h"

#include "base/IEventQueue.h"
#include "common/ClipboardFiles.h"
#include "deskflow/Clipboard.h"

#include <QRandomGenerator>
#include <QtEndian>
#include <chrono>
#include <utility>

namespace {
using Format = IClipboard::Format;

constexpr uint16_t bit(Format format)
{
  return static_cast<uint16_t>(1u << static_cast<unsigned>(format));
}

std::string encode(ClipboardOffer offer)
{
  std::string data(8, '\0');
  qToBigEndian(offer.token, data.data());
  qToBigEndian(offer.formats, data.data() + 4);
  qToBigEndian(offer.fileCount, data.data() + 6);
  return data;
}
} // namespace

bool ClipboardOffer::has(Format format) const
{
  return (formats & bit(format)) != 0;
}

ClipboardOffer ClipboardOffer::read(const IClipboard *clipboard)
{
  if (clipboard == nullptr || !clipboard->open(clipboard->getTime())) {
    return {};
  }
  const auto data = clipboard->get(Format::Offer);
  clipboard->close();
  if (data.size() != 8) {
    return {};
  }
  ClipboardOffer offer{
      qFromBigEndian<uint32_t>(data.data()), qFromBigEndian<uint16_t>(data.data() + 4),
      qFromBigEndian<uint16_t>(data.data() + 6)
  };
  constexpr auto supported = bit(Format::Offer) - bit(Format::Bitmap);
  if (offer.token == 0 || offer.formats == 0 || (offer.formats & ~supported) != 0 ||
      offer.fileCount > ClipboardFiles::maxFileCount || offer.has(Format::Files) != (offer.fileCount != 0)) {
    return {};
  }
  return offer;
}

void ClipboardPasteStore::offer(Clipboard &clipboard, ClipboardID id, size_t limit)
{
  Clipboard content;
  content.open(0);
  for (int f = static_cast<int>(Format::Bitmap); f <= static_cast<int>(Format::Files); ++f) {
    auto format = static_cast<Format>(f);
    auto bytes = clipboard.take(format);
    if (!bytes.empty() && id == kClipboardClipboard) {
      content.add(format, bytes);
    }
  }
  content.close();
  if (id != kClipboardClipboard) {
    return;
  }
  auto data = content.marshallForTransfer(limit);
  if (data.size() > limit) {
    clear();
    return;
  }

  ClipboardOffer offer;
  content.open(0);
  for (int f = static_cast<int>(Format::Bitmap); f <= static_cast<int>(Format::Files); ++f) {
    const auto format = static_cast<Format>(f);
    if (content.has(format)) {
      offer.formats |= bit(format);
    }
  }
  if (offer.has(Format::Files)) {
    offer.fileCount = static_cast<uint16_t>(ClipboardFiles::count(content.get(Format::Files)));
  }
  content.close();
  if (offer.formats == 0 || (offer.has(Format::Files) && offer.fileCount == 0)) {
    clear();
    return;
  }
  if (m_token == 0 || m_content != data) {
    do {
      m_token = QRandomGenerator::global()->generate();
    } while (m_token == 0);
    m_content = std::move(data);
  }
  offer.token = m_token;
  clipboard.open(clipboard.getTime());
  clipboard.add(Format::Offer, encode(offer));
  clipboard.close();
}

std::string ClipboardPasteStore::get(uint32_t token) const
{
  return token == m_token ? m_content : std::string{};
}

void ClipboardPasteStore::clear()
{
  m_token = 0;
  m_content.clear();
}

ClipboardPasteRequest::ClipboardPasteRequest(uint32_t token) : m_token(token)
{
}

uint32_t ClipboardPasteRequest::token() const
{
  return m_token;
}

bool ClipboardPasteRequest::expired() const
{
  const std::scoped_lock lock(m_mutex);
  return m_done;
}

void ClipboardPasteRequest::complete(std::string data)
{
  const std::scoped_lock lock(m_mutex);
  if (!m_done) {
    m_done = true;
    m_data = std::move(data);
    m_ready.notify_one();
  }
}

std::string ClipboardPasteRequest::wait()
{
  std::unique_lock lock(m_mutex);
  m_ready.wait_for(lock, std::chrono::seconds(15), [this] { return m_done; });
  m_done = true;
  return std::move(m_data);
}

ClipboardPasteEvent::ClipboardPasteEvent(std::shared_ptr<ClipboardPasteRequest> request) : request(std::move(request))
{
}

ClipboardPasteEndpoint::ClipboardPasteEndpoint(IEventQueue *events, void *target) : m_events(events), m_target(target)
{
}

void ClipboardPasteEndpoint::close()
{
  const std::scoped_lock lock(m_mutex);
  m_events = nullptr;
  if (auto request = m_pending.lock()) {
    request->complete({});
  }
}

std::string ClipboardPasteEndpoint::fetch(uint32_t token)
{
  auto request = std::make_shared<ClipboardPasteRequest>(token);
  {
    const std::scoped_lock lock(m_mutex);
    if (m_events == nullptr) {
      return {};
    }
    m_pending = request;
    m_events->addEvent(Event(EventTypes::ClipboardPasteRequested, m_target, new ClipboardPasteEvent(request)));
  }
  return request->wait();
}

bool ClipboardPasteEndpoint::active()
{
  const std::scoped_lock lock(m_mutex);
  return m_events != nullptr;
}
