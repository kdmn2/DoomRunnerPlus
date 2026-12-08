//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      Jan Broz (Youda008)
// Description:
//======================================================================================================================

#include "GameSession.hpp"
#include "MainWindow.hpp"
#include "MainWindowPtr.hpp"
#include "Themes.hpp"
#include "DoomFiles.hpp"
#include "Utils/StandardOutput.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QStringList>

#include <cstdio>

#ifdef Q_OS_WIN
# include <windows.h>
# include <shellapi.h>
# ifdef _MSC_VER
#  pragma comment(lib, "shell32.lib")
# endif
#endif

QMainWindow * qMainWindow = nullptr;


// Returns the process arguments as QStrings, preserving non-ASCII text.
// On Windows the CRT's narrow argv can be lossy, so the native wide command
// line is used instead; on POSIX the raw argv bytes are interpreted the same
// way Qt interprets them (local 8-bit).
static QStringList nativeCommandLineArguments( int argc, char * argv [] )
{
#ifdef Q_OS_WIN
	Q_UNUSED( argc );
	Q_UNUSED( argv );

	int wideArgc = 0;
	LPWSTR * wideArgv = ::CommandLineToArgvW( ::GetCommandLineW(), &wideArgc );
	if (wideArgv)
	{
		QStringList arguments;
		arguments.reserve( wideArgc );
		for (int i = 0; i < wideArgc; ++i)
			arguments.append( QString::fromWCharArray( wideArgv[ i ] ) );
		::LocalFree( wideArgv );
		return arguments;
	}
	// Fall through to the narrow argv only if the wide command line is unavailable.
#endif

	QStringList arguments;
	arguments.reserve( argc );
	for (int i = 0; i < argc; ++i)
		arguments.append( QString::fromLocal8Bit( argv[ i ] ) );
	return arguments;
}

// Runs one game session as a hidden helper process:
//
//   DoomRunner --run-game-session <absolute-private-session-dir> <program> [args...]
//
// The program and its arguments arrive only through the command line (never
// from the status/receipt file in the session directory) and are handed
// directly to QProcess. The helper stays alive until the child reaches a
// terminal status, then exits with one of GameSession::helperExit*.
static int runGameSessionHelper( const QStringList & rawArguments, char * programName )
{
	GameSession::HelperInvocation invocation;
	QString parseError;
	if (!GameSession::parseHelperArguments( rawArguments.mid( 1 ), invocation, &parseError ))
	{
		std::fprintf( stderr, "DoomRunner: %s\n", parseError.toLocal8Bit().constData() );
		return GameSession::helperExitUsage;
	}

	// Only the program name is given to Qt. Everything after it is engine argv
	// and must never be interpreted or stripped by QCoreApplication/QApplication.
	int qtArgc = 1;
	char * qtArgv [] = { programName, nullptr };
	QCoreApplication app( qtArgc, qtArgv );

	GameSession::Config config;
	config.program = invocation.program;
	config.arguments = invocation.arguments;
	config.sessionDir = invocation.sessionDir;

	GameSession::Supervisor session( config );

	bool terminal = false;
	int helperExitCode = GameSession::helperExitCompleted;
	session.setFinishedCallback( [ & ]( const GameSession::Status & status )
	{
		terminal = true;
		if (status.state == GameSession::State::FailedToStart)
			helperExitCode = GameSession::helperExitFailedToStart;
		app.quit();
	} );

	if (!session.start())
	{
		// start() returns false for a pre-flight failure (bad/again-used session
		// directory or an empty program). Nothing was executed.
		std::fprintf( stderr, "DoomRunner: cannot prepare game session: %s\n",
		              session.status().errorString.toLocal8Bit().constData() );
		return GameSession::helperExitUsage;
	}

	app.exec();

	if (!terminal)
	{
		// The event loop ended without a terminal status; be explicit instead of
		// pretending the session completed.
		return GameSession::helperExitFailedToStart;
	}

	return helperExitCode;
}

int main( int argc, char * argv [] )
{
	// The helper entrypoint has to be detected before QApplication is created so
	// that engine flags are not consumed by Qt and no GUI is initialized.
	const QStringList rawArguments = nativeCommandLineArguments( argc, argv );
	if (rawArguments.size() >= 2 && rawArguments.at( 1 ) == QLatin1String( GameSession::helperFlag ))
	{
		return runGameSessionHelper( rawArguments, argv[ 0 ] );
	}

	QApplication a( argc, argv );

	// All stored relative paths are relative to the directory of this application,
	// launching it from a different current working directory would break it.
	QDir::setCurrent( QApplication::applicationDirPath() );

	initStdStreams();

	themes::init();

	doom::initFileNameSuffixes();

	auto mainWindow = std::make_unique< MainWindow >();  // allocate dynamically to not consume too much stack
	qMainWindow = mainWindow.get();

	mainWindow->show();
	int exitCode = a.exec();

	return exitCode;
}
