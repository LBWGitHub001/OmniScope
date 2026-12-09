#include "stayon/app.hpp"

#include "stayon/settings_window.hpp"

#include <QAction>
#include <QApplication>
#include <QMenu>
#include <QMessageBox>

namespace stayon
{

App::App(QObject * parent) : QObject(parent) {}

bool App::Start()
{
  error_.clear();
  if (!core_.Start()) {
    error_ = core_.error();
    return false;
  }
  window_ = new SettingsWindow(&core_);
  menu_ = new QMenu;
  mode_action_ = menu_->addAction(QStringLiteral("状态：休眠"));
  mode_action_->setEnabled(false);
  menu_->addSeparator();
  QAction * open = menu_->addAction(QStringLiteral("打开设置"));
  QAction * wake = menu_->addAction(QStringLiteral("唤起"));
  QAction * sleep = menu_->addAction(QStringLiteral("休眠"));
  menu_->addSeparator();
  QAction * quit = menu_->addAction(QStringLiteral("退出 Stayon"));
  connect(open, &QAction::triggered, this, &App::ShowSettings);
  connect(wake, &QAction::triggered, &core_, [this]() { core_.Wake(); });
  connect(sleep, &QAction::triggered, &core_, &Core::Sleep);
  connect(quit, &QAction::triggered, this, &App::OnQuit);

  tray_ = new QSystemTrayIcon(this);
  tray_->setContextMenu(menu_);
  tray_->setToolTip(QStringLiteral("Stayon"));
  connect(tray_, &QSystemTrayIcon::activated, this, &App::OnTrayActivated);
  connect(&core_, &Core::modeChanged, this, &App::OnModeChanged);
  ApplyModeIcon(core_.mode());
  if (QSystemTrayIcon::isSystemTrayAvailable()) {
    tray_->show();
  } else {
    // GNOME 等环境可能没有托盘；退化为常驻设置窗，关窗仍只隐藏。
    ShowSettings();
  }
  return true;
}

void App::ApplyModeIcon(Mode mode)
{
  const bool wake = mode == Mode::kWake;
  const QString path = wake ? QStringLiteral(":/stayon/logo.png")
                            : QStringLiteral(":/stayon/logo-sleep.png");
  const QIcon icon(path);
  tray_->setIcon(icon);
  if (window_) window_->setWindowIcon(icon);
  QApplication::setWindowIcon(icon);
  if (mode_action_) {
    mode_action_->setText(wake ? QStringLiteral("状态：唤起")
                               : QStringLiteral("状态：休眠"));
  }
  tray_->setToolTip(wake ? QStringLiteral("Stayon · 唤起")
                         : QStringLiteral("Stayon · 休眠"));
}

void App::OnModeChanged(Mode mode) { ApplyModeIcon(mode); }

void App::OnTrayActivated(QSystemTrayIcon::ActivationReason reason)
{
  if (reason == QSystemTrayIcon::Trigger ||
      reason == QSystemTrayIcon::DoubleClick) {
    ShowSettings();
  }
}

void App::ShowSettings()
{
  window_->Refresh();
  window_->show();
  window_->raise();
  window_->activateWindow();
}

void App::OnQuit()
{
  const auto ret = QMessageBox::question(
      window_, QStringLiteral("退出 Stayon"),
      QStringLiteral("退出后这台机器将从发现里消失。确定？"));
  if (ret != QMessageBox::Yes) return;
  core_.Sleep();
  QApplication::quit();
}

}  // namespace stayon
