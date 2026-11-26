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

#include "ui/McpPreferencePane.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QSpinBox>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/AppController.h"
#include "ui/FormWithSectionsLayout.h"
#include "ui/McpServer.h"
#include "ui/ViewConstants.h"

namespace tb::ui
{

McpPreferencePane::McpPreferencePane(AppController& appController, QWidget* parent)
  : PreferencePane{parent}
{
  auto& server = appController.mcpServer();
  m_status = new QLabel{server.status()};
  connect(&server, &McpServer::statusChanged, this, [this, server = &server]() {
    m_status->setText(server->status());
  });

  m_info = new QLabel{};
  m_info->setTextInteractionFlags(Qt::TextSelectableByMouse);

  m_enabled = new QCheckBox{};
  connect(m_enabled, &QCheckBox::checkStateChanged, [](const auto state) {
    PreferenceManager::instance().set(
      Preferences::McpServerEnabled, state == Qt::Checked);
  });

  m_port = new QSpinBox{};
  m_port->setRange(1024, 65535);
  // only commit when editing is done, so the server isn't restarted on every keystroke
  m_port->setKeyboardTracking(false);
  connect(m_port, &QSpinBox::valueChanged, [&](const int port) {
    PreferenceManager::instance().set(Preferences::McpServerPort, port);
    updateInfo(port);
  });

  auto* form = new FormWithSectionsLayout{};
  form->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin);
  form->setVerticalSpacing(LayoutConstants::WideVMargin);
  form->addSection("MCP Server");
  form->addRow("Enable MCP server", m_enabled);
  form->addRow("Port", m_port);
  form->addRow("Status", m_status);
  form->addRow(m_info);

  auto* widget = new QWidget{};
  widget->setLayout(form);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(QMargins{});
  layout->setSpacing(0);
  layout->addSpacing(LayoutConstants::NarrowVMargin);
  layout->addWidget(widget, 1);
  layout->addSpacing(LayoutConstants::MediumVMargin);

  createScrollableContent(layout);
}

void McpPreferencePane::updateInfo(const int port)
{
  m_info->setText(
    tr(R"(Lets AI assistants control TrenchBroom through the Model Context Protocol.
The server only accepts connections from this computer.

Endpoint: http://127.0.0.1:%1/mcp

To connect, run one of these:
Claude Code: claude mcp add --transport http trenchbroom http://127.0.0.1:%1/mcp
Codex: codex mcp add trenchbroom --url http://127.0.0.1:%1/mcp
Gemini CLI: gemini mcp add --transport http trenchbroom http://127.0.0.1:%1/mcp

Or add this to the client's mcp.json (Cursor and others):
{"mcpServers": {"trenchbroom": {"url": "http://127.0.0.1:%1/mcp"}}})")
      .arg(port));
}

bool McpPreferencePane::canResetToDefaults()
{
  return true;
}

void McpPreferencePane::doResetToDefaults()
{
  auto& prefs = PreferenceManager::instance();
  prefs.resetToDefault(Preferences::McpServerEnabled);
  prefs.resetToDefault(Preferences::McpServerPort);
}

void McpPreferencePane::updateControls()
{
  const auto enabledBlocker = QSignalBlocker{m_enabled};
  const auto portBlocker = QSignalBlocker{m_port};

  auto& prefs = PreferenceManager::instance();
  const auto port = prefs.getPendingValue(Preferences::McpServerPort);
  m_enabled->setChecked(prefs.getPendingValue(Preferences::McpServerEnabled));
  m_port->setValue(port);
  updateInfo(port);
}

bool McpPreferencePane::validate()
{
  return true;
}

} // namespace tb::ui
