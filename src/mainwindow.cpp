#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <QDateTime>
#include <QDebug>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QStandardPaths>
#include <QStyleFactory>
#if QT_VERSION_MAJOR < 6
#include <QRegExp>
#else
#include <QRegularExpression>
using QRegExp = QRegularExpression;
#endif

#include <optional>
#include <cstdlib>
#include <string>
#include <vector>

// recording class
#include <lslrecorder/recording_session.hpp>
#include "tcpinterface.h"
#include <lslrecorder/config.hpp>
#include <lslrecorder/xdf_writer.hpp>

const QStringList bids_modalities_default = QStringList({"eeg", "ieeg", "meg", "beh", "motion", "nirs"});

static std::string str(const QString &s) { return s.toStdString(); }
static QString qs(const std::string &s) { return QString::fromStdString(s); }
static QStringList qsList(const std::vector<std::string> &v) {
	QStringList out;
	for (const auto &s : v) out << qs(s);
	return out;
}
static std::vector<std::string> strList(const QStringList &l) {
	std::vector<std::string> out;
	for (const auto &s : l) out.push_back(str(s));
	return out;
}

MainWindow::MainWindow(QWidget *parent, const char *config_file)
	: QMainWindow(parent), ui(new Ui::MainWindow) {
	ui->setupUi(this);
#ifdef Q_OS_MACOS
	// The macOS style draws an item-view checkbox only on the first row (seen with Qt 6.11.2).
	if (auto *style = QStyleFactory::create("Fusion")) {
		style->setParent(ui->streamList);
		ui->streamList->setStyle(style);
	}
#endif
	connect(ui->actionLoad_Configuration, &QAction::triggered, this, [this]() {
		load_config(QFileDialog::getOpenFileName(
			this, "Load Configuration File", "", "Configuration Files (*.cfg)"));
	});
	connect(ui->actionSave_Configuration, &QAction::triggered, this, [this]() {
		save_config(QFileDialog::getSaveFileName(
			this, "Save Configuration File", "", "Configuration Files (*.cfg)"));
	});
	connect(ui->actionQuit, &QAction::triggered, this, &MainWindow::close);

	// Signals for stream finding/selecting/starting/stopping
	connect(ui->refreshButton, &QPushButton::clicked, this, &MainWindow::refreshStreams);
	connect(ui->selectAllButton, &QPushButton::clicked, this, &MainWindow::selectAllStreams);
	connect(ui->selectNoneButton, &QPushButton::clicked, this, &MainWindow::selectNoStreams);
	connect(ui->startButton, &QPushButton::clicked, this, [this]() { startRecording(); });
	connect(ui->stopButton, &QPushButton::clicked, this, &MainWindow::stopRecording);
	connect(ui->actionAbout, &QAction::triggered, this, [this]() {
		QString infostr = QStringLiteral("LSL library version: ") +
						  QString::number(lsl::library_version()) +
						  "\nLSL library info:" + lsl::library_info();
		QMessageBox::about(this, "About this app", infostr);
	});

    // Signals for Remote Control Socket
	connect(ui->rcsCheckBox, &QCheckBox::toggled, this, &MainWindow::rcsCheckBoxChanged);
	connect(ui->rcsport, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::rcsportValueChangedInt);

	// Wheenver lineEdit_template is changed, print the final result.
	connect(
		ui->lineEdit_template, &QLineEdit::textChanged, this, &MainWindow::printReplacedFilename);
	auto spinchanged = static_cast<void (QSpinBox::*)(int)>(&QSpinBox::valueChanged);
	connect(ui->spin_counter, spinchanged, this, [this]() {
		if (ui->check_bids->isChecked()) buildBidsTemplate(); // run "none" (0) drops the run entity
		printReplacedFilename();
	});

	// Signals for builder-related edits -> buildFilename
	connect(ui->rootBrowseButton, &QPushButton::clicked, this, [this]() {
		this->ui->rootEdit->setText(QDir::toNativeSeparators(
			QFileDialog::getExistingDirectory(this, "Study root folder...")));
		this->buildFilename();
	});
	connect(ui->rootEdit, &QLineEdit::editingFinished, this, &MainWindow::buildFilename);
	connect(
		ui->lineEdit_participant, &QLineEdit::editingFinished, this, &MainWindow::buildFilename);
	connect(ui->lineEdit_session, &QLineEdit::editingFinished, this, &MainWindow::buildFilename);
	connect(ui->lineEdit_acq, &QLineEdit::editingFinished, this, &MainWindow::buildFilename);
	connect(ui->input_blocktask, &QComboBox::currentTextChanged, this, &MainWindow::buildFilename);
	connect(ui->input_modality, &QComboBox::currentTextChanged, this, &MainWindow::buildFilename);
	connect(ui->lineEdit_suffix, &QLineEdit::editingFinished, this, &MainWindow::buildFilename);
	connect(ui->check_sourcedata, &QCheckBox::toggled, this, &MainWindow::buildFilename);
	connect(ui->check_bids, &QCheckBox::toggled, this, [this](bool checked) {
		auto &box = *ui->lineEdit_template;
		box.setReadOnly(checked);
		// BIDS runs are optional: 0 ("none") leaves the run entity out.
		ui->spin_counter->setMinimum(checked ? 0 : 1);
		ui->spin_counter->setSpecialValueText(checked ? "none" : "");
		if (checked) {
			legacyTemplate = box.text();
			buildBidsTemplate();
			ui->label_counter->setText("Run (%r)");
		} else {
			box.setText(QDir::toNativeSeparators(legacyTemplate));
			ui->label_counter->setText("Exp num (%n)");
		}
	});

	timer = std::make_unique<QTimer>(this);
	connect(&*timer, &QTimer::timeout, this, &MainWindow::statusUpdate);
	timer->start(1000);

	QString cfgfilepath = find_config_file(config_file);
	load_config(cfgfilepath);
}

void MainWindow::statusUpdate() {
	if (!currentRecording) return;
	using Phase = lslrecorder::StreamStatus::Phase;
	const auto status = currentRecording->status();
	if (finishing) {
		if (status.finished) {
			finishRecording();
			return;
		}
		int catchingUp = 0, waiting = 0;
		for (const auto &s : status.streams) {
			if (s.phase == Phase::CatchingUp) ++catchingUp;
			else if (s.phase != Phase::Closing && s.phase != Phase::Done) ++waiting;
		}
		const auto idle = std::chrono::duration_cast<std::chrono::seconds>(status.idle).count();
		statusBar()->showMessage(idle >= 5
				? QStringLiteral("Stopping: no progress for %1 s; the file is not finalized yet").arg(idle)
			: catchingUp ? QStringLiteral("Stopping: %1 stream(s) catching up to the stop time").arg(catchingUp)
			: waiting   ? QStringLiteral("Stopping: waiting for late data from %1 stream(s)").arg(waiting)
						: QStringLiteral("Stopping: closing the file"));
		return;
	}
	auto elapsed = static_cast<int>(lsl::local_clock() - startTime);
	auto size = QFileInfo(recordingPath).size();
	QString timeString = QStringLiteral("Recording to %1 (%2; %3kb)")
							 .arg(QDir::toNativeSeparators(recordingPath),
								 QTime(0,0).addSecs(elapsed).toString("hh:mm:ss"),
								 QString::number(size / 1000));
	QStringList warnings;
	for (const auto &s : status.streams)
		if (s.connect_timed_out) warnings << QString::fromStdString(s.name) + " (cannot connect)";
	for (const auto &query : status.unmatched_queries) {
		const auto label = watchLabels.find(query);
		warnings << (label != watchLabels.end() ? label->second : QString::fromStdString(query)) + " (offline)";
	}
	if (!warnings.isEmpty()) timeString += " | WARNING: " + warnings.join(", ");
	statusBar()->showMessage(timeString);
}

void MainWindow::finishRecording() {
	const QString error = QString::fromStdString(currentRecording->error());
	QStringList early;
	for (const auto &s : currentRecording->status().streams)
		if (s.ended_early) early << QString::fromStdString(s.name);
	currentRecording.reset();
	finishing = false;
	timer->setInterval(1000);
	ui->startButton->setEnabled(true);
	ui->stopButton->setEnabled(false);
	ui->stopButton->setText("Stop");
	if (!error.isEmpty()) {
		statusBar()->showMessage("Stopped; the recording is incomplete");
		QMessageBox::critical(this, "Recording incomplete", error + "\n" + recordingPath);
	} else if (!early.isEmpty())
		statusBar()->showMessage("Stopped; may be missing data from before the stop: " + early.join(", "));
	else
		statusBar()->showMessage("Stopped");
}

void MainWindow::confirmFinishNow() {
	QMessageBox box(QMessageBox::Warning, "The recording is still finishing",
		finishNowRequested
			? "The file could not be finalized yet. Force quitting may leave it incomplete."
			: "Some streams are still delivering data recorded before Stop. Finish now writes "
			  "what has arrived and closes the file; data still on its way is not recorded.",
		QMessageBox::NoButton, this);
	auto *wait = box.addButton("Keep waiting", QMessageBox::RejectRole);
	auto *act = box.addButton(finishNowRequested ? "Force quit" : "Finish now",
		finishNowRequested ? QMessageBox::DestructiveRole : QMessageBox::AcceptRole);
	box.setDefaultButton(wait);
	box.setEscapeButton(wait);
	box.exec();
	// statusUpdate() keeps running during exec() and may have finished the recording meanwhile.
	if (box.clickedButton() != act || !currentRecording || !finishing) return;
	if (finishNowRequested) std::_Exit(3);
	finishNowRequested = true;
	currentRecording->finish_now();
}

void MainWindow::closeEvent(QCloseEvent *ev) {
	if (currentRecording) ev->ignore();
}

void MainWindow::blockSelected(const QString &block) {
	if (currentRecording)
		QMessageBox::information(this, "Still recording",
			"Please stop recording before switching blocks.", QMessageBox::Ok);
	else {
		printReplacedFilename();
		// scripted action code here...
	}
}

void MainWindow::load_config(QString filename) {
	qInfo() << "loading config file " << QDir::toNativeSeparators(filename);
	updateStreamSelectionFromUi();
	bool auto_start = false;
	try {
		const auto pt = lslrecorder::Config::load(QFileInfo(QDir::cleanPath(filename)).filesystemFilePath());

		// ----------------------------
		// required streams
		// ----------------------------
		auto required = qsList(pt.get_list("RequiredStreams"));
		required.removeDuplicates();
		missingStreams.clear();
		for (const auto &name : required)
			missingStreams.append(MissingStreamItem{name, true, std::nullopt});

		// ----------------------------
		// online sync streams
		// ----------------------------
		QStringList onlineSyncStreams = qsList(pt.get_list("OnlineSync"));
		for (QString &oss : onlineSyncStreams) {
#if QT_VERSION >= QT_VERSION_CHECK(5,14,0)
			auto skipEmpty = Qt::SkipEmptyParts;
#else
			auto skipEmpty = QString::SkipEmptyParts;
#endif

			QStringList words = oss.split(' ', skipEmpty);
			// The first two words ("StreamName (PC)") are the stream identifier
			if (words.length() < 2) {
				qInfo() << "Invalid sync stream config: " << oss;
				continue;
			}
			QString key = words.takeFirst() + ' ' + words.takeFirst();

			int val = 0;
			for (const auto &word : std::as_const(words)) {
				if (word == "post_clocksync") { val |= lsl::post_clocksync; }
				if (word == "post_dejitter") { val |= lsl::post_dejitter; }
				if (word == "post_monotonize") { val |= lsl::post_monotonize; }
				if (word == "post_threadsafe") { val |= lsl::post_threadsafe; }
				if (word == "post_ALL") { val = lsl::post_ALL; }
			}
			syncOptionsByStreamName[key.toStdString()] = val;
			qInfo() << "stream sync options: " << key << ": " << val;
		}

		// ----------------------------
		// Block/Task Names
		// ----------------------------
		const QStringList taskNames = qsList(pt.get_list("SessionBlocks"));
		ui->input_blocktask->clear();
		ui->input_blocktask->insertItems(0, taskNames);

		// StorageLocation
		QString studyRoot;
		legacyTemplate.clear();

		if (pt.contains("StorageLocation")) {
			if (pt.contains("StudyRoot"))
				throw std::runtime_error("StorageLocation cannot be used if StudyRoot is also specified.");
			if (pt.contains("PathTemplate"))
				throw std::runtime_error("StorageLocation cannot be used if PathTemplate is also specified.");

			// foo/bar/baz%a/untitled.xdf is split into foo/bar and baz%a/untitled.xdf
			const auto location = lslrecorder::split_storage_location(pt.get("StorageLocation"));
			studyRoot = qs(location.root);
			legacyTemplate = qs(location.path_template);
		}
		// StudyRoot
		if (pt.contains("StudyRoot")) { studyRoot = qs(pt.get("StudyRoot")); }
		if (pt.contains("PathTemplate")) { legacyTemplate = qs(pt.get("PathTemplate")); }

		// BIDS options (set before the BIDS checkbox so its template uses them)
		ui->check_sourcedata->setChecked(pt.get_bool("BidsSourcedata", true));
		ui->lineEdit_suffix->setText(qs(pt.get("BidsSuffix")));
		runDigits = pt.get_int("BidsRunDigits", 2);

		if (studyRoot.isEmpty())
			studyRoot = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) +
						QDir::separator() + "CurrentStudy";
		ui->rootEdit->setText(QDir::toNativeSeparators(studyRoot));

		if (legacyTemplate.isEmpty()) {
			ui->check_bids->setChecked(true);
			// Use default, exp%n/%b.xdf , only to be used if BIDS gets unchecked.
			legacyTemplate = "exp%n/block_%b.xdf";
		} else {
			ui->check_bids->setChecked(false);
			ui->lineEdit_template->setText(QDir::toNativeSeparators(legacyTemplate));
		}

		// Append BIDS modalities to the default list.
		ui->input_modality->insertItems(
			ui->input_modality->count(), qsList(pt.get_list("BidsModalities", strList(bids_modalities_default))));
		ui->input_modality->setCurrentIndex(0);

		setFilenameDefaults();
		buildFilename();

		// Remote Control Socket options
		if (pt.contains("RCSPort")) {
			int rcs_port = pt.get_int("RCSPort", ui->rcsport->value());
			ui->rcsport->setValue(rcs_port);
			// In case it's already running (how?), stop the RCS listener.
			ui->rcsCheckBox->setChecked(false);
		}

		if (pt.contains("RCSEnabled")) {
			bool b_enable_rcs = pt.get_bool("RCSEnabled", true);
			ui->rcsCheckBox->setChecked(b_enable_rcs);
		}

		auto_start = pt.get_bool("AutoStart", false);

	} catch (std::exception &e) { qWarning() << "Problem parsing config file: " << e.what(); }
	// std::cout << "refreshing streams ..." <<std::endl;
	// Apply the newly loaded required-stream defaults before saving UI state on refresh.
	rebuildStreamList();
	refreshStreams();

	if (auto_start) { startRecording(); }
 }

void MainWindow::save_config(QString filename) {
	if (filename.isEmpty()) return; // file dialog cancelled
	updateStreamSelectionFromUi();
	const auto path = QFileInfo(filename).filesystemFilePath();
	auto settings = lslrecorder::Config::load(path); // keep the keys this window does not manage
	settings.remove("StorageLocation"); // superseded by StudyRoot (+ PathTemplate)
	settings.set("StudyRoot", str(QDir::cleanPath(ui->rootEdit->text())));
	if (ui->check_bids->isChecked())
		settings.remove("PathTemplate");
	else
		settings.set("PathTemplate", str(QDir::cleanPath(ui->lineEdit_template->text())));
	settings.set("BidsSourcedata", ui->check_sourcedata->isChecked() ? "1" : "0");
	settings.set("BidsSuffix", str(ui->lineEdit_suffix->text().trimmed()));
	// Save only the selected streams, whether currently available or missing.
	QStringList requiredStreams = selectedMissingStreams();
	for (auto &k : knownStreams) {
		if (k.checked) { requiredStreams.append(k.listName()); }
	}
	qInfo() << selectedMissingStreams();
	settings.set_list("RequiredStreams", strList(requiredStreams));
	try {
		settings.save(path);
	} catch (const std::exception &e) {
		QMessageBox::warning(this, "Cannot save configuration", QString::fromUtf8(e.what()));
	}
}

QString info_to_listName(const lsl::stream_info& info) {
	return QString::fromStdString(info.name() + " (" + info.hostname() + ")");
}

bool MissingStreamItem::matches(const lsl::stream_info &info) const {
	return lastKnown ? lastKnown->matches(info) : label == info_to_listName(info);
}

// XPath string literals do not use backslash escaping. Handle metadata containing quotes.
static std::string queryLiteral(const std::string &value) {
	if (value.find('\'') == std::string::npos) return "'" + value + "'";
	if (value.find('"') == std::string::npos) return "\"" + value + "\"";
	std::string result = "concat(";
	size_t start = 0, quote;
	while ((quote = value.find('\'', start)) != std::string::npos) {
		result += "'" + value.substr(start, quote - start) + "',\"'\",";
		start = quote + 1;
	}
	return result + "'" + value.substr(start) + "')";
}

QStringList MainWindow::selectedMissingStreams() const {
	QStringList selected;
	for (const auto &missing : missingStreams) {
		if (missing.checked) selected.append(missing.label);
	}
	return selected;
}

std::vector<std::string> MainWindow::selectedMissingStreamQueries() const {
	std::vector<std::string> queries;
	const QRegularExpression re("(.+)\\s+\\((\\S+)\\)");
	for (const auto &missing : missingStreams) {
		if (!missing.checked) continue;
		std::string query;
		if (missing.lastKnown) {
			const auto &stream = *missing.lastKnown;
			query = "name=" + queryLiteral(stream.name) + " and type=" + queryLiteral(stream.type) +
				" and source_id=" + queryLiteral(stream.id);
			if (stream.id.empty())
				query += " and hostname=" + queryLiteral(stream.host) +
					" and session_id=" + queryLiteral(stream.sessionId);
		} else {
			// Preserve the name/host semantics of configured RequiredStreams entries.
			const auto match = re.match(missing.label);
			const QString name = match.hasMatch() ? match.captured(1) : missing.label;
			query = "name=" + queryLiteral(name.toStdString());
			if (match.hasMatch() && match.captured(2).size() > 1)
				query += " and hostname=" + queryLiteral(match.captured(2).toStdString());
		}
		queries.push_back(query);
	}
	return queries;
}

void MainWindow::updateStreamSelectionFromUi() {
	for (int i = 0; i < ui->streamList->count(); i++) {
		QListWidgetItem *item = ui->streamList->item(i);
		bool ok = false;
		int knownIndex = item->data(Qt::UserRole).toInt(&ok);
		if (ok && knownIndex >= 0 && knownIndex < knownStreams.count())
			knownStreams[knownIndex].checked = item->checkState() == Qt::Checked;
		else if (ok && knownIndex < 0 && -knownIndex <= missingStreams.count())
			missingStreams[-knownIndex - 1].checked = item->checkState() == Qt::Checked;
	}
}

void MainWindow::rebuildStreamList() {
	const QBrush good_brush(QColor(0, 128, 0)), bad_brush(QColor(255, 0, 0));
	ui->streamList->clear();
	for (int i = 0; i < missingStreams.count(); ++i) {
		const auto &missing = missingStreams[i];
		auto *item = new QListWidgetItem(missing.label, ui->streamList);
		item->setData(Qt::UserRole, -i - 1);
		item->setCheckState(missing.checked ? Qt::Checked : Qt::Unchecked);
		if (missing.lastKnown)
			item->setToolTip(QString("Type: %1\nSource ID: %2")
				.arg(QString::fromStdString(missing.lastKnown->type),
					QString::fromStdString(missing.lastKnown->id)));
		item->setForeground(bad_brush);
		ui->streamList->addItem(item);
	}
	for (int i = 0; i < knownStreams.count(); i++) {
		const auto &k = knownStreams[i];
		auto *item = new QListWidgetItem(k.listName(), ui->streamList);
		item->setData(Qt::UserRole, i);
		item->setCheckState(k.checked ? Qt::Checked : Qt::Unchecked);
		item->setForeground(good_brush);
		item->setToolTip(QString("Name: %1\nType: %2\nSource ID: %3\nHostname: %4")
							 .arg(QString::fromStdString(k.name),
								 QString::fromStdString(k.type),
								 QString::fromStdString(k.id),
								 QString::fromStdString(k.host)));
		ui->streamList->addItem(item);
	}
}

/**
 * @brief MainWindow::refreshStreams Find streams, generate a list of missing streams
 * and fill the UI streamlist.
 * @return A vector of found stream_infos
 */
std::vector<lsl::stream_info> MainWindow::refreshStreams() {
	const std::vector<lsl::stream_info> resolvedStreams = lsl::resolve_streams(1.0);
	updateStreamSelectionFromUi();

	// For each item in resolvedStreams, ignore if already in knownStreams, otherwise add to knownStreams.
	// Carry over a missing item's selection when the stream becomes available.
	for (const auto& s : resolvedStreams) {
		bool known = false;
		for (auto &k : knownStreams) {
			if (k.matches(s)) {
				k.updateInfo(s);
				known = true;
				break;
			}
		}
		if (!known) {
			bool checked = false;
			for (int i = missingStreams.count() - 1; i >= 0; --i) {
				if (missingStreams[i].matches(s)) {
					checked |= missingStreams[i].checked;
					missingStreams.removeAt(i);
				}
			}
			knownStreams << StreamItem(s, checked);
		}
	}
	// For each item in knownStreams; if it is not resolved then drop it. If it was checked then add back to missingStreams.
	int k_ind = 0;
	while (k_ind < knownStreams.count()) {
		StreamItem k = knownStreams.at(k_ind);
		bool resolved = false;
		size_t r_ind = 0;
		while (!resolved && r_ind < resolvedStreams.size()) {
			const lsl::stream_info r = resolvedStreams[r_ind];
			resolved |= k.matches(r);
			r_ind++;
		}
		if (!resolved) {
			if (k.checked) missingStreams.append(MissingStreamItem{k.listName(), true, k});
			knownStreams.removeAt(k_ind);
		} else {
			k_ind++;
		}
	}
	// Clear the streamList
	// Add missing items first.
	// Then add knownStreams (only in list if resolved).
	rebuildStreamList();

	// return a std::vector of streams of checked and not missing streams.
	std::vector<lsl::stream_info> requestedAndAvailableStreams;
	for (const auto &r : resolvedStreams) {
		for (auto &k : knownStreams) {
			if (k.matches(r)) {
				if (k.checked) { requestedAndAvailableStreams.push_back(r); }
				break;
			}
		}
	}
	return requestedAndAvailableStreams;
}

MainWindow::StartResult MainWindow::startRecording() {
	if (!currentRecording) {
		// automatically refresh streams
		const std::vector<lsl::stream_info> requestedAndAvailableStreams = refreshStreams();
		const QStringList selectedMissing = selectedMissingStreams();
		const auto watchfor = selectedMissingStreamQueries();

		if (!hideWarnings) {
			// if a checked stream is now missing
			if (!selectedMissing.isEmpty()) {
				// are you sure?
				QMessageBox msgBox(QMessageBox::Warning, "Stream not found",
					"At least one of the streams that you checked seems to be offline",
					QMessageBox::Yes | QMessageBox::No, this);
				msgBox.setInformativeText("Do you want to start recording anyway?");
				msgBox.setDefaultButton(QMessageBox::No);
				if (msgBox.exec() != QMessageBox::Yes) return StartResult::Failed;
			}

			if (requestedAndAvailableStreams.size() == 0) {
				QMessageBox msgBox(QMessageBox::Warning, "No available streams selected",
					"You have selected no streams", QMessageBox::Yes | QMessageBox::No, this);
				msgBox.setInformativeText("Do you want to start recording anyway?");
				msgBox.setDefaultButton(QMessageBox::No);
				if (msgBox.exec() != QMessageBox::Yes) return StartResult::Failed;
			}
		}

		if (ui->check_bids->isChecked()) {
			buildBidsTemplate(); // pick up fields edited without leaving the input box
			if (!checkBidsLabels()) return StartResult::Failed;
		}

		// don't hide critical errors.
		QString recFilename = replaceFilename(QDir::cleanPath(ui->lineEdit_template->text()));
		if (recFilename.isEmpty()) {
			QMessageBox::critical(this, "Filename empty", "Can not record without a file name");
			return StartResult::Failed;
		}
		if (ui->rootEdit->text().trimmed().isEmpty()) {
			QMessageBox::critical(this, "Study Root empty",
				"Can not record without a Study Root folder. "
				"Please set a Study Root before recording.");
			return StartResult::Failed;
		}
		recFilename.prepend(QDir::cleanPath(ui->rootEdit->text()) + '/');
		const auto recPath = QFileInfo(recFilename).filesystemFilePath();

		// Never overwrite: an existing file is renamed to <name>_oldN.<ext>.
		try {
			if (const auto moved = lslrecorder::prepare_output_path(
					recPath, lslrecorder::CollisionPolicy::RenameExisting))
				qInfo() << "Moved existing file to " << QString::fromStdU16String(moved->u16string());
		} catch (const std::exception &e) {
			QMessageBox::warning(this, "Cannot prepare the recording file", QString::fromUtf8(e.what()));
			return StartResult::Failed;
		}

		qInfo() << "Missing: " << selectedMissing;

		try {
			auto writer = std::make_unique<lslrecorder::XdfDataWriter>();
			writer->open(recPath);
			lslrecorder::SessionOptions options;
			options.watchfor = watchfor;
			options.sync_options = syncOptionsByStreamName;
			currentRecording = std::make_unique<lslrecorder::RecordingSession>(
				std::move(writer), requestedAndAvailableStreams, std::move(options));
		} catch (const std::exception &e) {
			QMessageBox::critical(this, "Cannot start the recording", QString::fromUtf8(e.what()));
			return StartResult::Failed;
		}
		recordingPath = recFilename;
		watchLabels.clear();
		for (size_t i = 0; i < watchfor.size() && i < size_t(selectedMissing.size()); ++i)
			watchLabels[watchfor[i]] = selectedMissing[int(i)];
		ui->stopButton->setEnabled(true);
		ui->startButton->setEnabled(false);
		startTime = (int)lsl::local_clock();
		return StartResult::Started;

	} else if (!hideWarnings) {
		QMessageBox::information(
			this, "Already recording", "The recording is already running", QMessageBox::Ok);
	}
	return StartResult::AlreadyRecording;
}

void MainWindow::stopRecording() {
	if (!currentRecording) {
		if (!hideWarnings)
			QMessageBox::information(
				this, "Not recording", "There is not ongoing recording", QMessageBox::Ok);
		return;
	}
	if (finishing) {
		if (!hideWarnings) confirmFinishNow();
		return;
	}
	// Returns at once; statusUpdate() reports progress and completes the stop.
	currentRecording->request_stop();
	finishing = true;
	finishNowRequested = false;
	ui->startButton->setEnabled(false);
	ui->stopButton->setText("Finish now...");
	timer->setInterval(100);
	statusUpdate();
}

void MainWindow::selectAllStreams() {
	for (int i = 0; i < ui->streamList->count(); i++) {
		QListWidgetItem *item = ui->streamList->item(i);
		item->setCheckState(Qt::Checked);
	}
}

void MainWindow::selectNoStreams() {
	for (int i = 0; i < ui->streamList->count(); i++) {
		QListWidgetItem *item = ui->streamList->item(i);
		item->setCheckState(Qt::Unchecked);
	}
}

bool MainWindow::hasSelectedStreams() const {
	for (int i = 0; i < ui->streamList->count(); i++) {
		const QListWidgetItem *item = ui->streamList->item(i);
		if (item->checkState() == Qt::Checked) return true;
	}
	return false;
}

MainWindow::SelectResult MainWindow::selectStreams(const QString &query) {
	updateStreamSelectionFromUi();
	std::vector<lsl::stream_info> matchedStreams;
	try {
		matchedStreams = lsl::resolve_stream(query.toStdString(), 0, 1.0);
	} catch (std::exception &e) {
		qWarning() << "Invalid stream selection query" << query << ":" << e.what();
		return SelectResult::InvalidQuery;
	}
	if (matchedStreams.empty()) return SelectResult::NoMatches;

	for (const auto &stream : matchedStreams) {
		bool known = false;
		for (auto &k : knownStreams) {
			if (k.matches(stream)) {
				k.updateInfo(stream);
				k.checked = true;
				known = true;
				break;
			}
		}
		if (!known) knownStreams << StreamItem(stream, true);
		for (int i = missingStreams.count() - 1; i >= 0; --i) {
			if (missingStreams[i].matches(stream)) missingStreams.removeAt(i);
		}
	}
	rebuildStreamList();
	return SelectResult::Selected;
}

void MainWindow::setFilenameDefaults() {
	if (ui->lineEdit_participant->text().isEmpty()) { ui->lineEdit_participant->setText("P001"); }
	// BIDS sessions are optional: an empty session is left out of the path.
	if (!ui->check_bids->isChecked() && ui->lineEdit_session->text().isEmpty())
		ui->lineEdit_session->setText("S001");
	if (ui->input_blocktask->currentText().isEmpty()) {
		ui->input_blocktask->setCurrentText("Default");
	}
}

void MainWindow::buildBidsTemplate() {
	// [sourcedata/]sub-%p[/ses-%s]/%m/sub-%p[_ses-%s]_task-%b[_acq-%a][_run-%r]_<suffix>.xdf
	setFilenameDefaults();

	// BIDS modality selection
	if (ui->input_modality->currentText().isEmpty()) {
		ui->input_modality->insertItems(0, bids_modalities_default);
		ui->input_modality->setCurrentIndex(0);
	}

	ui->lineEdit_template->setText(QDir::toNativeSeparators(
		qs(lslrecorder::bids_template(templateFields(), bidsOptions()))));
}

lslrecorder::TemplateFields MainWindow::templateFields() const {
	lslrecorder::TemplateFields f;
	f.participant = str(ui->lineEdit_participant->text());
	f.session = str(ui->lineEdit_session->text());
	f.task = str(ui->input_blocktask->currentText());
	f.acquisition = str(ui->lineEdit_acq->text());
	f.datatype = str(ui->input_modality->currentText());
	const int counter = ui->spin_counter->value();
	if (!ui->check_bids->isChecked())
		f.number = counter;
	else if (counter > 0)
		f.run = counter;
	f.run_width = runDigits;
	return f;
}

lslrecorder::BidsOptions MainWindow::bidsOptions() const {
	lslrecorder::BidsOptions o;
	o.use_sourcedata = ui->check_sourcedata->isChecked();
	o.suffix = str(ui->lineEdit_suffix->text().trimmed());
	return o;
}

// Returns false if the user cancels. Remote control records with the names it was given.
bool MainWindow::checkBidsLabels() {
	const auto problems = lslrecorder::validate_bids(templateFields(), bidsOptions());
	if (problems.empty()) return true;
	const QStringList lines = qsList(problems);
	qWarning() << "File name is not BIDS-compliant:" << lines;
	if (hideWarnings) return true;
	QMessageBox box(QMessageBox::Warning, "Not BIDS-compliant",
		"The file name is not BIDS-compliant:\n- " + lines.join("\n- "), QMessageBox::Cancel, this);
	const auto *fix = box.addButton("Fix names", QMessageBox::AcceptRole);
	const auto *ignore = box.addButton("Record anyway", QMessageBox::DestructiveRole);
	box.setDefaultButton(QMessageBox::Cancel);
	box.exec();
	if (box.clickedButton() == ignore) return true;
	if (box.clickedButton() != fix) return false;
	const auto clean = [](const QString &label, const char *prefix) {
		return qs(lslrecorder::sanitize_label(str(label), prefix));
	};
	ui->lineEdit_participant->setText(clean(ui->lineEdit_participant->text(), "sub"));
	ui->lineEdit_session->setText(clean(ui->lineEdit_session->text(), "ses"));
	ui->lineEdit_acq->setText(clean(ui->lineEdit_acq->text(), "acq"));
	ui->lineEdit_suffix->setText(clean(ui->lineEdit_suffix->text(), ""));
	ui->input_modality->setCurrentText(clean(ui->input_modality->currentText(), ""));
	ui->input_blocktask->setCurrentText(clean(ui->input_blocktask->currentText(), "task"));
	buildFilename(); // fills required defaults and re-checks the run for the new names
	return checkBidsLabels();
}

void MainWindow::buildFilename() {
	// This function is only called when a widget within Location Builder is activated.

	// Build the file location in parts, starting with the root folder.
	if (ui->check_bids->isChecked()) { buildBidsTemplate(); }
	QString tpl = QDir::cleanPath(ui->lineEdit_template->text());

	// Auto-increment Spin/Run Number if necessary.
	if (tpl.contains(counterPlaceholder())) {
		// The template is relative to the study root.
		const QDir root(QDir::cleanPath(ui->rootEdit->text()));
		auto fields = templateFields();
		const bool bids = ui->check_bids->isChecked();
		ui->spin_counter->setValue(lslrecorder::find_next_free_run([&](int run) {
			(bids ? fields.run : fields.number) = run;
			return QFileInfo(root.filePath(qs(lslrecorder::expand_template(str(tpl), fields))))
				.filesystemFilePath();
		}));
	}
	// Sometimes lineEdit_template doesn't change so printReplacedFilename isn't triggered.
	// So trigger manually.
	printReplacedFilename();
}

QString MainWindow::replaceFilename(QString fullfile) const {
	// Legacy: exp%n/%b.xdf (%n = counter); BIDS: see buildBidsTemplate() (%r = run).
	return qs(lslrecorder::expand_template(str(fullfile), templateFields()));
}

/**
 * Find a config file to load. This is (in descending order or preference):
 * - a file supplied on the command line
 * - [executablename].cfg in one the the following folders:
 *	- the current working directory
 *	- the default config folder, e.g. '~/Library/Preferences' on OS X
 *	- the executable folder
 * @param filename	Optional file name supplied e.g. as command line parameter
 * @return Path to a found config file
 */
QString MainWindow::find_config_file(const char *filename) {
	if (filename) {
		QString qfilename(filename);
		if (!QFileInfo::exists(qfilename))
			QMessageBox(QMessageBox::Warning, "Config file not found",
				QStringLiteral("The file '%1' doesn't exist").arg(qfilename), QMessageBox::Ok,
				this);
		else
			return qfilename;
	}
	QFileInfo exeInfo(QCoreApplication::applicationFilePath());
	QString defaultCfgFilename(exeInfo.completeBaseName() + ".cfg");
	qInfo() << defaultCfgFilename;
	QStringList cfgpaths;
	cfgpaths << QDir::currentPath()
			 << QStandardPaths::standardLocations(QStandardPaths::AppConfigLocation)
			 << QStandardPaths::standardLocations(QStandardPaths::AppDataLocation)
			 << exeInfo.path();
	for (const auto &path : std::as_const(cfgpaths)) {
		QString cfgfilepath = path + QDir::separator() + defaultCfgFilename;
		qInfo() << cfgfilepath;
		if (QFileInfo::exists(cfgfilepath)) return cfgfilepath;
	}
    QMessageBox msgBox;
    msgBox.setWindowTitle("Config file not found");
    msgBox.setText("Config file not found.");
    msgBox.setInformativeText("Continuing with default config.");
    msgBox.setStandardButtons(QMessageBox::Ok);
    msgBox.exec();
	return "";
}

QString MainWindow::counterPlaceholder() const { return ui->check_bids->isChecked() ? "%r" : "%n"; }

void MainWindow::printReplacedFilename() {
	ui->locationLabel->setText(
		ui->rootEdit->text() + '\n' + replaceFilename(ui->lineEdit_template->text()));
}

MainWindow::~MainWindow() noexcept = default;

void MainWindow::rcsCheckBoxChanged(bool checked) { enableRcs(checked); }

void MainWindow::enableRcs(bool bEnable) {
	if (rcs) {
		if (!bEnable) {
			disconnect(rcs.get());
            rcs = nullptr;
        }
	} else if (bEnable) {
		uint16_t port = ui->rcsport->value();
		rcs = std::make_unique<RemoteControlSocket>(port);
		// TODO: Add some method to RemoteControlSocket to report if its server is listening (i.e. was successful).
		connect(rcs.get(), &RemoteControlSocket::refresh_streams, this, &MainWindow::refreshStreams);
		connect(rcs.get(), &RemoteControlSocket::start, this, &MainWindow::rcsStartRecording);
		connect(rcs.get(), &RemoteControlSocket::stop, this, &MainWindow::rcsStopRecording);
		connect(rcs.get(), &RemoteControlSocket::filename, this, &MainWindow::rcsUpdateFilename);
		connect(rcs.get(), &RemoteControlSocket::select_all, this, &MainWindow::selectAllStreams);
		connect(rcs.get(), &RemoteControlSocket::select_none, this, &MainWindow::selectNoStreams);
		connect(rcs.get(), &RemoteControlSocket::select_stream, this, &MainWindow::rcsSelectStreams);
	}
	bool oldState = ui->rcsCheckBox->blockSignals(true);
	ui->rcsCheckBox->setChecked(bEnable);
	ui->rcsCheckBox->blockSignals(oldState);
}

void MainWindow::rcsportValueChangedInt(int value) {
	if (rcs) {
        enableRcs(false);  // Will also uncheck box.
		enableRcs(true);   // Will also check box.
    }
}

void MainWindow::rcsStartRecording(QTcpSocket *sock) {
	// Remote start should record the current stream selection. Do not call
	// selectAllStreams() here; doing so would override TCP `select <query>` commands.
	// hideWarnings suppresses non-critical confirmation dialogs for remote control.
	if (currentRecording) {
		if (sock) sock->write("WARNING already recording");
		return;
	}
	if (!hasSelectedStreams()) {
		qWarning() << "Remote start rejected: no streams selected";
		if (sock) sock->write("ERROR no streams selected");
		return;
	}
	const bool oldHideWarnings = hideWarnings;
	hideWarnings = true;
	const StartResult result = startRecording();
	hideWarnings = oldHideWarnings;
	if (!sock) return;
	if (result == StartResult::Started)
		sock->write("OK");
	else if (result == StartResult::AlreadyRecording)
		sock->write("WARNING already recording");
	else
		sock->write("ERROR failed to start recording");
}

void MainWindow::rcsSelectStreams(const QString &query, QTcpSocket *sock) {
	const SelectResult result = selectStreams(query);
	if (!sock) return;
	if (result == SelectResult::Selected)
		sock->write("OK");
	else if (result == SelectResult::NoMatches)
		sock->write("WARNING no streams matched");
	else
		sock->write("ERROR invalid select query");
}

void MainWindow::rcsStopRecording() {
	const bool oldHideWarnings = hideWarnings;
	hideWarnings = true;
	stopRecording();
	hideWarnings = oldHideWarnings;
}

void MainWindow::rcsUpdateFilename(QString s) {
	//
	// format: "filename {option:value}{option:value}
	// Options are:
	//	root: full path to Study root;
	//  template: legacy filename template, left to default (bids) if unspecified;
	//	task; run; participant; session; acquisition: base options
	//	(BIDS) modality: from either the defaults eeg, ieeg, meg, beh or adding a new
	//		potentially unsupported value.
	QRegularExpression re("{(?P<option>\\w+?):(?P<value>[^}]*)}");

	// Changing the task or modality calls buildFilename(), which resets the run counter.
	// Apply the run last so that it takes effect regardless of the option order.
	std::optional<int> run;
	QRegularExpressionMatchIterator i = re.globalMatch(s);
	while (i.hasNext()) {
		QRegularExpressionMatch match = i.next();
		QString option = match.captured("option");
		QString value = match.captured("value");
		// TODO: replace with QStringList and switch
		if (option.toLower() == "root") {
			ui->rootEdit->setText(QDir::toNativeSeparators(value));
		} else if (option.toLower() == "template") {
			// legacy
			ui->check_bids->setChecked(false);
			ui->lineEdit_template->setText(value);
		} else if (option.toLower() == "task") {
			ui->input_blocktask->clear();
			ui->input_blocktask->addItem(value);
			ui->input_blocktask->setCurrentIndex(0);
		} else if (option.toLower() == "run") {
			run = value.toInt();
		} else if (option.toLower() == "participant") {
			ui->lineEdit_participant->setText(value);
		} else if (option.toLower() == "session") {
			ui->lineEdit_session->setText(value);
		} else if (option.toLower() == "acquisition") {
			ui->lineEdit_acq->setText(value);
		} else if (option.toLower() == "suffix") {
			ui->lineEdit_suffix->setText(value);
		} else if (option.toLower() == "modality") {
			if (ui->input_modality->findText(value.toLower()) != -1)
				ui->input_modality->setCurrentIndex(ui->input_modality->findText(value.toLower()));
			else {
				ui->input_modality->insertItem(ui->input_modality->count(), value.toLower());
				ui->input_modality->setCurrentIndex(ui->input_modality->count() - 1);
			}
		}
	}
	// The BIDS template includes only the entities that are set, so rebuild it.
	if (ui->check_bids->isChecked()) buildBidsTemplate();
	if (run) ui->spin_counter->setValue(*run);
	// to make sure all the values are updated.
	printReplacedFilename();
}
