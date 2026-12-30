#include "stayon/core.hpp"

#include "stayon/control_server.hpp"
#include "stayon/presence.hpp"
#include "stayon/ws_server.hpp"

#include <QTime>

namespace stayon
{

Core::Core(QObject * parent) : QObject(parent)
{
  connect(&pty_, &PtyManager::sessionsChanged, this, &Core::ptyChanged);
}

Core::~Core() = default;

bool Core::Start()
{
  error_.clear();
  if (!config_.Load()) {
    error_ = config_.error();
    return false;
  }

  presence_ = new Presence(this, this);
  if (!presence_->Start()) {
    error_ = QStringLiteral("无法绑定 hello 口 :%1").arg(config_.hello_port());
    return false;
  }

  ws_ = new WsServer(&pty_, config_.ws_port(), this);
  if (!ws_->Start()) {
    error_ = QStringLiteral("无法绑定 WS 口 :%1: %2")
                 .arg(config_.ws_port())
                 .arg(ws_->error());
    return false;
  }

  control_ = new ControlServer(this, this);
  if (!control_->Start()) {
    error_ = QStringLiteral("无法绑定 REST 口 :%1: %2")
                 .arg(config_.api_port())
                 .arg(control_->error());
    return false;
  }

  Log(QStringLiteral("已启动；hello UDP:%1 · REST :%2 · WS :%3")
          .arg(config_.hello_port())
          .arg(config_.api_port())
          .arg(config_.ws_port()));
  return true;
}

void Core::Log(const QString & text)
{
  const QString line =
      QTime::currentTime().toString(QStringLiteral("HH:mm:ss")) +
      QStringLiteral("  ") + text;
  emit logLine(line);
}

bool Core::SetMachine(const QString & name, QString * error)
{
  const QString trimmed = name.trimmed();
  if (trimmed.isEmpty()) {
    if (error) *error = QStringLiteral("机器名不能为空");
    return false;
  }
  config_.set_machine(trimmed);
  if (!config_.Save()) {
    if (error) *error = config_.error();
    return false;
  }
  Log(QStringLiteral("机器名 → ") + trimmed);
  emit configChanged();
  return true;
}

}  // namespace stayon
