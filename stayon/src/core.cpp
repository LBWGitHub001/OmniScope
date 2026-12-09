#include "stayon/core.hpp"

#include "stayon/control_server.hpp"
#include "stayon/presence.hpp"

#include <QTime>
#include <QTimer>

namespace stayon
{

Core::Core(QObject * parent) : QObject(parent)
{
  connect(&recipes_, &Recipes::jobsChanged, this, &Core::jobsChanged);
  connect(&recipes_, &Recipes::logMessage, this,
          [this](const QString & text) { Log(text); });
}

Core::~Core()
{
  recipes_.StopAll();
}

bool Core::Start()
{
  error_.clear();
  if (!config_.Load()) {
    error_ = config_.error();
    return false;
  }
  if (!config_.EnsureTlsFiles()) {
    error_ = config_.error();
    return false;
  }
  recipes_.SetSpecs(config_.recipes());
  idle_.start();
  mode_ = Mode::kSleep;

  presence_ = new Presence(this, this);
  if (!presence_->Start()) {
    error_ = QStringLiteral("无法绑定 hello 口");
    return false;
  }
  control_ = new ControlServer(this, this);
  if (!control_->Start()) {
    error_ = control_->error();
    return false;
  }
  Log(QStringLiteral("核心已启动，休眠；hello :%1 TLS :%2")
          .arg(config_.hello_port())
          .arg(config_.api_port()));
  auto * tick = new QTimer(this);
  tick->setInterval(5000);
  connect(tick, &QTimer::timeout, this, &Core::OnIdleTick);
  tick->start();
  return true;
}

void Core::TouchActivity() { idle_.restart(); }

void Core::Log(const QString & text)
{
  const QString line =
      QTime::currentTime().toString(QStringLiteral("HH:mm:ss")) +
      QStringLiteral("  ") + text;
  emit logLine(line);
}

bool Core::Wake(QString * error)
{
  TouchActivity();
  if (mode_ == Mode::kWake) return true;
  mode_ = Mode::kWake;
  Log(QStringLiteral("进入唤起"));
  emit modeChanged(mode_);
  Q_UNUSED(error);
  return true;
}

bool Core::Sleep()
{
  recipes_.StopAll();
  if (mode_ == Mode::kSleep) return true;
  mode_ = Mode::kSleep;
  Log(QStringLiteral("进入休眠"));
  emit modeChanged(mode_);
  return true;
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
  TouchActivity();
  Log(QStringLiteral("机器名 → ") + trimmed);
  emit configChanged();
  return true;
}

void Core::OnIdleTick()
{
  if (mode_ != Mode::kWake) return;
  const qint64 idle_ms = idle_.elapsed();
  const qint64 limit_ms =
      static_cast<qint64>(config_.session_idle_s()) * 1000;
  if (idle_ms >= limit_ms) {
    Log(QStringLiteral("空闲超时，自动休眠"));
    Sleep();
  }
}

}  // namespace stayon
