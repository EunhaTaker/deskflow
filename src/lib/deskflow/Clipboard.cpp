/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/Clipboard.h"
#include "base/Log.h"

#include <utility>

//
// Clipboard
//

Clipboard::Clipboard()
{
  open(0);
  empty();
  close();
}

bool Clipboard::empty()
{
  std::scoped_lock lock{m_mutex};
  if (!m_open) {
    LOG_WARN("cannot empty clipboard, not open");
    return false;
  }

  // clear all data
  for (int32_t index = 0; index < static_cast<int>(Format::TotalFormats); ++index) {
    m_data[index] = "";
    m_added[index] = false;
  }
  m_localFilePaths.clear();

  // save time
  m_timeOwned = m_time;

  // we're the owner now
  m_owner = true;

  return true;
}

void Clipboard::add(Format format, const std::string &data)
{
  std::scoped_lock lock{m_mutex};
  if (!m_open) {
    LOG_WARN("cannot add to clipboard, not open");
    return;
  }

  if (!m_owner) {
    LOG_WARN("cannot add to clipboard, no owner");
    return;
  }

  const auto formatID = static_cast<int>(format);
  m_data[formatID] = data;
  m_added[formatID] = true;
}

bool Clipboard::open(Time time) const
{
  std::scoped_lock lock{m_mutex};
  if (m_open) {
    LOG_DEBUG("skipping clipboard open, already open");
    return true;
  }

  m_open = true;
  m_time = time;

  return true;
}

void Clipboard::close() const
{
  std::scoped_lock lock{m_mutex};
  if (!m_open) {
    LOG_WARN("clipboard is not open");
  }
  m_open = false;
}

Clipboard::Time Clipboard::getTime() const
{
  return m_timeOwned;
}

bool Clipboard::has(Format format) const
{
  std::scoped_lock lock{m_mutex};
  if (!m_open) {
    LOG_WARN("cannot check for clipboard format, not open");
    return false;
  }
  return m_added[static_cast<int>(format)];
}

std::string Clipboard::get(Format format) const
{
  std::scoped_lock lock{m_mutex};
  if (!m_open) {
    LOG_WARN("cannot get clipboard format, not open");
    return "";
  }
  return m_data[static_cast<int>(format)];
}

QList<QString> Clipboard::localFilePaths() const
{
  const std::scoped_lock lock(m_mutex);
  return m_localFilePaths;
}

void Clipboard::setLocalFilePaths(QList<QString> paths)
{
  const std::scoped_lock lock(m_mutex);
  m_localFilePaths = std::move(paths);
}

void Clipboard::unmarshall(const std::string &data, Time time)
{
  IClipboard::unmarshall(this, data, time);
}

std::string Clipboard::marshall() const
{
  return IClipboard::marshall(this);
}

std::string Clipboard::take(Format format)
{
  std::scoped_lock lock{m_mutex};
  const auto index = static_cast<int>(format);
  m_added[index] = false;
  return std::exchange(m_data[index], {});
}

size_t Clipboard::formatSize(Format format) const
{
  const std::scoped_lock lock(m_mutex);
  return m_data[static_cast<int>(format)].size();
}

std::string Clipboard::marshallForTransfer(size_t byteLimit)
{
  {
    std::scoped_lock lock{m_mutex};
    const auto bitmap = static_cast<int>(Format::Bitmap);
    bool hasEncodedImage = false;
    size_t sizeWithoutBitmap = 4;
    for (int format = 0; format < static_cast<int>(Format::TotalFormats); ++format) {
      if (!m_added[format] || format == bitmap) {
        continue;
      }
      sizeWithoutBitmap += 8 + m_data[format].size();
      hasEncodedImage |= format >= static_cast<int>(Format::PNG) && format <= static_cast<int>(Format::SVG) &&
                         !m_data[format].empty();
    }
    // Preserve the bitmap for older peers when both representations fit.
    if (m_added[bitmap] && hasEncodedImage && sizeWithoutBitmap <= byteLimit &&
        8 + m_data[bitmap].size() > byteLimit - sizeWithoutBitmap) {
      m_added[bitmap] = false;
      m_data[bitmap].clear();
    }
  }
  return marshall();
}
