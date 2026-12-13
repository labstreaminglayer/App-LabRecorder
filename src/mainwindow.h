#ifndef MAINWINDOW_H
#define MAINWINDOW_H
#include <QCloseEvent>
#include <QComboBox>
#include <QListWidget>
#include <QMainWindow>
#include <QStringList>
#include <QTimer>
#include <memory> //for std::unique_ptr
#include <optional>

// LSL
#include <lsl_cpp.h>
#include <lslrecorder/path_resolver.hpp>

namespace Ui {
class MainWindow;
}

namespace lslrecorder {
class RecordingSession;
}
class RemoteControlSocket;
class QTcpSocket;

class StreamItem {
	
public:
	StreamItem(const lsl::stream_info &info, bool required)
		: name(info.name()), type(info.type()), id(info.source_id()), host(info.hostname()),
		  sessionId(info.session_id()), checked(required) {}
	
	QString listName() const { return QString::fromStdString(name + " (" + host + ")"); }
	bool matches(const lsl::stream_info &info) const {
		if (!id.empty() || !info.source_id().empty())
			return id == info.source_id() && name == info.name() && type == info.type();
		return name == info.name() && type == info.type() && host == info.hostname() &&
			   sessionId == info.session_id();
	}
	void updateInfo(const lsl::stream_info &info) {
		name = info.name();
		type = info.type();
		id = info.source_id();
		host = info.hostname();
		sessionId = info.session_id();
	}
	std::string name;
	std::string type;
	std::string id;
	std::string host;
	std::string sessionId;
	bool checked;
};

struct MissingStreamItem {
	QString label;
	bool checked;
	// Configured requirements have only a label; discovered streams retain their identity.
	std::optional<StreamItem> lastKnown;
	bool matches(const lsl::stream_info &info) const;
};

class MainWindow : public QMainWindow {
	Q_OBJECT

public:
	explicit MainWindow(QWidget *parent, const char *config_file);
	~MainWindow() noexcept override;

private slots:
	void statusUpdate();
	void closeEvent(QCloseEvent *ev) override;
	void blockSelected(const QString &block);
	std::vector<lsl::stream_info> refreshStreams(void);
	void stopRecording(void);
	void selectAllStreams();
	void selectNoStreams();
	void buildFilename();
	void setFilenameDefaults();
	void buildBidsTemplate();
	void printReplacedFilename();
	void enableRcs(bool bEnable);
	void rcsCheckBoxChanged(bool checked);
	void rcsUpdateFilename(QString s);
	void rcsStartRecording(QTcpSocket *sock);
	void rcsSelectStreams(const QString &query, QTcpSocket *sock);
	void rcsStopRecording();
	void rcsportValueChangedInt(int value);

private:
	friend class StreamSelectionTest;

	enum class StartResult { Started, AlreadyRecording, Failed };
	enum class SelectResult { Selected, NoMatches, InvalidQuery };

	QString replaceFilename(QString fullfile) const;
	lslrecorder::TemplateFields templateFields() const;
	lslrecorder::BidsOptions bidsOptions() const;
	bool checkBidsLabels();
	// function for loading / saving the config file
	QString find_config_file(const char *filename);
	QString counterPlaceholder() const;
	StartResult startRecording();
	SelectResult selectStreams(const QString &query);
	bool hasSelectedStreams() const;
	QStringList selectedMissingStreams() const;
	std::vector<std::string> selectedMissingStreamQueries() const;
	void updateStreamSelectionFromUi();
	void rebuildStreamList();
	void load_config(QString filename);
	void save_config(QString filename);

	void finishRecording();
	void confirmFinishNow();

	std::unique_ptr<lslrecorder::RecordingSession> currentRecording;
	bool finishing = false;          // Stop was requested; the file is still being finalized
	bool finishNowRequested = false; // the user stopped waiting for late data
	std::map<std::string, QString> watchLabels; // watchlist query -> stream label, for warnings
	std::unique_ptr<RemoteControlSocket> rcs;

	int startTime;
	QString recordingPath; // resolved once at start so %datetime etc. cannot drift
	int runDigits = 2;
	std::unique_ptr<QTimer> timer;

	QList<StreamItem> knownStreams;
	QList<MissingStreamItem> missingStreams;
	std::map<std::string, int> syncOptionsByStreamName;

	// QString recFilename;
	QString legacyTemplate;
	std::unique_ptr<Ui::MainWindow> ui; // window pointer

	// @Doug1983 added to suppress pop-ups when remotely starting recording
	// and missing streams or having some unchecked streams
	bool hideWarnings = false;
};

#endif // MAINWINDOW_H
