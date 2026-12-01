/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QList>
#include <QString>
#include <string>
#include <string_view>

namespace ClipboardFiles {

inline constexpr qsizetype maxFileCount = 256;
inline constexpr qsizetype maxPayloadSize = 64 * 1024 * 1024;

std::string pack(const QList<QString> &paths, qsizetype byteLimit);
qsizetype count(std::string_view data);
QList<QString> materialize(std::string_view data);

} // namespace ClipboardFiles
