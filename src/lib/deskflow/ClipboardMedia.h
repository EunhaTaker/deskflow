/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "net/ClipboardMediaTransport.h"

#include <QList>
#include <QString>
#include <memory>
#include <string>

class QTemporaryDir;
struct ClipboardLimits;

struct ClipboardMediaSource
{
  std::string images;
  QList<QString> paths;
};

struct ClipboardMediaContents
{
  std::string images;
  QList<QString> paths;
  std::shared_ptr<const QTemporaryDir> directory;
};

void retainClipboardFiles(std::shared_ptr<const QTemporaryDir> directory);
ClipboardMediaPayload writeClipboardMedia(const ClipboardMediaSource &, const ClipboardLimits &);
std::shared_ptr<const ClipboardMediaContents>
readClipboardMedia(const ClipboardMediaPayload &, const ClipboardLimits &);
