#include "mainwindow.h"
#include <QApplication>
#include <QIcon>

int main(int argc, char *argv[]) {

	// determine the startup config file...
	const char *config_file = nullptr;
	for (int k = 1; k < argc; k++)
		if (std::string(argv[k]) == "-c" || std::string(argv[k]) == "--config")
			config_file = argv[k + 1];

	QApplication a(argc, argv);
	// Not the executable's name, which is AppRun in the AppImage: config files are looked up by it.
	QApplication::setApplicationName("LabRecorder");
	QApplication::setWindowIcon(QIcon(":/LabRecorder.png"));
	// Wayland docks find the app's icon through its .desktop file.
	QGuiApplication::setDesktopFileName("LabRecorder");
	MainWindow w(nullptr, config_file);
	w.show();
	return a.exec();
}
