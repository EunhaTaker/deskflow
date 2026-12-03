/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QList>
#include <QString>
#include <windows.h>

class MSWindowsClipboardFiles final
{
public:
  static QList<QString> pathsFromHandle(HANDLE data);
  static HANDLE handleFromPaths(const QList<QString> &paths);
};
