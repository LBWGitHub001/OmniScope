#ifndef STAYON_APP_HPP_
#define STAYON_APP_HPP_

#include "stayon/core.hpp"

#include <QObject>
#include <QSystemTrayIcon>

class QAction;
class QMenu;

namespace stayon
{

class SettingsWindow;

/// 托盘壳：常驻图标、菜单、本地参数调节窗口。核心在 Core 里。
class App : public QObject
{
  Q_OBJECT

public:
  explicit App(QObject * parent = nullptr);

  bool Start();
  QString error() const { return error_; }

private slots:
  void OnTrayActivated(QSystemTrayIcon::ActivationReason reason);
  void OnQuit();
  void UpdateTooltip();

private:
  void ShowSettings();

  Core core_;
  QSystemTrayIcon * tray_ = nullptr;
  QMenu * menu_ = nullptr;
  QAction * pty_action_ = nullptr;
  SettingsWindow * window_ = nullptr;
  QString error_;
};

}  // namespace stayon

#endif  // STAYON_APP_HPP_
