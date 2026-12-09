#include "stayon/app.hpp"

#include <QApplication>
#include <QIcon>
#include <QMessageBox>

int main(int argc, char * argv[])
{
  QApplication qapp(argc, argv);
  qapp.setQuitOnLastWindowClosed(false);
  qapp.setApplicationName(QStringLiteral("stayon-sliver"));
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
