#include "stayon/app.hpp"
#include "stayon/cli.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QIcon>
#include <QMessageBox>

int main(int argc, char * argv[])
{
  if (argc > 1) {
    QCoreApplication core(argc, argv);
    core.setApplicationName(QStringLiteral("Stayon"));
    core.setApplicationVersion(QStringLiteral(STAYON_VERSION));
    return stayon::RunCli(core.arguments());
  }

  QApplication qapp(argc, argv);
  qapp.setQuitOnLastWindowClosed(false);
  qapp.setApplicationName(QStringLiteral("Stayon"));
  qapp.setApplicationVersion(QStringLiteral(STAYON_VERSION));
  qapp.setOrganizationName(QStringLiteral("Stayon"));
  qapp.setWindowIcon(QIcon(QStringLiteral(":/stayon/logo.png")));

  stayon::App app;
  if (!app.Start()) {
    QMessageBox::critical(nullptr, QStringLiteral("Stayon"),
                          app.error().isEmpty()
                              ? QStringLiteral("启动失败")
                              : app.error());
    return 1;
  }
  return qapp.exec();
}
