#include "stayon/settings_window.hpp"

#include "stayon/core.hpp"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextCursor>
#include <QVBoxLayout>

namespace stayon
{

SettingsWindow::SettingsWindow(Core * core, QWidget * parent)
    : QWidget(parent), core_(core)
{
  setWindowTitle(QStringLiteral("Stayon"));
  setWindowIcon(QIcon(QStringLiteral(":/stayon/logo.png")));
  setMinimumSize(900, 520);
  setStyleSheet(QStringLiteral(
      "QWidget { background: #111318; color: #e8eef8; font-size: 14px; }"
      "QLineEdit { background: #1c212c; border: 1px solid #2c3545; "
      "padding: 6px; border-radius: 4px; }"
      "QPushButton { background: #1e4fd8; color: white; border: none; "
      "padding: 8px 14px; border-radius: 4px; }"
      "QPushButton#sleep { background: #5a3a12; }"
      "QListWidget, QPlainTextEdit { background: #1c212c; "
      "border: 1px solid #2c3545; }"
      "QPlainTextEdit { font-family: monospace; font-size: 12px; }"));

  auto * root = new QHBoxLayout(this);
  auto * left = new QVBoxLayout;
  logo_ = new QLabel;
  logo_->setAlignment(Qt::AlignCenter);
  logo_->setFixedHeight(96);
  left->addWidget(logo_);

  mode_ = new QLabel;
  mode_->setAlignment(Qt::AlignCenter);
  left->addWidget(mode_);

  left->addWidget(new QLabel(QStringLiteral("机器名")));
  machine_ = new QLineEdit;
  left->addWidget(machine_);
  auto * save = new QPushButton(QStringLiteral("保存名称"));
  connect(save, &QPushButton::clicked, this, &SettingsWindow::OnSaveMachine);
  left->addWidget(save);

  auto * row = new QHBoxLayout;
  auto * wake = new QPushButton(QStringLiteral("唤起"));
  auto * sleep = new QPushButton(QStringLiteral("休眠"));
  sleep->setObjectName(QStringLiteral("sleep"));
  connect(wake, &QPushButton::clicked, this, &SettingsWindow::OnWake);
  connect(sleep, &QPushButton::clicked, this, &SettingsWindow::OnSleep);
  row->addWidget(wake);
  row->addWidget(sleep);
  left->addLayout(row);

  left->addWidget(new QLabel(QStringLiteral("控制 token")));
  token_ = new QLineEdit;
  token_->setReadOnly(true);
  left->addWidget(token_);

  left->addWidget(new QLabel(QStringLiteral("配方")));
  recipes_ = new QListWidget;
  left->addWidget(recipes_, 1);
  left->setStretchFactor(recipes_, 1);

  auto * right = new QVBoxLayout;
  right->addWidget(new QLabel(QStringLiteral("日志")));
  log_ = new QPlainTextEdit;
  log_->setReadOnly(true);
  log_->setMaximumBlockCount(500);
  log_->setPlaceholderText(QStringLiteral("运行日志"));
  right->addWidget(log_, 1);

  root->addLayout(left, 2);
  root->addLayout(right, 3);

  connect(core_, &Core::modeChanged, this, &SettingsWindow::Refresh);
  connect(core_, &Core::configChanged, this, &SettingsWindow::Refresh);
  connect(core_, &Core::jobsChanged, this, &SettingsWindow::Refresh);
  connect(core_, &Core::logLine, this, &SettingsWindow::OnLogLine);
  Refresh();
}

void SettingsWindow::closeEvent(QCloseEvent * event)
{
  event->ignore();
  hide();
}

void SettingsWindow::Refresh()
{
  const bool wake = core_->mode() == Mode::kWake;
  const QString icon =
      wake ? QStringLiteral(":/stayon/logo.png")
           : QStringLiteral(":/stayon/logo-sleep.png");
  logo_->setPixmap(QPixmap(icon).scaled(88, 88, Qt::KeepAspectRatio,
                                        Qt::SmoothTransformation));
  mode_->setText(wake ? QStringLiteral("状态：唤起")
                      : QStringLiteral("状态：休眠"));
  if (!machine_->hasFocus()) machine_->setText(core_->config()->machine());
  token_->setText(core_->config()->token());
  recipes_->clear();
  for (const RecipeSpec & spec : core_->recipes()->specs()) {
    const bool run = core_->recipes()->running(spec.id);
    recipes_->addItem(spec.id + (run ? QStringLiteral("  · 运行中")
                                     : QStringLiteral("  · 停止")));
  }
  if (core_->recipes()->specs().isEmpty()) {
    recipes_->addItem(QStringLiteral("（配置文件 recipes 为空）"));
  }
}

void SettingsWindow::OnSaveMachine()
{
  QString err;
  core_->SetMachine(machine_->text(), &err);
}

void SettingsWindow::OnWake() { core_->Wake(); }

void SettingsWindow::OnSleep() { core_->Sleep(); }

void SettingsWindow::OnLogLine(const QString & line)
{
  log_->appendPlainText(line);
  log_->moveCursor(QTextCursor::End);
}

}  // namespace stayon
