#ifndef STAYON_SETTINGS_WINDOW_HPP_
#define STAYON_SETTINGS_WINDOW_HPP_

#include "stayon/config.hpp"

#include <QWidget>

class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;

namespace stayon
{

class Core;

/// 托盘点开的设置窗：左侧配置，右侧运行日志。关窗只隐藏。
class SettingsWindow : public QWidget
{
  Q_OBJECT

public:
  explicit SettingsWindow(Core * core, QWidget * parent = nullptr);

public slots:
  void Refresh();

protected:
  void closeEvent(QCloseEvent * event) override;

private slots:
  void OnSaveMachine();
  void OnWake();
  void OnSleep();
  void OnLogLine(const QString & line);

private:
  Core * core_;
  QLabel * logo_ = nullptr;
  QLabel * mode_ = nullptr;
  QLineEdit * machine_ = nullptr;
  QLineEdit * token_ = nullptr;
  QListWidget * recipes_ = nullptr;
  QPlainTextEdit * log_ = nullptr;
};

}  // namespace stayon

#endif  // STAYON_SETTINGS_WINDOW_HPP_
