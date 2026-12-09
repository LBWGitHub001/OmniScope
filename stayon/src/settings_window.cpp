#include "stayon/settings_window.hpp"

#include "stayon/core.hpp"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPushButton>
#include <QVBoxLayout>

namespace stayon
{

SettingsWindow::SettingsWindow(Core * core, QWidget * parent)
    : QWidget(parent), core_(core)
{
  setWindowTitle(QStringLiteral("Stayon"));
  setWindowIcon(QIcon(QStringLiteral(":/stayon/logo.png")));
  setMinimumSize(420, 480);
  setStyleSheet(QStringLiteral(
      "QWidget { background: #111318; color: #e8eef8; font-size: 14px; }"
      "QLineEdit { background: #1c212c; border: 1px solid #2c3545; "
      "padding: 6px; border-radius: 4px; }"
      "QPushButton { background: #1e4fd8; color: white; border: none; "
      "padding: 8px 14px; border-radius: 4px; }"
      "QPushButton#sleep { background: #5a3a12; }"
      "QListWidget { background: #1c212c; border: 1px solid #2c3545; }"));

  auto * root = new QVBoxLayout(this);
  logo_ = new QLabel;
  logo_->setAlignment(Qt::AlignCenter);
  logo_->setFixedHeight(96);
  root->addWidget(logo_);

  mode_ = new QLabel;
  mode_->setAlignment(Qt::AlignCenter);
  root->addWidget(mode_);

  root->addWidget(new QLabel(QStringLiteral("机器名")));
  machine_ = new QLineEdit;
  root->addWidget(machine_);
  auto * save = new QPushButton(QStringLiteral("保存名称"));
  connect(save, &QPushButton::clicked, this, &SettingsWindow::OnSaveMachine);
  root->addWidget(save);

  auto * row = new QHBoxLayout;
  auto * wake = new QPushButton(QStringLiteral("唤起"));
  auto * sleep = new QPushButton(QStringLiteral("休眠"));
  sleep->setObjectName(QStringLiteral("sleep"));
  connect(wake, &QPushButton::clicked, this, &SettingsWindow::OnWake);
  connect(sleep, &QPushButton::clicked, this, &SettingsWindow::OnSleep);
  row->addWidget(wake);
  row->addWidget(sleep);
  root->addLayout(row);

  root->addWidget(new QLabel(QStringLiteral("控制 token")));
  token_ = new QLineEdit;
  token_->setReadOnly(true);
  root->addWidget(token_);

  root->addWidget(new QLabel(QStringLiteral("配方")));
  recipes_ = new QListWidget;
  root->addWidget(recipes_, 1);

  connect(core_, &Core::modeChanged, this, &SettingsWindow::Refresh);
  connect(core_, &Core::configChanged, this, &SettingsWindow::Refresh);
  connect(core_, &Core::jobsChanged, this, &SettingsWindow::Refresh);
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

}  // namespace stayon
