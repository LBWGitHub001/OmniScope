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
  pty_action_ = menu_->addAction(QStringLiteral("活跃 PTY：0"));
  pty_action_->setEnabled(false);
  menu_->addSeparator();
  QAction * open = menu_->addAction(QStringLiteral("打开参数调节"));
  menu_->addSeparator();
  QAction * quit = menu_->addAction(QStringLiteral("退出 Stayon"));
  connect(open, &QAction::triggered, this, &App::ShowSettings);
  connect(quit, &QAction::triggered, this, &App::OnQuit);

  const QIcon icon(QStringLiteral(":/stayon/logo.png"));
  QApplication::setWindowIcon(icon);
  window_->setWindowIcon(icon);

  tray_ = new QSystemTrayIcon(icon, this);
  tray_->setContextMenu(menu_);
  connect(tray_, &QSystemTrayIcon::activated, this, &App::OnTrayActivated);
  connect(&core_, &Core::ptyChanged, this, &App::UpdateTooltip);
  UpdateTooltip();

  if (QSystemTrayIcon::isSystemTrayAvailable()) {
    tray_->show();
  } else {
    ShowSettings();
  }
  return true;
}

void App::UpdateTooltip()
{
  const int n = core_.pty()->ActiveCount();
  if (pty_action_) {
    pty_action_->setText(QStringLiteral("活跃 PTY：%1").arg(n));
  }
  if (tray_) {
    tray_->setToolTip(QStringLiteral("Stayon · %1 · PTY %2")
                          .arg(core_.config()->machine())
                          .arg(n));
  }
}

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
      QStringLiteral("退出后本机将停止参数服务并关闭所有远程 PTY 会话。确定？"));
  if (ret != QMessageBox::Yes) return;
  QApplication::quit();
}

}  // namespace stayon
