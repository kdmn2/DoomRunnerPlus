//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: QtCore-only tests for Sources/GameSession.hpp and its helper entrypoint contract
//
// Build and run:
//   ./Tests/GameSession/run_tests.sh
//
// The supervisor is header-only, so this test needs only QtCore. It reuses the
// checks from the disposable out-of-tree probe and adds the receipt/privacy and
// helper-argv contract checks required by the launcher integration.
//======================================================================================================================

#include "GameSession.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimer>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

using namespace GameSession;

namespace {

int failures = 0;

#define CHECK( condition ) \
	do \
	{ \
		if (!(condition)) \
		{ \
			std::fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
			++failures; \
		} \
	} while (false)

QByteArray fileBytes( const QString & path )
{
	QFile file( path );
	if (!file.open( QIODevice::ReadOnly ))
		return QByteArray();
	return file.readAll();
}

bool parseStatusFile( const QString & path, Status * out )
{
	const QByteArray bytes = fileBytes( path );
	QJsonParseError error;
	const QJsonDocument doc = QJsonDocument::fromJson( bytes, &error );
	if (error.error != QJsonParseError::NoError || !doc.isObject())
		return false;
	return out ? statusFromJson( doc.object(), *out ) : true;
}

// Runs the event loop until the session finishes (or the timeout expires).
bool runSession( Supervisor & session, int timeoutMs = 20000 )
{
	QEventLoop loop;
	bool finished = false;
	session.setFinishedCallback( [ & ]( const Status & ){ finished = true; loop.quit(); } );
	QTimer::singleShot( timeoutMs, &loop, [ & ](){ loop.quit(); } );
	if (session.isRunning())
		loop.exec();
	return finished;
}

bool makePrivateDir( QTemporaryDir & holder, QString * error )
{
	// QTemporaryDir is 0700 on Unix, which is exactly what the supervisor requires.
	if (!holder.isValid())
	{
		*error = QStringLiteral( "temporary directory is invalid" );
		return false;
	}
	return true;
}

// Writes bytes to stdout and flushes, so the supervisor sees each call as a
// separate read whenever the emitter pauses between calls.
void writeStdoutBytes( const QByteArray & bytes )
{
	if (!bytes.isEmpty())
		std::fwrite( bytes.constData(), 1, static_cast< std::size_t >( bytes.size() ), stdout );
	std::fflush( stdout );
}

// The test binary doubles as the child program for the output-cap tests. Using
// ourselves instead of a shell/printf keeps the emitted byte stream exact and
// independent of the host locale. Returns -1 when this is not an emitter
// invocation, otherwise the process exit code.
int runChildEmitter( int argc, char ** argv )
{
	if (argc < 3 || std::strcmp( argv[1], "--emit-child-output" ) != 0)
		return -1;

	const std::string mode( argv[2] );

	if (mode == "multibyte-cap")
	{
		QByteArray payload( "HEAD" );
		const QByteArray twoByte = QByteArray::fromHex( "c3a9" );  // U+00E9, two raw bytes
		for (int i = 0; i < 20000; ++i)
			payload += twoByte;
		payload += "TAIL-END\n\n";  // 10 bytes, so the retained window stays on a character boundary
		writeStdoutBytes( payload );
		return 0;
	}

	if (mode == "split-multibyte")
	{
		const QByteArray euro = QByteArray::fromHex( "e282ac" );  // U+20AC, three raw bytes
		writeStdoutBytes( QByteArray( "A" ) + euro.left( 1 ) );
		std::this_thread::sleep_for( std::chrono::milliseconds( 250 ) );
		writeStdoutBytes( euro.mid( 1 ) + "B\n" );
		return 0;
	}

	if (mode == "invalid-escapes")
	{
		QByteArray payload( "BEGIN\n" );
		for (int i = 0; i < 2000; ++i)
		{
			payload.append( '\x01' );  // control byte, serialized as \u0001
			payload.append( '\x80' );  // invalid UTF-8 continuation byte
			payload.append( '\xFF' );  // invalid UTF-8 byte
			payload.append( '\xC0' );  // invalid UTF-8 start byte
		}
		payload.append( '\0' );  // NUL, serialized as \u0000
		payload += "\"\\\n";     // quote, backslash and newline, all JSON-escaped
		payload += QByteArray::fromHex( "c3a9" );
		payload.append( "TAIL\0END\n", 9 );  // explicit length keeps the embedded NUL
		writeStdoutBytes( payload );
		return 0;
	}

	if (mode == "escape-heavy")
	{
		// Every byte is a JSON-escaped control character: six serialized bytes per
		// raw byte. Without a serialized-size bound this document would blow past
		// the launcher's one-megabyte read cap.
		QByteArray payload( 400000, '\x01' );
		payload += "TAIL-END\n";
		writeStdoutBytes( payload );
		return 0;
	}

	return 2;
}

void testHelperArgumentsContract()
{
	HelperInvocation invocation;
	QString error;

	const QStringList arguments = makeHelperArguments(
		QStringLiteral( "/tmp/private-session" ),
		QStringLiteral( "/usr/bin/engine" ),
		QStringList{ QStringLiteral( "-file" ), QStringLiteral( "wad with space.wad" ), QStringLiteral( "--unicode-ünïcode" ) } );

	CHECK( isHelperInvocation( arguments ) );
	CHECK( parseHelperArguments( arguments, invocation, &error ) );
	CHECK( error.isEmpty() );
	CHECK( invocation.sessionDir == QLatin1String( "/tmp/private-session" ) );
	CHECK( invocation.program == QLatin1String( "/usr/bin/engine" ) );
	CHECK( invocation.arguments.size() == 3 );
	CHECK( invocation.arguments.at( 0 ) == QLatin1String( "-file" ) );
	CHECK( invocation.arguments.at( 1 ) == QLatin1String( "wad with space.wad" ) );
	CHECK( invocation.arguments.at( 2 ) == QString::fromUtf8( "--unicode-ünïcode" ) );

	// A relative session directory is refused; the helper never guesses.
	CHECK( !parseHelperArguments( { QString::fromLatin1( helperFlag ), QStringLiteral( "relative/dir" ), QStringLiteral( "/bin/true" ) }, invocation, &error ) );
	CHECK( !error.isEmpty() );

	// Missing program and missing flag are refused.
	error.clear();
	CHECK( !parseHelperArguments( { QString::fromLatin1( helperFlag ), QStringLiteral( "/tmp/private" ) }, invocation, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( !parseHelperArguments( { QStringLiteral( "/tmp/private" ), QStringLiteral( "/bin/true" ) }, invocation, &error ) );

	if (failures == 0)
		std::printf( "ok helper argv contract (make/parse, relative-dir rejection)\n" );
}

void testNormalCompletion( const QString & program )
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	Config cfg;
	cfg.program = program;
	cfg.arguments = { "-c", "printf 'out-line\\n'; printf 'err-line\\n' >&2; sleep 6.3; exit 0" };
	cfg.sessionDir = dir.path();
	cfg.statusFlushIntervalMs = 100;

	Supervisor session( cfg );

	bool sawRunning = false;
	bool sawStarted = false;
	double lastElapsed = -1.0;
	bool monotonic = true;
	int badDocuments = 0;
	const QString statusPath = session.statusPath();

	session.setStatusCallback( [ & ]( const Status & st )
	{
		if (st.state == State::Running && st.started)
			sawStarted = true;
		if (!st.started)
			return;
		Status parsed;
		if (!parseStatusFile( statusPath, &parsed ) || parsed.state != st.state)
		{
			++badDocuments;
			return;
		}
		if (st.state == State::Running)
			sawRunning = true;
		if (parsed.elapsedSeconds + 1e-9 < lastElapsed)
			monotonic = false;
		lastElapsed = parsed.elapsedSeconds;
	} );

	CHECK( session.start() );
	CHECK( runSession( session ) );
	CHECK( !session.isRunning() );

	const Status & st = session.status();
	CHECK( st.state == State::Finished );
	CHECK( st.started );
	CHECK( st.hasExit );
	CHECK( st.exitStatus == QProcess::NormalExit );
	CHECK( st.exitCode == 0 );
	CHECK( st.countable );
	CHECK( st.elapsedSeconds >= 5.0 );
	CHECK( st.elapsedSeconds < 15.0 );
	CHECK( st.startUtc.isValid() );
	CHECK( st.finishUtc.isValid() );
	CHECK( st.finishUtc.timeSpec() == Qt::UTC );
	CHECK( !st.outputTruncated );
	CHECK( st.outputTail.contains( QLatin1String( "out-line" ) ) );
	CHECK( st.outputTail.contains( QLatin1String( "err-line" ) ) );
	CHECK( !st.stopRequested );
	CHECK( sawStarted );
	CHECK( sawRunning );
	CHECK( monotonic );
	CHECK( badDocuments == 0 );
	CHECK( session.statusWriteError().isEmpty() );

	Status fromDisk;
	CHECK( parseStatusFile( statusPath, &fromDisk ) );
	CHECK( fromDisk.state == State::Finished );
	CHECK( fromDisk.countable );
	CHECK( fromDisk.exitCode == 0 );
	CHECK( fromDisk.exitStatus == QProcess::NormalExit );
	CHECK( fromDisk.finishUtc.isValid() );
	CHECK( fromDisk.finishUtc.timeSpec() == Qt::UTC );
	CHECK( fromDisk.finishUtc.toSecsSinceEpoch() >= fromDisk.startUtc.toSecsSinceEpoch() );
	CHECK( fromDisk.outputTail == st.outputTail );

	// No temporary QSaveFile leftovers in the session directory.
	const QStringList leftovers = QDir( dir.path() ).entryList( QDir::Files | QDir::Hidden );
	CHECK( leftovers.size() == 1 );
	CHECK( leftovers.value( 0 ) == QLatin1String( "status.json" ) );

	if (failures == 0)
		std::printf( "ok normal completion: exit=0 elapsed=%.2fs countable=%d\n",
		             st.elapsedSeconds, int( st.countable ) );
}

void testQuickExit( const QString & program )
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	Config cfg;
	cfg.program = program;
	cfg.arguments = { "-c", "exit 0" };
	cfg.sessionDir = dir.path();

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session, 5000 ) );

	const Status & st = session.status();
	CHECK( st.state == State::Finished );
	CHECK( st.exitCode == 0 );
	CHECK( st.elapsedSeconds < 5.0 );
	CHECK( !st.countable );

	Status fromDisk;
	CHECK( parseStatusFile( session.statusPath(), &fromDisk ) );
	CHECK( fromDisk.state == State::Finished );
	CHECK( !fromDisk.countable );

	if (failures == 0)
		std::printf( "ok quick exit: elapsed=%.3fs countable=%d\n",
		             st.elapsedSeconds, int( st.countable ) );
}

void testNonzeroAfterThreshold( const QString & program )
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	Config cfg;
	cfg.program = program;
	cfg.arguments = { "-c", "sleep 0.4; exit 7" };
	cfg.sessionDir = dir.path();
	cfg.quickExitThresholdMs = 200;

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session, 5000 ) );

	const Status & st = session.status();
	CHECK( st.state == State::Finished );
	CHECK( st.started );
	CHECK( st.hasExit );
	CHECK( st.exitStatus == QProcess::NormalExit );
	CHECK( st.exitCode == 7 );
	// A nonzero exit after the threshold is a completed session, not a failed launch.
	CHECK( st.countable );

	if (failures == 0)
		std::printf( "ok nonzero after threshold: exit=7 countable=%d\n", int( st.countable ) );
}

void testFailedStart()
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	Config cfg;
	cfg.program = QStringLiteral( "/nonexistent/definitely-not-a-program" );
	cfg.sessionDir = dir.path();

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session, 5000 ) );

	const Status & st = session.status();
	CHECK( st.state == State::FailedToStart );
	CHECK( !st.started );
	CHECK( !st.countable );
	CHECK( !st.errorString.isEmpty() );
	CHECK( st.finishUtc.isValid() );
	CHECK( st.finishUtc.timeSpec() == Qt::UTC );
	CHECK( !st.isRunning() );

	Status fromDisk;
	CHECK( parseStatusFile( session.statusPath(), &fromDisk ) );
	CHECK( fromDisk.state == State::FailedToStart );
	CHECK( !fromDisk.countable );
	CHECK( fromDisk.hasExit == false );

	if (failures == 0)
		std::printf( "ok failed start: state=failedToStart countable=0\n" );
}

void testOutputBounding( const QString & program )
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	const int limit = 4096;

	Config cfg;
	cfg.program = program;
	cfg.arguments = { "-c", "seq 1 50000" };  // ~288 KB of merged output
	cfg.sessionDir = dir.path();
	cfg.outputLimitBytes = limit;

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session ) );

	const Status & st = session.status();
	CHECK( st.state == State::Finished );
	CHECK( st.outputTruncated );
	CHECK( st.outputTail.size() <= limit );
	CHECK( st.outputTail.endsWith( QLatin1String( "50000\n" ) ) );  // keeps the tail

	Status fromDisk;
	CHECK( parseStatusFile( session.statusPath(), &fromDisk ) );
	CHECK( fromDisk.outputTail.size() <= limit );

	const int documentBytes = fileBytes( session.statusPath() ).size();
	CHECK( documentBytes <= 3 * limit + 4096 );

	if (failures == 0)
		std::printf( "ok output bounding: tail=%lld bytes truncated=1 status=%lld bytes\n",
		             static_cast< long long >( st.outputTail.size() ), static_cast< long long >( documentBytes ) );
}

// Regression: the documented cap is a raw-byte cap. The old implementation
// capped QString code units after local decoding, so a tail of two-byte UTF-8
// characters could keep roughly twice the configured number of raw bytes.
void testRawByteOutputCap()
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	const int limit = 4096;

	Config cfg;
	cfg.program = QCoreApplication::applicationFilePath();
	cfg.arguments = { QStringLiteral( "--emit-child-output" ), QStringLiteral( "multibyte-cap" ) };
	cfg.sessionDir = dir.path();
	cfg.outputLimitBytes = limit;

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session ) );

	const Status & st = session.status();
	CHECK( st.state == State::Finished );
	CHECK( st.outputTruncated );
	CHECK( st.outputTail.size() <= limit );                 // decoded reader cap
	CHECK( st.outputTail.toUtf8().size() <= limit + 6 );    // true raw byte cap (was ~2x)
	CHECK( st.outputTail.toUtf8().size() >= limit - 8 );    // and it really keeps a full tail
	CHECK( st.outputTail.endsWith( QLatin1String( "TAIL-END\n\n" ) ) );
	CHECK( !st.outputTail.contains( QChar( 0xFFFD ) ) );    // no corruption from the raw boundary

	Status fromDisk;
	CHECK( parseStatusFile( session.statusPath(), &fromDisk ) );
	CHECK( fromDisk.outputTail == st.outputTail );

	const int documentBytes = fileBytes( session.statusPath() ).size();
	CHECK( documentBytes <= maxStatusDocumentBytes );

	if (failures == 0)
		std::printf( "ok raw byte output cap: qchars=%lld raw=%lld limit=%d truncated=1\n",
		             static_cast< long long >( st.outputTail.size() ),
		             static_cast< long long >( st.outputTail.toUtf8().size() ), limit );
}

// A multibyte sequence split across two reads must be reassembled before it is
// decoded. Decoding each chunk separately would leave replacement characters.
void testSplitMultibyteChunk()
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	Config cfg;
	cfg.program = QCoreApplication::applicationFilePath();
	cfg.arguments = { QStringLiteral( "--emit-child-output" ), QStringLiteral( "split-multibyte" ) };
	cfg.sessionDir = dir.path();
	cfg.outputLimitBytes = 4096;

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session ) );

	const Status & st = session.status();
	const QString expected = QString::fromUtf8( QByteArray::fromHex( "41e282ac420a" ) );  // A<euro>B\n
	CHECK( st.state == State::Finished );
	CHECK( !st.outputTruncated );
	CHECK( st.outputTail == expected );
	CHECK( !st.outputTail.contains( QChar( 0xFFFD ) ) );

	Status fromDisk;
	CHECK( parseStatusFile( session.statusPath(), &fromDisk ) );
	CHECK( fromDisk.outputTail == st.outputTail );

	if (failures == 0)
		std::printf( "ok split multibyte chunk reassembled: tail=%lld qchars\n",
		             static_cast< long long >( st.outputTail.size() ) );
}

// Invalid encoding and JSON-escaped bytes (control bytes, NUL, quotes,
// backslashes) must survive the bounded raw tail and the JSON round-trip.
void testInvalidBytesAndJsonEscapes()
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	const int limit = 4096;

	Config cfg;
	cfg.program = QCoreApplication::applicationFilePath();
	cfg.arguments = { QStringLiteral( "--emit-child-output" ), QStringLiteral( "invalid-escapes" ) };
	cfg.sessionDir = dir.path();
	cfg.outputLimitBytes = limit;

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session ) );

	const Status & st = session.status();
	CHECK( st.state == State::Finished );
	CHECK( st.outputTruncated );
	CHECK( st.outputTail.size() <= limit );               // decoded reader cap
	CHECK( st.outputTail.contains( QChar( 0x01 ) ) );     // JSON-escaped control byte
	CHECK( st.outputTail.contains( QChar( 0xFFFD ) ) );   // invalid bytes decoded to U+FFFD
	CHECK( st.outputTail.contains( QChar( 0 ) ) );        // embedded NUL survived JSON escaping
	CHECK( st.outputTail.endsWith( QLatin1String( "END\n" ) ) );

	Status fromDisk;
	CHECK( parseStatusFile( session.statusPath(), &fromDisk ) );
	CHECK( fromDisk.outputTail == st.outputTail );        // exact JSON round-trip

	const int documentBytes = fileBytes( session.statusPath() ).size();
	CHECK( documentBytes <= maxStatusDocumentBytes );
	CHECK( session.statusWriteError().isEmpty() );

	if (failures == 0)
		std::printf( "ok invalid bytes + JSON escapes: qchars=%lld document=%d bytes\n",
		             static_cast< long long >( st.outputTail.size() ), documentBytes );
}

// Worst-case JSON escaping (every raw byte is \u0001, six serialized bytes)
// must not push the document past the launcher's read cap, otherwise the
// reader would parse a truncated document and lose the terminal receipt.
void testJsonEscapingStaysWithinReaderCap()
{
	QTemporaryDir dir;
	QString error;
	if (!makePrivateDir( dir, &error )) { ++failures; return; }

	Config cfg;
	cfg.program = QCoreApplication::applicationFilePath();
	cfg.arguments = { QStringLiteral( "--emit-child-output" ), QStringLiteral( "escape-heavy" ) };
	cfg.sessionDir = dir.path();
	cfg.outputLimitBytes = maxStatusDocumentBytes;  // deliberately huge; must be clamped

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session ) );

	const Status & st = session.status();
	CHECK( st.state == State::Finished );
	CHECK( st.outputTruncated );
	CHECK( st.outputLimitBytes > 0 );
	CHECK( st.outputLimitBytes <= maxOutputLimitBytes );
	CHECK( st.outputTail.contains( QChar( 0x01 ) ) );

	const QByteArray document = fileBytes( session.statusPath() );
	CHECK( document.size() <= maxStatusDocumentBytes );

	// A reader that stops at the cap must still see a complete, parseable document.
	QFile file( session.statusPath() );
	CHECK( file.open( QIODevice::ReadOnly ) );
	const QByteArray capped = file.read( maxStatusDocumentBytes );
	QJsonParseError parseError;
	const QJsonDocument parsed = QJsonDocument::fromJson( capped, &parseError );
	CHECK( parseError.error == QJsonParseError::NoError );
	CHECK( parsed.isObject() );

	Status fromDisk;
	CHECK( statusFromJson( parsed.object(), fromDisk ) );
	CHECK( fromDisk.outputTail == st.outputTail );

	if (failures == 0)
		std::printf( "ok JSON escaping within reader cap: document=%lld bytes cap=%d\n",
		             static_cast< long long >( document.size() ), maxStatusDocumentBytes );
}

void testReceiptExcludesSecrets( const QString & shell )
{
	// The status document is the only persisted artifact. It must never contain
	// the executable path or its arguments, which may carry credentials.
	QTemporaryDir programDir;
	QTemporaryDir sessionDir;
	QString error;
	if (!makePrivateDir( sessionDir, &error )) { ++failures; return; }

	const QString secretProgram = programDir.filePath( QStringLiteral( "engine-s3cr3t-token" ) );
	CHECK( QFile::link( shell, secretProgram ) );

	const QString secretArgument = QStringLiteral( "--argument-s3cr3t-token" );

	Config cfg;
	cfg.program = secretProgram;
	cfg.arguments = { "-c", "exit 0", secretArgument };
	cfg.sessionDir = sessionDir.path();

	Supervisor session( cfg );
	CHECK( session.start() );
	CHECK( runSession( session, 5000 ) );
	CHECK( session.status().state == State::Finished );

	const QByteArray document = fileBytes( session.statusPath() );
	CHECK( !document.isEmpty() );
	CHECK( !document.contains( "s3cr3t" ) );
	CHECK( !session.status().errorString.contains( QLatin1String( "s3cr3t" ) ) );

	// Only the status document exists in the session directory.
	const QStringList leftovers = QDir( sessionDir.path() ).entryList( QDir::Files | QDir::Hidden );
	CHECK( leftovers.size() == 1 );
	CHECK( leftovers.value( 0 ) == QLatin1String( "status.json" ) );

	if (failures == 0)
		std::printf( "ok receipt excludes program/arguments (status.json has no secret)\n" );
}

} // namespace


int main( int argc, char ** argv )
{
	// When spawned by the supervisor as a child, emit a fixed byte stream and
	// exit without starting the test suite.
	const int emitterResult = runChildEmitter( argc, argv );
	if (emitterResult >= 0)
		return emitterResult;

	QCoreApplication app( argc, argv );

	testHelperArgumentsContract();
	testFailedStart();
	testQuickExit( "/bin/sh" );
	testNonzeroAfterThreshold( "/bin/sh" );
	testOutputBounding( "/bin/sh" );
	testRawByteOutputCap();
	testSplitMultibyteChunk();
	testInvalidBytesAndJsonEscapes();
	testJsonEscapingStaysWithinReaderCap();
	testReceiptExcludesSecrets( "/bin/sh" );
	testNormalCompletion( "/bin/sh" );

	if (failures != 0)
	{
		std::fprintf( stderr, "%d check(s) failed\n", failures );
		return 1;
	}

	std::printf( "all GameSession tests passed\n" );
	return 0;
}
