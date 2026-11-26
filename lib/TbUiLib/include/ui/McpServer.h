/*
 Copyright (C) 2026 TrenchBroom contributors

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <QObject>

#include "base/NotifierConnection.h"

class QHttpServer;
class QHttpServerRequest;
class QHttpServerResponse;

namespace tb::ui
{
class AppController;

/**
 * Serves the Model Context Protocol over Streamable HTTP on 127.0.0.1, so that AI
 * assistants can edit the top map window. Only plain JSON responses are used (no SSE).
 *
 * Starts and stops itself according to Preferences::McpServerEnabled.
 */
class McpServer : public QObject
{
  Q_OBJECT
private:
  AppController& m_appController;
  QHttpServer* m_httpServer = nullptr;
  int m_port = 0;
  QString m_status;
  NotifierConnection m_notifierConnection;

public:
  explicit McpServer(AppController& appController, QObject* parent = nullptr);

  /** Human readable state: off, listening, or why it could not start. */
  const QString& status() const;

signals:
  void statusChanged();

private:
  void updateFromPreferences();
  void setStatus(QString status);
  QHttpServerResponse handleRequest(const QHttpServerRequest& request);
};

} // namespace tb::ui
