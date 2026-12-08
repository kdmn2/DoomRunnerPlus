//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: QtCore-only async child-process supervisor for one game session
//======================================================================================================================
//
// This module is intentionally header-only and depends only on QtCore, so the
// game-session entrypoint and its tests can share the exact same supervisor
// without adding another compiled unit to DoomRunner.pro.
//
//
// Integration model
// -----------------
//   QCoreApplication app(argc, argv);
//   GameSession::Config cfg;
//   cfg.program       = "/usr/bin/foo";
//   cfg.arguments     = { "--bar" };
//   cfg.sessionDir    = app.arguments().at(1);  // fresh, private per-session dir
//   GameSession::Supervisor session( cfg );
//   session.setFinishedCallback( [&]( const GameSession::Status & st ){ ... app.quit(); } );
//   if (!session.start()) { /* pre-flight failure, see Status::errorString */ }
//   return app.exec();
//
// The program and its arguments are passed in memory by the caller; nothing is
// ever loaded or executed from a file on disk by this module. The program is
// started directly through QProcess (no shell), so no shell quoting or
// command-injection surface exists here.
//
//
// Status file
// -----------
// While running, the supervisor periodically replaces `<sessionDir>/status.json`
// atomically (QSaveFile, temp file + rename; never a torn read) with a JSON
// document describing the current state. Exactly three states exist:
//
//   "running"        the process has been started (or is being started) and has not exited yet
//   "finished"       the process exited or was killed; exit status/code are recorded
//   "failedToStart"  QProcess could not start the program at all
//
// The document contains: schema version, state, session directory, pid,
// stop-requested flag, start/finish timestamps (UTC, ISO-8601 with ms),
// monotonic elapsed seconds, exit status/code, the "countable" flag (see
// below), and a bounded tail of the merged stdout+stderr.
//
// The executable path and its arguments are deliberately NOT serialized: they
// may contain user credentials (e.g. authentication tokens passed on the game
// command line). They exist only in the in-memory Config for the duration of
// the session. Nothing in the session directory is ever read back as an
// executable or argv: a helper is never asked to execute what a status (or any
// other "receipt") file says.
//
// The status document is bounded: the merged output is capped to
// Config::outputLimitBytes bytes of captured raw output (the tail is kept, the
// front is dropped). The cap counts raw bytes, not decoded QString code units,
// so multibyte text and bytes split across reads cannot exceed it. The raw tail
// is decoded only after it has been bounded, so a multibyte sequence split
// across two reads is still reassembled correctly.
//
// The serialized document never exceeds maxStatusDocumentBytes (1 MiB), which
// is the launcher's detached-status read cap. JSON escaping (for example a
// control byte becoming \uXXXX, six bytes) can inflate the serialized form, so
// the effective output cap is reduced when necessary to keep the document
// within that reader cap. QSaveFile guarantees readers only ever see a complete
// old or complete new document, never a partial write.
//
//
// "Countable" sessions
// --------------------
// A session is eligible for play history when it started, actually exited
// (a normal nonzero exit or a crash counts too) and ran for at least
// Config::quickExitThresholdMs (5 s by default). A quick exit (e.g. a launcher
// that closes immediately) and a failed start are never counted. The parent
// decides what to record; this module only reports the flag.
//
//
// Direct-child limitation
// -----------------------
// Only the directly spawned process is supervised, signalled and reported.
// This module does not create a process group, session or job object, so any
// processes the game spawns (forks, helper daemons, launcher wrappers that
// detach) survive a stop request and are not represented in the status file.
// The recorded exit code is that of the direct child; if the direct child is a
// wrapper that exits early while its own child keeps running, that early exit
// (and thus a quick exit) is what gets reported.
//
//
// Hidden helper entrypoint
// ------------------------
// The application binary acts as its own session helper when it is started as:
//
//     DoomRunner --run-game-session <absolute-private-session-dir> <program> [args...]
//
// main() detects this before constructing QApplication, then runs only a
// QCoreApplication and a Supervisor from this module. Each piece is a separate
// argv element and is passed directly to QProcess; no shell is involved. The
// helper inherits the environment and the working directory it was started
// with (the launcher sets the latter on the helper process to the engine's
// directory). The session directory is only an output location: the helper
// never reads a program or argv from it.
//
// Helper exit codes (see also `helperExit*` below):
//   0  the child reached a terminal status (Finished), whatever its exit code
//      or crash status; the parent reads status.json and decides attribution
//   2  bad invocation/receipt or an unusable session directory (pre-flight)
//   3  QProcess could not start the child at all (FailedToStart)
//
// The launcher side should build its argv with makeHelperArguments() and run
// this executable with QProcess (program = QCoreApplication::applicationFilePath,
// arguments = makeHelperArguments(...), workingDirectory = engine dir), with the
// normal environment inherited.
//
//======================================================================================================================

#ifndef GAME_SESSION_INCLUDED
#define GAME_SESSION_INCLUDED


#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QProcess>
#include <QSaveFile>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

#ifdef Q_OS_UNIX
# include <sys/stat.h>
# include <unistd.h>
#endif


namespace GameSession {


/// Version of the on-disk status document layout.
constexpr int statusSchemaVersion = 1;

/// Name of the status document inside the session directory.
constexpr const char statusFileName [] = "status.json";

/// Default cap of the captured merged-output tail, in bytes of child output.
constexpr int defaultOutputLimitBytes = 64 * 1024;

/// Hard upper bound of the serialized status document.
/**
  * The launcher reads at most this many bytes of status.json before parsing it.
  * The writer keeps the document within this bound even when output is full of
  * JSON-escaped control characters or invalid bytes, so a reader always sees a
  * complete document rather than a truncated one.
  */
constexpr int maxStatusDocumentBytes = 1024 * 1024;

/// Largest output cap that still fits within maxStatusDocumentBytes.
/**
  * A single raw output byte can occupy up to six bytes in the serialized JSON
  * (an ASCII control byte is written as \uXXXX). Reserve headroom for the rest
  * of the document so the worst case stays within the reader cap.
  */
constexpr int maxOutputLimitBytes = ( maxStatusDocumentBytes - 16 * 1024 ) / 6;

/// Sessions shorter than this are considered quick exits and are not counted.
constexpr int defaultQuickExitThresholdMs = 5000;

/// How often the "running" status document is refreshed. 0 disables periodic refresh.
constexpr int defaultStatusFlushIntervalMs = 1000;

/// Hidden command-line switch that makes this executable act as a session helper.
constexpr const char helperFlag [] = "--run-game-session";

/// Helper exit codes; see the "Hidden helper entrypoint" section above.
constexpr int helperExitCompleted = 0;      ///< child reached a terminal status (Finished)
constexpr int helperExitUsage = 2;          ///< bad invocation/receipt or pre-flight failure
constexpr int helperExitFailedToStart = 3;  ///< QProcess could not start the child


/// One parsed helper invocation. The program and arguments are only ever kept
/// in memory and are handed directly to QProcess (never loaded from a file).
struct HelperInvocation
{
	QString sessionDir;    ///< absolute, private, fresh per-session directory
	QString program;       ///< executable path/name (no shell)
	QStringList arguments; ///< argv passed to the executable verbatim
};

/// True when `arguments` (argv without argv[0]) is a `--run-game-session` invocation.
inline bool isHelperInvocation( const QStringList & arguments )
{
	return !arguments.isEmpty() && arguments.first() == QLatin1String( helperFlag );
}

/// Parses `arguments` (argv without argv[0]) into a HelperInvocation.
/**
  * Accepts exactly:
  *   --run-game-session <absolute-private-session-dir> <program> [args...]
  *
  * Returns false and sets *error (when non-null) for a missing/relative session
  * directory, a missing program, or a missing flag. The arguments are otherwise
  * preserved verbatim, including any engine flags or non-ASCII text.
  */
inline bool parseHelperArguments( const QStringList & arguments, HelperInvocation & invocation, QString * error = nullptr )
{
	auto fail = [error]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	if (!isHelperInvocation( arguments ))
		return fail( QStringLiteral( "not a game-session helper invocation" ) );
	if (arguments.size() < 3)
		return fail( QStringLiteral( "usage: %1 <absolute-private-session-dir> <program> [args...]" )
		             .arg( QString::fromLatin1( helperFlag ) ) );

	const QString sessionDir = arguments.at( 1 );
	const QString program = arguments.at( 2 );
	if (sessionDir.isEmpty())
		return fail( QStringLiteral( "the session directory must not be empty" ) );
	if (!QDir::isAbsolutePath( sessionDir ))
		return fail( QStringLiteral( "the session directory must be an absolute path: %1" ).arg( sessionDir ) );
	if (program.isEmpty())
		return fail( QStringLiteral( "the program must not be empty" ) );

	invocation.sessionDir = sessionDir;
	invocation.program = program;
	invocation.arguments = arguments.mid( 3 );
	return true;
}

/// Builds the argv (without argv[0]) that spawns this executable as a helper.
inline QStringList makeHelperArguments( const QString & sessionDir, const QString & program,
                                        const QStringList & arguments = QStringList() )
{
	QStringList result;
	result.reserve( arguments.size() + 3 );
	result << QString::fromLatin1( helperFlag ) << sessionDir << program << arguments;
	return result;
}


/// State of the supervised session. These are the only three states that exist.
enum class State
{
	Running,
	Finished,
	FailedToStart
};

/// Stable string key of a state, as written into the status document.
inline const char * stateKey( State state )
{
	switch (state)
	{
		case State::Running:       return "running";
		case State::Finished:      return "finished";
		case State::FailedToStart: return "failedToStart";
	}
	return "failedToStart";
}

/// Parses a state key; returns false and leaves `state` untouched when unknown.
inline bool stateFromKey( const QString & key, State & state )
{
	if (key == QLatin1String( "running" ))       { state = State::Running;       return true; }
	if (key == QLatin1String( "finished" ))      { state = State::Finished;      return true; }
	if (key == QLatin1String( "failedToStart" )) { state = State::FailedToStart; return true; }
	return false;
}


/// Snapshot of a supervised session, also serialized into `<sessionDir>/status.json`.
struct Status
{
	State state = State::FailedToStart;

	QString sessionDir;        ///< directory holding the status document (not the child's cwd)
	QString errorString;       ///< why the process failed to start, or last QProcess error

	qint64 pid = 0;            ///< pid of the direct child, 0 until it has started
	bool started = false;      ///< true once QProcess reported the child as started
	bool stopRequested = false;///< true if requestStop() was called

	QDateTime startUtc;        ///< wall-clock start, UTC (informational only)
	QDateTime finishUtc;       ///< wall-clock finish, UTC; invalid while running
	double elapsedSeconds = 0; ///< monotonic elapsed time; never decreases

	bool hasExit = false;      ///< true once the exit status and code are meaningful
	QProcess::ExitStatus exitStatus = QProcess::NormalExit;
	int exitCode = 0;

	bool countable = false;    ///< true for a started session that exited after the quick-exit threshold

	int quickExitThresholdMs = defaultQuickExitThresholdMs;
	int outputLimitBytes = defaultOutputLimitBytes;
	bool outputTruncated = false;
	QString outputTail;        ///< bounded tail of merged stdout+stderr, decoded from the bounded raw bytes

	/// True while the child has not finished (nor failed to start).
	bool isRunning() const { return state == State::Running; }

	QJsonObject toJson() const;
};

/// Serializes one status snapshot into the status document layout.
inline QJsonObject Status::toJson() const
{
	QJsonObject obj;
	obj.insert( "schema", statusSchemaVersion );
	obj.insert( "state", QString::fromLatin1( stateKey( state ) ) );
	// program/arguments intentionally omitted: they may contain credentials.
	obj.insert( "sessionDir", sessionDir );
	obj.insert( "errorString", errorString );
	obj.insert( "pid", pid > 0 ? QJsonValue( static_cast< double >( pid ) ) : QJsonValue() );
	obj.insert( "started", started );
	obj.insert( "stopRequested", stopRequested );
	obj.insert( "startUtc", startUtc.isValid() ? QJsonValue( startUtc.toUTC().toString( Qt::ISODateWithMs ) ) : QJsonValue() );
	obj.insert( "finishUtc", finishUtc.isValid() ? QJsonValue( finishUtc.toUTC().toString( Qt::ISODateWithMs ) ) : QJsonValue() );
	obj.insert( "elapsedSeconds", elapsedSeconds );
	obj.insert( "quickExitThresholdMs", quickExitThresholdMs );
	obj.insert( "hasExit", hasExit );
	if (hasExit)
	{
		obj.insert( "exitStatus", exitStatus == QProcess::NormalExit ? QStringLiteral( "normal" ) : QStringLiteral( "crash" ) );
		obj.insert( "exitCode", exitCode );
	}
	else
	{
		obj.insert( "exitStatus", QJsonValue() );
		obj.insert( "exitCode", QJsonValue() );
	}
	obj.insert( "countable", countable );
	obj.insert( "outputLimitBytes", outputLimitBytes );
	obj.insert( "outputTruncated", outputTruncated );
	obj.insert( "outputTail", outputTail );
	return obj;
}

/// Parses a status document written by Status::toJson(). Returns false if it is not one.
inline bool statusFromJson( const QJsonObject & obj, Status & status )
{
	if (obj.value( "schema" ).toInt() != statusSchemaVersion)
		return false;
	if (!stateFromKey( obj.value( "state" ).toString(), status.state ))
		return false;

	status.sessionDir = obj.value( "sessionDir" ).toString();
	status.errorString = obj.value( "errorString" ).toString();
	status.pid = static_cast< qint64 >( obj.value( "pid" ).toDouble() );
	status.started = obj.value( "started" ).toBool();
	status.stopRequested = obj.value( "stopRequested" ).toBool();
	// Parsing keeps the absolute instant; toUTC() normalises the display zone to
	// UTC. This is available in Qt 5.15 and Qt 6, unlike QTimeZone::UTC (a Qt
	// 6.5+ initialization token that is not convertible to QTimeZone in Qt 5).
	status.startUtc = QDateTime::fromString( obj.value( "startUtc" ).toString(), Qt::ISODateWithMs ).toUTC();
	status.finishUtc = QDateTime::fromString( obj.value( "finishUtc" ).toString(), Qt::ISODateWithMs ).toUTC();
	status.elapsedSeconds = obj.value( "elapsedSeconds" ).toDouble();
	status.quickExitThresholdMs = obj.value( "quickExitThresholdMs" ).toInt( defaultQuickExitThresholdMs );
	status.hasExit = obj.value( "hasExit" ).toBool();
	status.exitStatus = obj.value( "exitStatus" ).toString() == QLatin1String( "crash" )
	                    ? QProcess::CrashExit : QProcess::NormalExit;
	status.exitCode = obj.value( "exitCode" ).toInt();
	status.countable = obj.value( "countable" ).toBool();
	status.outputLimitBytes = obj.value( "outputLimitBytes" ).toInt( defaultOutputLimitBytes );
	status.outputTruncated = obj.value( "outputTruncated" ).toBool();
	status.outputTail = obj.value( "outputTail" ).toString();
	return true;
}


/// Input to one supervised session. The caller owns the session directory.
struct Config
{
	QString program;           ///< executable path or name resolved by QProcess (no shell)
	QStringList arguments;     ///< arguments passed directly to the executable
	QString sessionDir;        ///< fresh, private (0700, owned) status-output directory

	// The child inherits the helper's environment and working directory; this
	// module never changes either of them.

	/// Maximum amount of merged stdout+stderr kept in the status tail (raw bytes).
	/**
	  * Values above maxOutputLimitBytes are clamped so the serialized document
	  * stays within maxStatusDocumentBytes even under worst-case JSON escaping.
	  */
	int outputLimitBytes = defaultOutputLimitBytes;

	/// Sessions that exit sooner than this are reported as non-countable.
	int quickExitThresholdMs = defaultQuickExitThresholdMs;

	/// Refresh period of the "running" status document; 0 means only on state changes.
	int statusFlushIntervalMs = defaultStatusFlushIntervalMs;
};


/// Asynchronous supervisor of one direct child process.
/**
  * Lives on the thread that owns the QCoreApplication event loop. The object
  * must outlive the child process; its destructor kills a still-running child
  * and waits for it briefly, so no zombie or QProcess warning is left behind.
  *
  * Callbacks are invoked from the event loop (and, for a synchronous start
  * failure, from within start()). A firing callback must not delete the
  * supervisor from inside the callback; use QTimer::singleShot or queued
  * connections if that is needed.
  */
class Supervisor : public QObject
{
 public:

	using StatusCallback = std::function< void ( const Status & status ) >;

	explicit Supervisor( Config config, QObject * parent = nullptr );
	virtual ~Supervisor() override;

	/// Called whenever the status snapshot changes or is refreshed.
	void setStatusCallback( StatusCallback callback ) { statusCallback = std::move( callback ); }

	/// Called exactly once when the session stops being running (finished or failed to start).
	void setFinishedCallback( StatusCallback callback ) { finishedCallback = std::move( callback ); }

	/// Starts the child asynchronously; returns false on a pre-flight failure or a repeated call.
	/**
	  * Pre-flight failures are: empty program, missing/unusable session
	  * directory, a session directory that is not private, or a session
	  * directory that already contains a status file. When the session
	  * directory itself is unusable the error is only available through
	  * Status::errorString; otherwise a "failedToStart" status document is
	  * written before returning false. The child is never started in that case.
	  */
	bool start();

	/// Requests a graceful stop; escalates to kill() after `graceMs` (0 = no escalation).
	void requestStop( int graceMs = 5000 );

	bool isRunning() const { return status_.state == State::Running; }

	const Status & status() const { return status_; }

	/// Path of the status document inside the session directory.
	QString statusPath() const { return QDir( config.sessionDir ).filePath( QString::fromLatin1( statusFileName ) ); }

	/// Last error encountered while writing the status document (empty if none).
	QString statusWriteError() const { return statusWriteError_; }

 private:

	void onStarted();
	void onReadyRead();
	void onFinished( int exitCode, QProcess::ExitStatus exitStatus );
	void onErrorOccurred( QProcess::ProcessError error );

	void appendOutput( const QByteArray & chunk );
	void updateElapsed();
	void flushStatus();
	void notifyStatusChanged();
	void notifyFinished();
	void failPreflight( const QString & error );

	bool prepareSessionDir( QString * error );

	Config config;
	QProcess process;
	QElapsedTimer clock;
	QTimer flushTimer;
	QTimer killTimer;
	Status status_;
	QByteArray outputTailBytes_;  ///< bounded raw tail; status_.outputTail is decoded from it
	QString statusWriteError_;
	bool dirReady = false;
	bool startIssued = false;
	bool finishedNotified = false;
	bool suppressCallbacks = false;

	StatusCallback statusCallback;
	StatusCallback finishedCallback;
};


inline Supervisor::Supervisor( Config config_, QObject * parent )
	: QObject( parent )
	, config( std::move( config_ ) )
	, status_()
{
	// One-shot timers and connections are set up once; a Supervisor starts at
	// most one child, so use a new instance for another session.
	flushTimer.setSingleShot( false );
	killTimer.setSingleShot( true );

	QObject::connect( &flushTimer, &QTimer::timeout, this, [this]()
	{
		if (status_.state == State::Running)
		{
			updateElapsed();
			flushStatus();
			notifyStatusChanged();
		}
		else
		{
			flushTimer.stop();
		}
	} );

	QObject::connect( &killTimer, &QTimer::timeout, this, [this]()
	{
		if (process.state() != QProcess::NotRunning)
		{
			process.kill();
		}
	} );

	QObject::connect( &process, &QProcess::started, this, [this](){ onStarted(); } );
	QObject::connect( &process, &QProcess::readyReadStandardOutput, this, [this](){ onReadyRead(); } );
	QObject::connect( &process, QOverload< int, QProcess::ExitStatus >::of( &QProcess::finished ),
	                  this, [this]( int exitCode, QProcess::ExitStatus exitStatus ){ onFinished( exitCode, exitStatus ); } );
	QObject::connect( &process, &QProcess::errorOccurred, this, [this]( QProcess::ProcessError error ){ onErrorOccurred( error ); } );
}

inline Supervisor::~Supervisor()
{
	// Callbacks may reference objects that are already being destroyed.
	suppressCallbacks = true;
	flushTimer.stop();
	killTimer.stop();

	if (process.state() != QProcess::NotRunning)
	{
		process.kill();
		process.waitForFinished( 3000 );  // delivers finished() synchronously when it works
	}

	if (dirReady)
	{
		if (status_.state == State::Running)
		{
			// The child did not react to the kill/graceful stop in time.
			updateElapsed();
			status_.state = State::Finished;
			status_.hasExit = false;
			status_.countable = false;
			status_.finishUtc = QDateTime::currentDateTimeUtc();
			status_.errorString = QStringLiteral( "supervisor destroyed while the process was still running" );
		}
		flushStatus();
	}
}

inline bool Supervisor::start()
{
	// One child per supervisor instance; never restart or clobber a finished status.
	if (startIssued)
		return false;

	status_ = Status();
	status_.sessionDir = config.sessionDir;
	const int requestedOutputLimit = config.outputLimitBytes > 0 ? config.outputLimitBytes : defaultOutputLimitBytes;
	status_.outputLimitBytes = qMin( requestedOutputLimit, maxOutputLimitBytes );
	status_.quickExitThresholdMs = config.quickExitThresholdMs >= 0 ? config.quickExitThresholdMs : defaultQuickExitThresholdMs;
	status_.startUtc = QDateTime::currentDateTimeUtc();
	outputTailBytes_.clear();
	dirReady = false;
	startIssued = true;
	finishedNotified = false;
	statusWriteError_.clear();

	QString dirError;
	if (!prepareSessionDir( &dirError ))
	{
		status_.state = State::FailedToStart;
		status_.errorString = dirError;
		notifyStatusChanged();
		notifyFinished();
		return false;
	}
	dirReady = true;

	if (config.program.isEmpty())
	{
		failPreflight( QStringLiteral( "no program specified" ) );
		return false;
	}

	process.setProcessChannelMode( QProcess::MergedChannels );
	// Environment and working directory are inherited from the helper process.
	// The launcher sets the helper's working directory to the engine's directory,
	// so the game sees the same cwd it would have gotten from a direct launch.
	process.setProcessEnvironment( QProcessEnvironment::systemEnvironment() );

	status_.state = State::Running;
	status_.startUtc = QDateTime::currentDateTimeUtc();
	clock.start();

	// Persist "running" before the process object tries to start it, so a reader
	// never sees a missing document for a session that exists.
	flushStatus();
	notifyStatusChanged();

	process.start( config.program, config.arguments );

	if (config.statusFlushIntervalMs > 0)
		flushTimer.start( config.statusFlushIntervalMs );

	return true;
}

inline void Supervisor::requestStop( int graceMs )
{
	if (process.state() == QProcess::NotRunning)
		return;

	status_.stopRequested = true;
	updateElapsed();

	if (graceMs > 0)
		killTimer.start( graceMs );

	process.terminate();
	flushStatus();
	notifyStatusChanged();
}

inline void Supervisor::onStarted()
{
	status_.started = true;
	status_.pid = process.processId();
	updateElapsed();
	flushStatus();
	notifyStatusChanged();
}

inline void Supervisor::onReadyRead()
{
	appendOutput( process.readAllStandardOutput() );
}

inline void Supervisor::onFinished( int exitCode, QProcess::ExitStatus exitStatus )
{
	appendOutput( process.readAllStandardOutput() );

	flushTimer.stop();
	killTimer.stop();

	if (status_.state != State::Running)
	{
		// A second notification (e.g. during destruction); keep the first result.
		return;
	}

	updateElapsed();
	status_.state = State::Finished;
	status_.hasExit = true;
	status_.exitStatus = exitStatus;
	status_.exitCode = exitCode;
	status_.finishUtc = QDateTime::currentDateTimeUtc();

	const bool quickExit = status_.elapsedSeconds * 1000.0 < static_cast< double >( status_.quickExitThresholdMs );
	// A nonzero exit or a crash after the threshold is a completed session, not
	// a failed launch: the parent decides what to record. Failed starts and
	// quick exits remain non-countable.
	status_.countable = status_.started && status_.hasExit && !quickExit;

	flushStatus();
	notifyStatusChanged();
	notifyFinished();
}

inline void Supervisor::onErrorOccurred( QProcess::ProcessError error )
{
	switch (error)
	{
		case QProcess::FailedToStart:
			flushTimer.stop();
			killTimer.stop();
			updateElapsed();
			status_.state = State::FailedToStart;
			status_.errorString = process.errorString();
			status_.hasExit = false;
			status_.countable = false;
			status_.finishUtc = QDateTime::currentDateTimeUtc();
			flushStatus();
			notifyStatusChanged();
			notifyFinished();
			break;

		case QProcess::Crashed:
			// finished() follows and records the crash exit status; just keep the detail.
			if (status_.errorString.isEmpty())
				status_.errorString = process.errorString();
			break;

		default:
			// Timeout/read/write errors do not end the session by themselves.
			status_.errorString = process.errorString();
			flushStatus();
			notifyStatusChanged();
			break;
	}
}

inline void Supervisor::appendOutput( const QByteArray & chunk )
{
	if (chunk.isEmpty())
		return;

	const int limit = status_.outputLimitBytes;
	if (limit <= 0)
		return;

	// The documented cap is a byte cap, so keep raw bytes rather than decoded
	// QString code units: a multibyte character can be several bytes but only
	// one or two code units, and decoding per chunk would corrupt a sequence
	// split across two reads.
	outputTailBytes_.append( chunk );
	if (outputTailBytes_.size() > limit)
	{
		outputTailBytes_.remove( 0, outputTailBytes_.size() - limit );
		status_.outputTruncated = true;
	}

	// Decode the whole retained buffer, not each chunk, so a split multibyte
	// sequence is reassembled. A sequence cut at the front by truncation
	// decodes to a replacement character, which is the expected bounded tail.
	status_.outputTail = QString::fromLocal8Bit( outputTailBytes_ );
}

inline void Supervisor::updateElapsed()
{
	if (!clock.isValid())
		return;

	// QElapsedTimer uses a monotonic clock, so this never jumps backwards.
	const double seconds = static_cast< double >( clock.nsecsElapsed() ) / 1e9;
	if (seconds > status_.elapsedSeconds)
		status_.elapsedSeconds = seconds;
}

inline void Supervisor::flushStatus()
{
	if (!dirReady)
		return;

	// Elapsed time is frozen once the session stops; only a running child grows it.
	if (status_.state == State::Running)
		updateElapsed();

	QSaveFile file( statusPath() );
	file.setDirectWriteFallback( false );  // require the atomic temp-file + rename path

	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
	{
		statusWriteError_ = file.errorString();
		return;
	}

	const QByteArray document = QJsonDocument( status_.toJson() ).toJson( QJsonDocument::Indented );
	if (file.write( document ) != document.size() || !file.commit())
	{
		statusWriteError_ = file.errorString();
		return;
	}

	statusWriteError_.clear();
}

inline void Supervisor::notifyStatusChanged()
{
	if (suppressCallbacks || !statusCallback)
		return;
	statusCallback( status_ );
}

inline void Supervisor::notifyFinished()
{
	if (suppressCallbacks || finishedNotified)
		return;
	finishedNotified = true;
	if (finishedCallback)
		finishedCallback( status_ );
}

inline void Supervisor::failPreflight( const QString & error )
{
	status_.state = State::FailedToStart;
	status_.errorString = error;
	status_.hasExit = false;
	status_.countable = false;
	status_.finishUtc = QDateTime::currentDateTimeUtc();
	flushStatus();
	notifyStatusChanged();
	notifyFinished();
}

inline bool Supervisor::prepareSessionDir( QString * error )
{
	if (config.sessionDir.isEmpty())
	{
		*error = QStringLiteral( "no session directory specified" );
		return false;
	}

	QFileInfo info( config.sessionDir );
	if (!info.exists())
	{
		if (!QDir().mkpath( config.sessionDir ))
		{
			*error = QStringLiteral( "cannot create session directory: %1" ).arg( config.sessionDir );
			return false;
		}
		QFile::setPermissions( config.sessionDir,
		                       QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner );
		info.refresh();
	}

	if (!info.isDir())
	{
		*error = QStringLiteral( "session path is not a directory: %1" ).arg( config.sessionDir );
		return false;
	}

#ifdef Q_OS_UNIX
	struct stat st;
	const QByteArray nativePath = QFile::encodeName( config.sessionDir );
	if (::stat( nativePath.constData(), &st ) != 0)
	{
		*error = QStringLiteral( "cannot stat session directory: %1" ).arg( config.sessionDir );
		return false;
	}
	if (!S_ISDIR( st.st_mode ))
	{
		*error = QStringLiteral( "session path is not a directory: %1" ).arg( config.sessionDir );
		return false;
	}
	if (st.st_uid != ::geteuid())
	{
		*error = QStringLiteral( "session directory is not owned by the current user: %1" ).arg( config.sessionDir );
		return false;
	}
	if ((st.st_mode & 077) != 0)
	{
		*error = QStringLiteral( "session directory is not private (expected mode 0700): %1" ).arg( config.sessionDir );
		return false;
	}
#endif

	if (QFileInfo::exists( statusPath() ))
	{
		*error = QStringLiteral( "session directory already contains a status file: %1" ).arg( statusPath() );
		return false;
	}

	return true;
}


} // namespace GameSession


#endif // GAME_SESSION_INCLUDED
