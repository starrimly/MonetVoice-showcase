#include <QApplication>
#include <QFont>

#include "theme/ThemeManager.h"
#include "ui/MainWindow.h"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("MonetVoice"));
    app.setApplicationVersion(QStringLiteral(MONETVOICE_VERSION));
    app.setOrganizationName(QStringLiteral("MonetVoice"));
    app.setFont(monetvoice::ThemeManager::uiFont(13));

    monetvoice::ThemeManager::instance().applyGlobalStyleSheet();

    monetvoice::MainWindow win;
    win.show();
    return app.exec();
}
