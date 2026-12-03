/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/MSWindowsClipboardFiles.h"

#include "common/ClipboardFiles.h"

#include <QDir>
#include <ShlObj.h>
#include <cstring>
#include <shellapi.h>

HANDLE MSWindowsClipboardFiles::handleFromPaths(const QList<QString> &paths)
{
  if (paths.isEmpty() || paths.size() > ClipboardFiles::maxFileCount) {
    return nullptr;
  }

  std::wstring names;
  for (const auto &path : paths) {
    if (path.isEmpty() || path.size() > 32767 || path.contains(QChar(u'\0')) || !QDir::isAbsolutePath(path)) {
      return nullptr;
    }
    names += QDir::toNativeSeparators(path).toStdWString();
    names.push_back(L'\0');
  }
  const auto bytes = (names.size() + 1) * sizeof(wchar_t);
  HGLOBAL dropFiles = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + bytes);
  if (dropFiles == nullptr) {
    return nullptr;
  }

  auto *header = static_cast<DROPFILES *>(GlobalLock(dropFiles));
  if (header == nullptr) {
    GlobalFree(dropFiles);
    return nullptr;
  }
  header->pFiles = sizeof(DROPFILES);
  header->fWide = TRUE;
  std::memcpy(header + 1, names.c_str(), bytes);
  GlobalUnlock(dropFiles);
  return dropFiles;
}

QList<QString> MSWindowsClipboardFiles::pathsFromHandle(HANDLE data)
{
  if (data == nullptr) {
    return {};
  }
  const auto drop = static_cast<HDROP>(data);
  const UINT count = DragQueryFileW(drop, 0xffffffffu, nullptr, 0);
  if (count == 0 || count > ClipboardFiles::maxFileCount) {
    return {};
  }

  QList<QString> paths;
  paths.reserve(count);
  for (UINT index = 0; index < count; ++index) {
    const UINT length = DragQueryFileW(drop, index, nullptr, 0);
    if (length == 0 || length > 32767) {
      return {};
    }
    std::wstring path(static_cast<size_t>(length) + 1, L'\0');
    if (DragQueryFileW(drop, index, path.data(), length + 1) != length) {
      return {};
    }
    paths.append(QString::fromWCharArray(path.data(), length));
  }
  return paths;
}
