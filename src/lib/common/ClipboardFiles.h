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

class QDir;
class QIODevice;

namespace ClipboardFiles {

inline constexpr qsizetype maxFileCount = 256;

std::string pack(const QList<QString> &paths, qsizetype byteLimit);
bool packTo(QIODevice &output, const QList<QString> &paths, qsizetype byteLimit);
qsizetype count(std::string_view data);
QList<QString> materialize(std::string_view data);
QList<QString> extract(QIODevice &input, qint64 size, const QDir &directory);

} // namespace ClipboardFiles
