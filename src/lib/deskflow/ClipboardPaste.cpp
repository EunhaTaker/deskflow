/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/ClipboardPaste.h"

#include "base/IEventQueue.h"
#include "common/ClipboardFiles.h"
#include "common/Settings.h"
#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardMedia.h"

#include <QRandomGenerator>
#include <QtEndian>
#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>

namespace {
using Format = IClipboard::Format;
constexpr size_t clipboardHeaderSize = sizeof(uint32_t);
constexpr size_t formatHeaderSize = 2 * sizeof(uint32_t);
constexpr size_t offerSize = 8;

constexpr uint16_t bit(Format format)
{
  return static_cast<uint16_t>(1u << static_cast<unsigned>(format));
}

std::string encode(ClipboardOffer offer)
{
  std::string data(offerSize, '\0');
  qToBigEndian(offer.token, data.data());
  qToBigEndian(offer.formats, data.data() + 4);
  qToBigEndian(offer.fileCount, data.data() + 6);
  return data;
}

uint32_t randomId()
{
  uint32_t id;
  do {
    id = QRandomGenerator::system()->generate();
  } while (id == 0);
  return id;
}
} // namespace

ClipboardLimits ClipboardLimits::fromOptions(const OptionsList &options)
{
  ClipboardLimits limits;
  std::optional<size_t> imageBytes, fileBytes;
  for (size_t i = 0; i + 1 < options.size(); i += 2) {
    const auto value = static_cast<OptionValue>(options[i + 1]);
    const auto bytes = static_cast<uint64_t>(std::max(0, value)) * 1024;
    constexpr auto maxClipboardBytes = std::numeric_limits<uint32_t>::max() - formatHeaderSize - offerSize;
    const auto boundedBytes = static_cast<size_t>(std::min<uint64_t>(bytes, maxClipboardBytes));
    switch (options[i]) {
    case kOptionClipboardSharingSize:
      limits.textBytes = boundedBytes;
      break;
    case kOptionClipboardImageSize:
      imageBytes = boundedBytes;
      break;
    case kOptionClipboardFileSize:
      fileBytes = boundedBytes;
      break;
    }
  }
  constexpr size_t maxImageBytes = Settings::Server::MaxClipboardImageSizeMiB * 1024 * 1024;
  constexpr size_t maxFileBytes = Settings::Server::MaxClipboardFileSizeMiB * 1024 * 1024;
  limits.imageBytes = std::min(imageBytes.value_or(limits.textBytes), maxImageBytes);
  limits.fileBytes = std::min(fileBytes.value_or(limits.textBytes), maxFileBytes);
  if (!imageBytes && !fileBytes) {
    limits.legacyPasteLimit = limits.textBytes;
  }
  return limits;
}

size_t ClipboardLimits::clipboardWireLimit() const
{
  return std::max(textBytes, clipboardHeaderSize) + formatHeaderSize + offerSize;
}

size_t ClipboardLimits::pasteWireLimit() const
{
  const auto combined = imageBytes + fileBytes;
  return std::min(combined, legacyPasteLimit.value_or(combined));
}

void ClipboardLimits::trimText(Clipboard &clipboard) const
{
  auto size = clipboardHeaderSize;
  for (const auto format : {Format::Text, Format::HTML}) {
    if (const auto bytes = clipboard.formatSize(format)) {
      size += formatHeaderSize + bytes;
    }
  }
  if (size > textBytes) {
    clipboard.take(Format::Text);
    clipboard.take(Format::HTML);
  }
}

bool ClipboardLimits::acceptsPaste(std::string_view data) const
{
  if (data.empty()) {
    return true;
  }
  if (data.size() < clipboardHeaderSize || data.size() > pasteWireLimit()) {
    return false;
  }
  const auto count = qFromBigEndian<uint32_t>(data.data());
  data.remove_prefix(clipboardHeaderSize);
  if (count == 0 || count > static_cast<uint32_t>(Format::Files) - static_cast<uint32_t>(Format::Bitmap) + 1) {
    return false;
  }
  size_t imageSize = 0;
  uint16_t seen = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (data.size() < formatHeaderSize) {
      return false;
    }
    const auto format = qFromBigEndian<uint32_t>(data.data());
    const auto size = qFromBigEndian<uint32_t>(data.data() + sizeof(uint32_t));
    data.remove_prefix(formatHeaderSize);
    if (format < static_cast<uint32_t>(Format::Bitmap) || format > static_cast<uint32_t>(Format::Files) || size == 0 ||
        size > data.size()) {
      return false;
    }
    const auto mask = bit(static_cast<Format>(format));
    if (seen & mask) {
      return false;
    }
    seen |= mask;
    if (format == static_cast<uint32_t>(Format::Files)) {
      if (clipboardHeaderSize + formatHeaderSize + size > fileBytes) {
        return false;
      }
    } else {
      imageSize += formatHeaderSize + size;
    }
    data.remove_prefix(size);
  }
  return data.empty() && (imageSize == 0 || clipboardHeaderSize + imageSize <= imageBytes);
}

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
  if (data.size() != offerSize) {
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

void ClipboardPasteStore::offer(Clipboard &clipboard, ClipboardID id, const ClipboardLimits &limits, bool mediaEnabled)
{
  limits.trimText(clipboard);
  Clipboard content;
  content.open(0);
  for (int f = static_cast<int>(Format::Bitmap); f <= static_cast<int>(Format::SVG); ++f) {
    auto format = static_cast<Format>(f);
    auto bytes = clipboard.take(format);
    if (!bytes.empty() && id == kClipboardClipboard && mediaEnabled) {
      content.add(format, bytes);
    }
  }
  content.close();
  clipboard.take(Format::Files);
  clipboard.take(Format::Offer);
  if (id != kClipboardClipboard) {
    return;
  }

  const bool imagesFit = content.marshallForTransfer(limits.imageBytes).size() <= limits.imageBytes;
  ClipboardOffer offer;
  content.open(0);
  if (!imagesFit) {
    content.empty();
  }
  for (int f = static_cast<int>(Format::Bitmap); f <= static_cast<int>(Format::SVG); ++f) {
    const auto format = static_cast<Format>(f);
    if (content.has(format)) {
      offer.formats |= bit(format);
    }
  }
  content.close();
  auto paths = clipboard.localFilePaths();
  if (mediaEnabled && limits.fileBytes != 0 && !paths.empty() && paths.size() <= ClipboardFiles::maxFileCount) {
    offer.fileCount = static_cast<uint16_t>(paths.size());
    offer.formats |= bit(Format::Files);
  } else {
    paths.clear();
  }
  if (offer.formats == 0) {
    clear();
    return;
  }
  auto images = (offer.formats & ~bit(Format::Files)) != 0 ? content.marshall() : std::string{};
  if (!m_content || m_content->images != images || m_content->paths != paths) {
    m_token = randomId();
    m_content = std::make_shared<ClipboardMediaSource>(ClipboardMediaSource{std::move(images), std::move(paths)});
  }
  offer.token = m_token;
  clipboard.open(clipboard.getTime());
  clipboard.add(Format::Offer, encode(offer));
  clipboard.close();
}

std::shared_ptr<const ClipboardMediaSource> ClipboardPasteStore::get(uint32_t token) const
{
  return token == m_token ? m_content : nullptr;
}

void ClipboardPasteStore::clear()
{
  m_token = 0;
  m_content.reset();
}

ClipboardPasteRequest::ClipboardPasteRequest(uint32_t token, ClipboardPasteCompletion completion)
    : m_token(token), m_id(randomId()), m_completion(std::move(completion))
{
}

uint32_t ClipboardPasteRequest::token() const
{
  return m_token;
}

uint32_t ClipboardPasteRequest::id() const
{
  return m_id;
}

bool ClipboardPasteRequest::expired() const
{
  const std::scoped_lock lock(m_mutex);
  return m_done;
}

void ClipboardPasteRequest::complete(std::shared_ptr<const ClipboardMediaContents> data)
{
  ClipboardPasteCompletion completion;
  {
    const std::scoped_lock lock(m_mutex);
    if (m_done) {
      return;
    }
    m_done = true;
    completion = std::move(m_completion);
    if (!completion) {
      m_data = std::move(data);
    }
  }
  m_ready.notify_one();
  if (completion) {
    completion(std::move(data));
  }
}

std::shared_ptr<const ClipboardMediaContents> ClipboardPasteRequest::wait()
{
  std::unique_lock lock(m_mutex);
  m_ready.wait_for(lock, std::chrono::seconds(120), [this] { return m_done; });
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
  std::shared_ptr<ClipboardPasteRequest> request;
  {
    const std::scoped_lock lock(m_mutex);
    m_events = nullptr;
    request = m_pending.lock();
    m_pending.reset();
  }
  if (request) {
    request->complete({});
  }
}

std::shared_ptr<const ClipboardMediaContents> ClipboardPasteEndpoint::fetch(uint32_t token)
{
  auto request = std::make_shared<ClipboardPasteRequest>(token);
  post(request);
  return request->wait();
}

void ClipboardPasteEndpoint::request(uint32_t token, ClipboardPasteCompletion completion)
{
  post(std::make_shared<ClipboardPasteRequest>(token, std::move(completion)));
}

void ClipboardPasteEndpoint::post(const std::shared_ptr<ClipboardPasteRequest> &request)
{
  std::shared_ptr<ClipboardPasteRequest> previous;
  bool queued = false;
  {
    const std::scoped_lock lock(m_mutex);
    if (m_events) {
      previous = m_pending.lock();
      m_pending = request;
      m_events->addEvent(Event(EventTypes::ClipboardPasteRequested, m_target, new ClipboardPasteEvent(request)));
      queued = true;
    }
  }
  if (previous) {
    previous->complete({});
  }
  if (!queued) {
    request->complete({});
  }
}

bool ClipboardPasteEndpoint::active()
{
  const std::scoped_lock lock(m_mutex);
  return m_events != nullptr;
}
