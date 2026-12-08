//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      Jan Broz (Youda008)
// Description: window that shows a status and output of a started process
//======================================================================================================================

#include "ProcessOutputWindow.hpp"
#include "ui_ProcessOutputWindow.h"

#include "Utils/WidgetUtils.hpp"  // setTextColor
#include "Utils/FileSystemUtils.hpp"  // getFileNameFromPath
#include "Utils/ErrorHandling.hpp"

#include <QTextEdit>
#include <QFontDatabase>
#include <QPushButton>
#include <QStringBuilder>
#include <QColor>
#include <QCloseEvent>
#include <QPointer>


//======================================================================================================================

static const char * const statusStrings [] =
{
	"Not started",
	"Starting",
	"Running",
	"Finished",
	"Exited with error",
	"Failed to start",
	"Crashed",
	"Shutting down",
	"Dying",
	"Terminated",
	"Killed",
	"Error (shutting down)",
	"Error occured"
};
static_assert( size_t(ProcessStatus::UnknownError) + 1 == std::size(statusStrings), "Please update this table" );

const char * toString( ProcessStatus status )
{
	if (size_t(status) < std::size(statusStrings))
		return statusStrings[ size_t(status) ];
	else
		return "<invalid>";
}

static const char * const terminateBtnText = "Terminate";
static const char * const killBtnText = "Kill";


//======================================================================================================================

ProcessOutputWindow::ProcessOutputWindow( QWidget * parent, bool closeOnSuccess )
:
	QDialog( parent ),
	DialogCommon( this, u"ProcessOutputWindow" )
{
	logDebug( u"ProcessOutputWindow()" );

	qRegisterMetaType< ProcessOutcome >( "ProcessOutcome" );

	ui = new Ui::ProcessOutputWindow;
	ui->setupUi( this );
	abortBtn = ui->buttonBox->button( QDialogButtonBox::StandardButton::Abort );
	closeBtn = ui->buttonBox->button( QDialogButtonBox::StandardButton::Close );

	QFont font = QFontDatabase::systemFont( QFontDatabase::FixedFont );
	font.setPointSize( 10 );
	ui->textEdit->setFont( font );
	ui->textEdit->clear();
	ui->textEdit->setOverwriteMode( true );
	// Keep the visible scrollback bounded; input forwarding is unaffected.
	ui->textEdit->setMaximumBlockCount( maxOutputBlocks );

	// capture key presses so that we can send them to the process
	keyPressFilter.toggleKeyPressSupression( true );  // stop Enter/Esc key events, otherwise they would close the window
	ui->textEdit->installEventFilter( &keyPressFilter );
	connect( &keyPressFilter, &KeyPressFilter::keyPressed, this, &ThisClass::onKeyPressed );

	ui->closeOnSuccessChkBox->setChecked( closeOnSuccess );

	closeBtn->setText("Close");
	connect( abortBtn, &QPushButton::clicked, this, &ThisClass::onAbortClicked );
	connect( closeBtn, &QPushButton::clicked, this, &ThisClass::reject );

	connect( this, &QDialog::finished, this, &ThisClass::onDialogClosed );

	setOwnStatus( ProcessStatus::NotStarted );
}

ProcessOutputWindow::~ProcessOutputWindow()
{
	logDebug( u"~ProcessOutputWindow()" );

	if (process.state() != QProcess::NotRunning)
	{
		// Last resort. User-initiated close is blocked while the process is active (see closeEvent()),
		// so this normally only happens when the whole application is shutting down. The terminal
		// outcome cannot be delivered safely from a destructor, hence no completed() is emitted here.
		logInfo() << "    killing process";
		this->ownStatus = ProcessStatus::Dying;
		process.kill();
		process.waitForFinished( 3000 );
	}

	delete ui;
	ui = nullptr;
}

void ProcessOutputWindow::setOwnStatus( ProcessStatus status, const QString & detail )
{
	logDebug().noquote() << "    setOwnStatus: " << toString( status );

	this->ownStatus = status;

	// set status line text
	QString statusText = toString( status );
	if (!detail.isEmpty())
		statusText += " (" % detail % ")";
	ui->statusLine->setText( statusText );

	// set status line color
	QColor textColor;
	switch (status)
	{
		case ProcessStatus::NotStarted:
		case ProcessStatus::Starting:
			textColor = Qt::white;
			break;
		case ProcessStatus::Running:
		case ProcessStatus::Finished:
			textColor = QColor::fromHsv( 120, 200, 255 );  // lighter green
			break;
		case ProcessStatus::ShuttingDown:
		case ProcessStatus::Dying:
		case ProcessStatus::Terminated:
		case ProcessStatus::Killed:
			textColor = QColor::fromHsv( 50, 255, 255 );   // darker yellow
			break;
		default:  // all kinds of errors
			textColor = QColor::fromHsv( 4, 180, 255 );    // lighter red
			break;
	}
	wdg::setTextColor( ui->statusLine, textColor );

	// toggle buttons
	switch (status)
	{
		case ProcessStatus::NotStarted:
		case ProcessStatus::Finished:
		case ProcessStatus::ExitedWithError:
		case ProcessStatus::FailedToStart:
		case ProcessStatus::Crashed:
		case ProcessStatus::Terminated:
		case ProcessStatus::Killed:
			abortBtn->setText( terminateBtnText );
			abortBtn->setEnabled( false );
			closeBtn->setEnabled( true );
			break;
		case ProcessStatus::Starting:
			abortBtn->setText( killBtnText );
			abortBtn->setEnabled( true );
			closeBtn->setEnabled( false );
			break;
		case ProcessStatus::Running:
			abortBtn->setText( terminateBtnText );
			abortBtn->setEnabled( true );
			closeBtn->setEnabled( false );
			break;
		case ProcessStatus::ShuttingDown:
			abortBtn->setText( killBtnText );
			abortBtn->setEnabled( true );
			closeBtn->setEnabled( false );
			break;
		case ProcessStatus::Dying:
			abortBtn->setText( killBtnText );
			abortBtn->setEnabled( true );
			closeBtn->setEnabled( true );
			break;
		case ProcessStatus::UnknownError:
			abortBtn->setText( terminateBtnText );
			abortBtn->setEnabled( false );
			closeBtn->setEnabled( true );
			break;
		default:
			abortBtn->setText( killBtnText );
			abortBtn->setEnabled( true );
			closeBtn->setEnabled( false );
			break;
	}
}

bool ProcessOutputWindow::prepareLaunch(
	const QString & executable, const QStringList & arguments, const QString & workingDir,
	const EnvVars & envVars, bool modalErrorDialogs
){
	if (launchAttempted)
	{
		logRuntimeError() << "ProcessOutputWindow can only be launched once";
		return false;
	}

	launchAttempted = true;
	completionEmitted = false;
	processWasStarted = false;
	modalErrors = modalErrorDialogs;
	lastOutcome = ProcessOutcome();
	errorString.clear();

	executableName = fs::getFileNameFromPath( executable );
	this->setWindowTitle( executableName % " output" );

	process.setProgram( executable );
	process.setArguments( arguments );
	process.setWorkingDirectory( workingDir );
	process.setProcessChannelMode( QProcess::MergedChannels );  // merge stdout and stderr

	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	for (const auto & envVar : envVars)
	{
		env.insert( envVar.name, envVar.value );
	}
	process.setProcessEnvironment( env );

	connect( &process, &QProcess::started, this, &ThisClass::onProcessStarted );
	connect( &process, &QProcess::readyReadStandardOutput, this, &ThisClass::readProcessOutput );
	connect( &process, QOverload< int, QProcess::ExitStatus >::of( &QProcess::finished ), this, &ThisClass::onProcessFinished );
	connect( &process, &QProcess::errorOccurred, this, &ThisClass::onErrorOccurred );

	setOwnStatus( ProcessStatus::Starting );
	return true;
}

bool ProcessOutputWindow::issueStart()
{
	// Start asynchronously and let the signals drive the rest. The monotonic timer starts before
	// start() so that a synchronous FailedToStart is still represented by an outcome.
	durationTimer.start();

	QPointer< ThisClass > self( this );
	process.start();

	// A completed() receiver may have deleted the dialog synchronously. Do not touch members then.
	if (!self)
		return false;

	// QProcess can emit errorOccurred(FailedToStart) synchronously from start(). In that case the
	// terminal outcome has already been published; do not enter any event loop.
	return !completionEmitted;
}

ProcessStatus ProcessOutputWindow::runProcess(
	const QString & executable, const QStringList & arguments, const QString & workingDir, const EnvVars & envVars
){
	logDebug( u"runProcess" ) << executable;

	// Legacy modal API: keep the old behavior, including modal error dialogs and a nested event loop.
	if (!prepareLaunch( executable, arguments, workingDir, envVars, true ))
		return ownStatus;

	if (!issueStart())
		return ownStatus;

	// When the error occurs early and the signal is sent from within process.start(), Qt's
	// done()/reject() does not initiate closing a dialog that is not yet in exec(). We already
	// returned above in that case, so there is no event loop to enter.
	this->exec();

	return ownStatus;
}

bool ProcessOutputWindow::startProcess(
	const QString & executable, const QStringList & arguments, const QString & workingDir, const EnvVars & envVars
){
	logDebug( u"startProcess" ) << executable;

	if (!prepareLaunch( executable, arguments, workingDir, envVars, false ))
		return false;

	// Show the viewer first, then issue the launch. If start() fails synchronously, the window is
	// already visible with the failure status and the caller has received completed().
	show();

	return issueStart();
}

void ProcessOutputWindow::requestStop()
{
	if (isProcessActive() && process.state() != QProcess::NotRunning)
	{
		setOwnStatus( ProcessStatus::ShuttingDown );
		logDebug() << "    terminating process";
		process.terminate();
	}
}

bool startDetachedProcess(
	const QString & executable, const QStringList & arguments, const QString & workingDir, const EnvVars & envVars
){
	QProcess process;

	QString executableName = fs::getFileNameFromPath( executable );

	process.setProgram( executable );
	process.setArguments( arguments );
	process.setWorkingDirectory( workingDir );

	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	for (const auto & envVar : envVars)
	{
		env.insert( envVar.name, envVar.value );
	}
	process.setProcessEnvironment( env );

	bool success = process.startDetached();
	if (!success)
	{
		::reportRuntimeError( nullptr, "Process start error", "Failed to start \""%executableName%"\" ("%process.errorString()%")" );
	}

	return success;
}

void ProcessOutputWindow::onProcessStarted()
{
	logDebug( u"processStarted" );

	if (completionEmitted)
		return;

	processWasStarted = true;
	setOwnStatus( ProcessStatus::Running );

	QPointer< ThisClass > self( this );
	emit started();
	// If a receiver deleted the dialog, do not touch members after this point.
	if (!self)
		return;
}

void ProcessOutputWindow::readProcessOutput()
{
	QByteArray output = process.readAllStandardOutput();
	if constexpr (IS_WINDOWS)
	{
		output.replace( "\r\n", "\n" );
	}

	// If there are still CRs, the process probably wants to return the cursor to the start of the line to overwrite it.
	// In that case everytime we encounter CR, we need to move the cursor to the beginning of the current line manually.
	const QList< QByteArray > parts = output.split('\r');

	QTextCursor cursor = ui->textEdit->textCursor();

	const QByteArray & beforeCR = parts[0];
	cursor.insertText( QString::fromLatin1( beforeCR ) );

	for (int i = 1; i < parts.count(); ++i)
	{
		const QByteArray & afterCR = parts[i];
		// Of course in fucking Qt the override mode doesn't work so we have to select and delete the old text manually.
		cursor.movePosition( QTextCursor::StartOfLine, QTextCursor::KeepAnchor );
		cursor.removeSelectedText();
		cursor.insertText( QString::fromLatin1( afterCR ) );
	}

	ui->textEdit->setTextCursor( cursor );
}

void ProcessOutputWindow::onKeyPressed( int key, uint8_t modifiers )
{
	// Sometimes the process can print something like "Press 'Q' to quit",
	// so we need to forward key presses to the process to allow the user control.
	if (modifiers == 0 && key > 0 && key <= CHAR_MAX)
	{
		char ch = char( key );
		process.write( &ch, 1 );
	}
}

bool ProcessOutputWindow::finishLaunch(
	ProcessStatus status, int exitCode, QProcess::ExitStatus exitStatus
){
	if (!launchAttempted || completionEmitted)
		return true;

	completionEmitted = true;

	ProcessOutcome result;
	result.status = status;
	result.started = processWasStarted;
	result.hasExit = status == ProcessStatus::Finished
	              || status == ProcessStatus::ExitedWithError
	              || status == ProcessStatus::Crashed
	              || status == ProcessStatus::Terminated
	              || status == ProcessStatus::Killed;
	result.exitCode = exitCode;
	result.exitStatus = exitStatus;
	result.durationMs = durationTimer.isValid() ? durationTimer.elapsed() : 0;
	result.finishedUtc = QDateTime::currentDateTimeUtc();
	result.errorString = errorString;
	result.countable = processWasStarted && result.hasExit
	                && result.durationMs >= countableThresholdMs;
	lastOutcome = result;

	// Publish before any close/done call so that consumers always observe the terminal state.
	QPointer< ThisClass > self( this );
	emit completed( lastOutcome );
	return !self.isNull();
}

void ProcessOutputWindow::onProcessFinished( int exitCode, QProcess::ExitStatus exitStatus )
{
	logDebug( u"processFinished" ) << exitCode << ", " << exitStatus;

	// This callback can be called even from destructor when destroying QProcess.
	// In that case, don't do anything and abort because our own data are already destroyed.
	if (ui == nullptr || completionEmitted)
		return;

	// Drain anything still buffered before the terminal status is published.
	readProcessOutput();

	ProcessStatus terminalStatus;
	if (ownStatus == ProcessStatus::ShuttingDown)  // user requested to terminate the process and now it finally shut down
	{
		terminalStatus = ProcessStatus::Terminated;
	}
	else if (ownStatus == ProcessStatus::Dying)    // user requested to kill the process and now it finally died
	{
		terminalStatus = ProcessStatus::Killed;
	}
	else if (ownStatus == ProcessStatus::UnknownErrorShtDn || ownStatus == ProcessStatus::UnknownError)
	{
		terminalStatus = ProcessStatus::UnknownError;
	}
	else if (exitStatus == QProcess::CrashExit)
	{
		terminalStatus = ProcessStatus::Crashed;
	}
	else if (exitCode != 0)
	{
		terminalStatus = ProcessStatus::ExitedWithError;
	}
	else
	{
		terminalStatus = ProcessStatus::Finished;
	}

	if (terminalStatus == ProcessStatus::Crashed && errorString.isEmpty())
		errorString = process.errorString();

	setOwnStatus( terminalStatus, terminalStatus == ProcessStatus::ExitedWithError ? QString::number( exitCode ) : QString() );

	if (terminalStatus == ProcessStatus::Crashed && modalErrors)
	{
		reportRuntimeError( "Program crashed", "\""%executableName%"\" has crashed." );
	}

	if (!finishLaunch( terminalStatus, exitCode, exitStatus ))
		return;

	if (terminalStatus == ProcessStatus::Terminated || terminalStatus == ProcessStatus::Killed
	    || terminalStatus == ProcessStatus::UnknownError)
	{
		closeDialog( QDialog::Rejected );
	}
	else if (terminalStatus == ProcessStatus::Finished && ui->closeOnSuccessChkBox->isChecked())
	{
		closeDialog( QDialog::Accepted );
	}
}


void ProcessOutputWindow::onErrorOccurred( QProcess::ProcessError error )
{
	logDebug( u"errorOccurred" ) << error;

	// This callback can be called even from destructor when destroying QProcess.
	// In that case, don't do anything and abort because our own data are already destroyed.
	if (ui == nullptr || completionEmitted)
		return;

	// When we kill the process, Qt consideres it crashed, so it calls this function.
	// But we don't want to report it as crashed because we essentially made it crash on purpose.
	if (ownStatus == ProcessStatus::Dying)
		return;

	errorString = process.errorString();

	auto failToStart = [ this ]( const char * title, const QString & message )
	{
		setOwnStatus( ProcessStatus::FailedToStart, errorString );
		if (modalErrors)
			reportRuntimeError( title, message );

		const bool alive = finishLaunch( ProcessStatus::FailedToStart, 0, QProcess::NormalExit );
		if (alive && modalErrors)
			closeDialog( QDialog::Accepted );
	};

	switch (error)
	{
		case QProcess::FailedToStart:
			failToStart( "Process start error",
				"Failed to start \""%executableName%"\" ("%process.errorString()%")" );
			break;
		case QProcess::Timedout:
			failToStart( "Process start timeout",
				"\""%executableName%"\" process has timed out while starting." );
			break;
		case QProcess::Crashed:
			// finished() follows and publishes the terminal outcome; just keep the detail for it.
			break;
		case QProcess::ReadError:
		case QProcess::WriteError:
		case QProcess::UnknownError:
			if (modalErrors)
			{
				if (error == QProcess::ReadError)
					reportRuntimeError( "Cannot read process output", "Failed to read output of the process." );
				else if (error == QProcess::WriteError)
					reportRuntimeError( "Cannot write to process input", "Failed to write to the process input." );
				else
					reportRuntimeError( "Unknown error", "Unknown error occured while executing command: "%process.errorString() );
			}

			if (process.state() == QProcess::NotRunning)
			{
				setOwnStatus( ProcessStatus::UnknownError, errorString );
				const bool alive = finishLaunch( ProcessStatus::UnknownError, 0, QProcess::NormalExit );
				if (alive)
					closeDialog( QDialog::Accepted );
			}
			else
			{
				// Keep the Kill button available while the process reacts to terminate().
				setOwnStatus( ProcessStatus::UnknownErrorShtDn, errorString );
				logDebug() << "    terminating process";
				process.terminate();  // wait for the process to quit, then close dialog
			}
			break;
		default:
			if (modalErrors)
				reportRuntimeError( "Unknown error", "Unknown error occured while executing command: "%process.errorString() );

			if (process.state() == QProcess::NotRunning)
			{
				setOwnStatus( ProcessStatus::UnknownError, errorString );
				const bool alive = finishLaunch( ProcessStatus::UnknownError, 0, QProcess::NormalExit );
				if (alive)
					closeDialog( QDialog::Accepted );
			}
			else
			{
				setOwnStatus( ProcessStatus::UnknownErrorShtDn, errorString );
				logDebug() << "    terminating process";
				process.terminate();  // wait for the process to quit, then close dialog
			}
			break;
	}
}

void ProcessOutputWindow::onAbortClicked( bool )
{
	logDebug( u"onAbortClicked" ).noquote() << abortBtn->text();

	if (process.state() != QProcess::NotRunning)
	{
		if (abortBtn->text() == terminateBtnText)
		{
			// Attempt to quit the process in a polite way (give it a chance to save data, release resources, ...).
			// This should lead to processFinished() being called soon. If it doesn't, this button will transform
			// into a Kill button, which will then kill the process the hard way.
			setOwnStatus( ProcessStatus::ShuttingDown );
			logDebug() << "    terminating process";
			process.terminate();
		}
		else
		{
			// If the process doesn't listen to terminate signals, we can kill it the hard way.
			setOwnStatus( ProcessStatus::Dying );
			logDebug() << "    killing process";
			process.kill();
		}
	}
	else
	{
		closeDialog( QDialog::Rejected );
	}
}

void ProcessOutputWindow::closeDialog( int resultCode )
{
	logDebug() << "    closeDialog: " << resultCode;

	// Never let an accidental path close the viewer while the child is still alive.
	if (isProcessActive())
	{
		logDebug() << "    refusing to close while the process is active";
		return;
	}

	this->done( resultCode );
}

void ProcessOutputWindow::closeEvent( QCloseEvent * event )
{
	if (isProcessActive())
	{
		// The Close button is disabled while running, but the window manager close action is not.
		// Keep the viewer alive; the user can still use Terminate/Kill to end the process first.
		logDebug() << "    refusing closeEvent while the process is active";
		event->ignore();
		return;
	}

	QDialog::closeEvent( event );
}

void ProcessOutputWindow::reject()
{
	if (isProcessActive())
	{
		// Escape or another reject path must not dismiss a running viewer either.
		logDebug() << "    refusing reject while the process is active";
		return;
	}

	QDialog::reject();
}

void ProcessOutputWindow::onDialogClosed( int resultCode )
{
	logDebug( u"onDialogClosed" ) << resultCode;

	closeOnSuccessChecked = ui->closeOnSuccessChkBox->isChecked();
}
