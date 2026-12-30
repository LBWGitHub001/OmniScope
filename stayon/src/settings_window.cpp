#include "stayon/settings_window.hpp"

#include "stayon/control_server.hpp"
#include "stayon/core.hpp"
#include "stayon/pty_manager.hpp"

#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryFile>
#include <QTextCursor>
#include <QVBoxLayout>

namespace stayon
{

SettingsWindow::SettingsWindow(Core * core, QWidget * parent)
    : QWidget(parent), core_(core)
{
  setWindowTitle(QStringLiteral("Stayon — 机器人参数调节"));
  setWindowIcon(QIcon(QStringLiteral(":/stayon/logo.png")));
  setMinimumSize(960, 620);
  setStyleSheet(QStringLiteral(
      "QWidget { background: #111318; color: #e8eef8; font-size: 13px; }"
      "QLineEdit { background: #1c212c; border: 1px solid #2c3545; "
      "padding: 5px 8px; border-radius: 4px; }"
      "QPushButton { background: #1e4fd8; color: white; border: none; "
      "padding: 6px 12px; border-radius: 4px; }"
      "QPushButton#secondary { background: #2c3545; }"
      "QPlainTextEdit { background: #161b24; border: 1px solid #2c3545; "
      "font-family: monospace; font-size: 12px; border-radius: 4px; }"));

  auto * root = new QVBoxLayout(this);

  auto * top = new QHBoxLayout;
  top->addWidget(new QLabel(QStringLiteral("机器名:")));
  machine_ = new QLineEdit;
  machine_->setMaximumWidth(200);
  top->addWidget(machine_);
  auto * save_name = new QPushButton(QStringLiteral("保存名称"));
  save_name->setObjectName(QStringLiteral("secondary"));
  connect(save_name, &QPushButton::clicked, this, &SettingsWindow::OnSaveMachine);
  top->addWidget(save_name);
  top->addStretch(1);
  pty_count_ = new QLabel(QStringLiteral("活跃远程 PTY: 0"));
  top->addWidget(pty_count_);
  root->addLayout(top);

  auto * bar = new QHBoxLayout;
  param_path_ = new QLabel(QStringLiteral("参数文件: (未绑定)"));
  bar->addWidget(param_path_, 1);
  auto * reload = new QPushButton(QStringLiteral("重新加载"));
  reload->setObjectName(QStringLiteral("secondary"));
  auto * validate = new QPushButton(QStringLiteral("校验"));
  validate->setObjectName(QStringLiteral("secondary"));
  auto * save = new QPushButton(QStringLiteral("校验并保存"));
  connect(reload, &QPushButton::clicked, this, &SettingsWindow::OnReloadParams);
  connect(validate, &QPushButton::clicked, this, &SettingsWindow::OnValidateParams);
  connect(save, &QPushButton::clicked, this, &SettingsWindow::OnSaveParams);
  bar->addWidget(reload);
  bar->addWidget(validate);
  bar->addWidget(save);
  root->addLayout(bar);

  editor_ = new QPlainTextEdit;
  editor_->setPlaceholderText(QStringLiteral("此处显示当前机器人参数 YAML 内容..."));
  root->addWidget(editor_, 4);

  status_ = new QLabel(QStringLiteral("就绪"));
  root->addWidget(status_);

  log_ = new QPlainTextEdit;
  log_->setReadOnly(true);
  log_->setMaximumBlockCount(400);
  log_->setMaximumHeight(130);
  log_->setPlaceholderText(QStringLiteral("运行日志"));
  root->addWidget(log_, 1);

  connect(core_, &Core::configChanged, this, &SettingsWindow::Refresh);
  connect(core_, &Core::ptyChanged, this, &SettingsWindow::Refresh);
  connect(core_, &Core::logLine, this, &SettingsWindow::OnLogLine);
  Refresh();
  OnReloadParams();
}

void SettingsWindow::closeEvent(QCloseEvent * event)
{
  event->ignore();
  hide();
}

void SettingsWindow::Refresh()
{
  if (!machine_->hasFocus()) machine_->setText(core_->config()->machine());
  pty_count_->setText(
      QStringLiteral("活跃远程 PTY: %1").arg(core_->pty()->ActiveCount()));
}

void SettingsWindow::OnSaveMachine()
{
  QString err;
  if (core_->SetMachine(machine_->text(), &err)) {
    status_->setText(QStringLiteral("机器名已保存"));
  } else {
    status_->setText(QStringLiteral("保存机器名失败: ") + err);
  }
}

void SettingsWindow::OnReloadParams()
{
  QString target, templ, checker, backup_dir, err;
  if (!ControlServer::LoadParamBinding(core_->config()->param_binding(),
                                       &target, &templ, &checker, &backup_dir, &err) ||
      !QFile::exists(target)) {
    param_path_->setText(QStringLiteral("参数文件: (未配置或不存在)"));
    editor_->setPlainText(QString());
    status_->setText(err.isEmpty() ? QStringLiteral("未检测到参数文件") : err);
    return;
  }
  QFile f(target);
  if (!f.open(QIODevice::ReadOnly)) {
    status_->setText(QStringLiteral("读取失败: ") + f.errorString());
    return;
  }
  param_path_->setText(QStringLiteral("参数文件: ") + target);
  editor_->setPlainText(QString::fromUtf8(f.readAll()));
  status_->setText(QStringLiteral("已加载"));
}

void SettingsWindow::OnValidateParams()
{
  QString target, templ, checker, backup_dir, err;
  if (!ControlServer::LoadParamBinding(core_->config()->param_binding(),
                                       &target, &templ, &checker, &backup_dir, &err)) {
    status_->setText(err);
    return;
  }
  QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/stayon_ui_XXXXXX.yaml"));
  if (!tmp.open()) {
    status_->setText(QStringLiteral("无法创建临时文件"));
    return;
  }
  tmp.write(editor_->toPlainText().toUtf8());
  tmp.flush();
  int code = 0;
  const QByteArray out = ControlServer::RunParamChecker(
      checker,
      {QStringLiteral("--check"), QStringLiteral("--json"),
       QStringLiteral("--target"), tmp.fileName(),
       QStringLiteral("--template"), templ},
      &code);
  if (code == 200) {
    status_->setText(QStringLiteral("校验通过"));
  } else {
    status_->setText(QStringLiteral("校验失败: ") + QString::fromUtf8(out).left(240));
  }
}

void SettingsWindow::OnSaveParams()
{
  QString target, templ, checker, backup_dir, err;
  if (!ControlServer::LoadParamBinding(core_->config()->param_binding(),
                                       &target, &templ, &checker, &backup_dir, &err)) {
    status_->setText(err);
    return;
  }
  int lock_fd = -1;
  if (!ControlServer::AcquireLock(target, &lock_fd, &err)) {
    status_->setText(err);
    return;
  }
  const QString tmp_path = target + QStringLiteral(".stayon_ui_tmp");
  QFile tmp(tmp_path);
  if (!tmp.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    ControlServer::ReleaseLock(lock_fd);
    status_->setText(QStringLiteral("无法写入临时文件"));
    return;
  }
  tmp.write(editor_->toPlainText().toUtf8());
  tmp.close();

  int code = 0;
  const QByteArray out = ControlServer::RunParamChecker(
      checker,
      {QStringLiteral("--check"), QStringLiteral("--json"),
       QStringLiteral("--target"), tmp_path,
       QStringLiteral("--template"), templ},
      &code);
  if (code != 200) {
    QFile::remove(tmp_path);
    ControlServer::ReleaseLock(lock_fd);
    status_->setText(QStringLiteral("校验未通过，未保存: ") + QString::fromUtf8(out).left(240));
    return;
  }
  if (QFile::exists(target) && !backup_dir.isEmpty()) {
    QDir().mkpath(backup_dir);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    QFile::copy(target, backup_dir + QStringLiteral("/robot.") + stamp + QStringLiteral(".yaml"));
  }
  QFile::remove(target);
  if (!QFile::rename(tmp_path, target)) {
    QFile::remove(tmp_path);
    ControlServer::ReleaseLock(lock_fd);
    status_->setText(QStringLiteral("原子替换失败"));
    return;
  }
  ControlServer::ReleaseLock(lock_fd);
  status_->setText(QStringLiteral("已校验并保存: ") + target);
  core_->Log(QStringLiteral("本地窗口已保存参数: ") + target);
}

void SettingsWindow::OnLogLine(const QString & line)
{
  log_->appendPlainText(line);
  log_->moveCursor(QTextCursor::End);
}

}  // namespace stayon
