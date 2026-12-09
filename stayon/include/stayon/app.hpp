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

/// 托盘壳：图标两态、菜单、设置窗。核心在 Core 里。
class App : public QObject
{
  Q_OBJECT

public:
  explicit App(QObject * parent = nullptr);

  bool Start();
  QString error() const { return error_; }

private slots:
  void OnModeChanged(stayon::Mode mode);
  void OnTrayActivated(QSystemTrayIcon::ActivationReason reason);
  void OnQuit();

private:
  void ApplyModeIcon(Mode mode);
  void ShowSettings();

  Core core_;
  QSystemTrayIcon * tray_ = nullptr;
  QMenu * menu_ = nullptr;
  QAction * mode_action_ = nullptr;
  SettingsWindow * window_ = nullptr;
  QString error_;
};

}  // namespace stayon

#endif  // STAYON_APP_HPP_
