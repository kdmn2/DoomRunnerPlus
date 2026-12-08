//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      Jan Broz (Youda008)
// Description: window that shows a status and output of a started process
//======================================================================================================================

#ifndef ENGINE_OUTPUT_WINDOW_INCLUDED
#define ENGINE_OUTPUT_WINDOW_INCLUDED


#include "DialogCommon.hpp"

#include "UserData.hpp"  // EnvVars
#include "Utils/EventFilters.hpp"

#include <QDateTime>
#include <QDialog>
#include <QElapsedTimer>
#include <QMetaType>
#include <QProcess>
class QPushButton;
class QCloseEvent;

namespace Ui
{
	class ProcessOutputWindow;
}


//======================================================================================================================
// we have to use our own process state because the Qt one isn't detailed enough

/// All the possible states the process can go through while this dialog is running.
enum class ProcessStatus
{
	NotStarted,        ///< process has not been even started, only true before calling runProcess
	Starting,          ///< OS is loading the process and preparing it to run
	Running,           ///< process is loaded and running
	Finished,          ///< process has successfully finished and exited with exit code 0
	ExitedWithError,   ///< process has exited regularly but returned non-zero exit code
	FailedToStart,     ///< OS has failed to start the proccess (most likely due to wrong executable path or permissions)
	Crashed,           ///< process has crashed
	ShuttingDown,      ///< terminate signal has been sent to the process and we're waiting for it to react
	Dying,             ///< kill signal has been sent to the process and we're waiting for the OS to shut it down
	Terminated,        ///< the process was terminated and has finally shut down
	Killed,            ///< the process was killed and has finally died
	UnknownErrorShtDn, ///< unknown error has occured during the process handling and the process is being terminated
	UnknownError       ///< unknown error has occured during the process handling and the process has been terminated
};

const char * toString( ProcessStatus status );


//======================================================================================================================
/// Final result of one attempted process launch, delivered by ProcessOutputWindow::completed().
/**
  * The same snapshot is available through ProcessOutputWindow::outcome() after the signal fired.
  * `durationMs` is measured with a monotonic clock from the launch attempt until the terminal
  * event, and `finishedUtc` is a wall-clock UTC timestamp of that event.
  *
  * `countable` follows the detached game-session helper's policy: it is true only when the
  * process actually started, reached a terminal exit (normal exit, nonzero exit, crash, or an
  * explicit user terminate/kill), and ran for at least ProcessOutputWindow::countableThresholdMs.
  * A failed start and a quick exit (shorter than the threshold) are never countable.
  */
struct ProcessOutcome
{
	ProcessStatus status = ProcessStatus::NotStarted;
	bool started = false;        ///< true once QProcess reported the child as started
	bool hasExit = false;        ///< true when exitStatus/exitCode are meaningful (not a failed start)
	int exitCode = 0;
	QProcess::ExitStatus exitStatus = QProcess::NormalExit;
	qint64 durationMs = 0;       ///< monotonic launch-to-terminal duration
	QDateTime finishedUtc;       ///< UTC wall-clock time of the terminal event
	QString errorString;         ///< QProcess error detail, empty when there was none
	bool countable = false;      ///< see the class documentation above
};

Q_DECLARE_METATYPE( ProcessOutcome )


//======================================================================================================================
/** Dialog that displays process state and its standard output and error output as if it was a terminal. */

class ProcessOutputWindow : public QDialog, private DialogCommon {

	Q_OBJECT

	using ThisClass = ProcessOutputWindow;

 public:

	/// Minimum lifetime of a successfully started process for it to be reported as countable.
	static constexpr qint64 countableThresholdMs = 5000;

	/// Maximum number of lines kept in the visible output view; older lines are discarded.
	static constexpr int maxOutputBlocks = 5000;

	explicit ProcessOutputWindow( QWidget * parent, bool closeOnSuccess );
	virtual ~ProcessOutputWindow() override;

	/// Starts a process and shows a window displaying its standard output until the process finishes.
	/**
	  * This is the legacy modal API. The process is started asynchronously, but this function enters
	  * a nested QDialog event loop and returns only after the dialog is closed. Any errors with
	  * starting the process are reported with a modal message box, as before.
	  *
	  * \param executable Path to the executable file. Must be either absolute or relative to the current working dir.
	  * \param arguments Program arguments. Any file paths must be either absolute or relative to the workingDir argument.
	  * \param workingDir Working directory for the started process. All file paths given via arguments must be relative to this.
	  *                   If not specified, the current working directory is used.
	  * \param envVars Optional evironment variables to be set for the starting process.
	  * \return In which state the process was when the the dialog was closed.
	  */
	ProcessStatus runProcess(
		const QString & executable, const QStringList & arguments, const QString & workingDir = {}, const EnvVars & envVars = {}
	);

	/// Starts a process and shows the dialog non-modally (without QDialog::exec()).
	/**
	  * The caller owns the dialog. Connect to started()/completed() before calling this, then keep
	  * the dialog alive until completed() has fired (delete it with deleteLater() from that slot).
	  *
	  * This function does not show a modal error box for a launch failure; the failure is reflected
	  * in the dialog status line, in outcome(), and in the completed() signal instead. This keeps the
	  * normal launch path free of nested modal event loops.
	  *
	  * If QProcess fails synchronously from start(), completed() is emitted before this function
	  * returns and the function returns false. Exactly one completed() signal is emitted for every
	  * attempted launch, regardless of whether the launch failed, exited normally, crashed, or was
	  * stopped by the user. A second call on the same dialog is rejected without emitting anything.
	  *
	  * \return true if the launch was issued without a synchronous failure, false otherwise.
	  */
	bool startProcess(
		const QString & executable, const QStringList & arguments, const QString & workingDir = {}, const EnvVars & envVars = {}
	);

	/// Requests a graceful stop; if the process ignores terminate, the user can still use Kill.
	void requestStop();

	/// True from the launch attempt until completed() has been emitted.
	bool isProcessActive() const { return launchAttempted && !completionEmitted; }

	/// True once QProcess has reported that the child actually started.
	bool hasStarted() const { return processWasStarted; }

	/// True once the one terminal notification has been emitted.
	bool isCompleted() const { return completionEmitted; }

	/// Snapshot of the last terminal result (valid after completed() fired).
	const ProcessOutcome & outcome() const { return lastOutcome; }

 signals:

	/// Emitted once when QProcess reports that the child actually started.
	void started();

	/// Emitted exactly once for every attempted launch; always before the dialog closes/deletes.
	void completed( const ProcessOutcome & outcome );

 protected:

	/// Prevents the user from dismissing a running viewer (the Terminate/Kill buttons remain available).
	void closeEvent( QCloseEvent * event ) override;

 public slots:

	/// Ignores Escape/close requests while the process is still active.
	void reject() override;

 private slots:

	void onProcessStarted();
	void readProcessOutput();
	void onProcessFinished( int exitCode, QProcess::ExitStatus exitStatus );
	void onErrorOccurred( QProcess::ProcessError error );

	void onKeyPressed( int key, uint8_t modifiers );

	void onAbortClicked( bool checked );

	void onDialogClosed( int result );

 private: // methods

	/// Configures QProcess and the dialog for one launch. Returns false if a launch was already attempted.
	bool prepareLaunch(
		const QString & executable, const QStringList & arguments, const QString & workingDir,
		const EnvVars & envVars, bool modalErrors
	);

	/// Issues process.start() and reports whether it did not fail synchronously.
	bool issueStart();

	/// Publishes the single terminal outcome and emits completed(). Returns false if a receiver deleted this dialog.
	bool finishLaunch( ProcessStatus status, int exitCode, QProcess::ExitStatus exitStatus );

	void closeDialog( int resultCode );

	void setOwnStatus( ProcessStatus status, const QString & detail = QString() );

 private: // members

	Ui::ProcessOutputWindow * ui;
	QPushButton * abortBtn;  ///< shortcut to the Terminate button in the list of ui->buttonBox
	QPushButton * closeBtn;  ///< shortcut to the Close button in the list of ui->buttonBox

	QProcess process;

	QString executableName;
	QString errorString;

	ProcessStatus ownStatus;

	KeyPressFilter keyPressFilter;

	QElapsedTimer durationTimer;
	ProcessOutcome lastOutcome;

	bool launchAttempted = false;
	bool processWasStarted = false;
	bool completionEmitted = false;
	bool modalErrors = false;

 public: // return values from this dialog

	bool closeOnSuccessChecked;

};


//----------------------------------------------------------------------------------------------------------------------

/// Alternative to ProcessOutputWindow::runProcess(). Starts the process, detaches from it, and ignores its output.
bool startDetachedProcess(
	const QString & executable, const QStringList & arguments, const QString & workingDir = {}, const EnvVars & envVars = {}
);


//======================================================================================================================


#endif // ENGINE_OUTPUT_WINDOW_INCLUDED
