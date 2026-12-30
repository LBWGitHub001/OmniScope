#ifndef STAYON_SETTINGS_WINDOW_HPP_
#define STAYON_SETTINGS_WINDOW_HPP_

#include <QWidget>

class QLabel;
class QLineEdit;
class QPlainTextEdit;

namespace stayon
{

class Core;

/// 车端本地机器人参数调节窗口：加载、编辑、校验、保存与查看日志。关窗仅隐藏到托盘。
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
  void OnReloadParams();
  void OnValidateParams();
  void OnSaveParams();
  void OnLogLine(const QString & line);

private:
  Core * core_;
  QLineEdit * machine_ = nullptr;
  QLabel * param_path_ = nullptr;
  QLabel * status_ = nullptr;
  QLabel * pty_count_ = nullptr;
  QPlainTextEdit * editor_ = nullptr;
  QPlainTextEdit * log_ = nullptr;
};

}  // namespace stayon

#endif  // STAYON_SETTINGS_WINDOW_HPP_
