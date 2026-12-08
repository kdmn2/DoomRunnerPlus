//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: staging / no-replace publication tests for CacowardsStaging.hpp
//
// Uses only QtCore, so it can be built without the rest of DoomRunnerUI:
//   ./Tests/CacowardsDownload/run_qt_test.sh
//======================================================================================================================

#include "CacowardsStaging.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <cstdio>

#ifdef Q_OS_UNIX
# include <unistd.h>
#endif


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

using CacowardsStaging::CommitResult;
using CacowardsStaging::StagedArchive;

QByteArray sha256( const QByteArray & data )
{
	return QCryptographicHash::hash( data, QCryptographicHash::Sha256 );
}

QByteArray readFile( const QString & path )
{
	QFile file( path );
	if (!file.open( QIODevice::ReadOnly ))
		return QByteArray();
	return file.readAll();
}

bool writeFile( const QString & path, const QByteArray & data )
{
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
		return false;
	return file.write( data ) == data.size();
}

/// Names of the hidden staging files in `directory`.
QStringList stagingEntries( const QString & directory )
{
	return QDir( directory ).entryList( QStringList( ".cacowards-*" ),
		QDir::Files | QDir::Hidden | QDir::System );
}

/// A valid pinned transfer: exact bytes and digest must publish exactly those bytes.
void testValidPublishExactBytes()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );
	const QByteArray payload = QByteArrayLiteral("PK\x03\x04 verified archive payload \x00\x01\x02");
	const QByteArray expectedSha = sha256( payload );

	StagedArchive staged;
	QString error;
	CHECK( staged.begin( destination, payload.size(), error ) );
	CHECK( staged.isOpen() );

	// On Linux, QTemporaryFile may stay unnamed (O_TMPFILE) until its path is
	// requested.  No final file may exist either way; once the path is
	// materialized, it must be exactly one hidden staging file.
	CHECK( !QFileInfo::exists( destination ) );
	CHECK( stagingEntries( dir.path() ).size() <= 1 );
	const QString stagingPath = staged.stagingPath();
	CHECK( !stagingPath.isEmpty() );
	CHECK( QFileInfo( stagingPath ).isFile() );
	CHECK( stagingEntries( dir.path() ).size() == 1 );  // only the hidden staging file exists
	CHECK( QFileInfo( stagingPath ).fileName().startsWith( QLatin1String(".cacowards-") ) );
	CHECK( QFileInfo( stagingPath ).fileName() != QFileInfo( destination ).fileName() );

	// Stream in uneven chunks, like a network transfer would.
	CHECK( staged.write( payload.left( 5 ) ) );
	CHECK( staged.write( payload.mid( 5, 7 ) ) );
	CHECK( staged.write( payload.mid( 12 ) ) );
	CHECK( staged.bytesReceived() == payload.size() );
	CHECK( staged.sha256() == expectedSha );
	CHECK( !QFileInfo::exists( destination ) );

	CHECK( staged.commit( payload.size(), expectedSha, destination, error ) == CommitResult::Published );
	CHECK( error.isEmpty() );
	CHECK( QFileInfo( destination ).isFile() );
	CHECK( readFile( destination ) == payload );
	CHECK( !staged.isOpen() );
	CHECK( stagingEntries( dir.path() ).isEmpty() );    // staging file cleaned up

	// The published file is a complete regular file, not a link to a leftover stage.
	CHECK( !QFileInfo( destination ).isSymLink() );
}

/// A short transfer must not publish anything.
void testWrongSizeLeavesNoFinalFile()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );
	const QByteArray payload = QByteArrayLiteral("too short");

	StagedArchive staged;
	QString error;
	CHECK( staged.begin( destination, payload.size() + 10, error ) );
	CHECK( staged.write( payload ) );

	error.clear();
	CHECK( staged.commit( payload.size() + 1, sha256( payload ), destination, error ) == CommitResult::VerificationFailed );
	CHECK( error.contains( QLatin1String("size mismatch") ) );
	CHECK( !QFileInfo::exists( destination ) );
	CHECK( stagingEntries( dir.path() ).isEmpty() );
}

/// Correct size but a different digest must not publish anything.
void testWrongDigestLeavesNoFinalFile()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );
	const QByteArray payload = QByteArrayLiteral("payload with valid size");

	QByteArray wrongSha = sha256( payload );
	CHECK( wrongSha.size() == 32 );
	wrongSha[ 0 ] = char( wrongSha[ 0 ] ^ 0xFF );

	StagedArchive staged;
	QString error;
	CHECK( staged.begin( destination, payload.size(), error ) );
	CHECK( staged.write( payload ) );

	error.clear();
	CHECK( staged.commit( payload.size(), wrongSha, destination, error ) == CommitResult::VerificationFailed );
	CHECK( error.contains( QLatin1String("SHA-256 mismatch") ) );
	CHECK( !QFileInfo::exists( destination ) );
	CHECK( stagingEntries( dir.path() ).isEmpty() );
}

/// The hard cap is enforced, and a capped transfer can never be committed.
void testTransferCap()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );
	const QByteArray payload = QByteArrayLiteral("abcd");

	// Exactly reaching the cap is allowed.
	{
		StagedArchive staged;
		QString error;
		CHECK( staged.begin( destination, payload.size(), error ) );
		CHECK( staged.write( payload ) );
		CHECK( staged.bytesReceived() == payload.size() );
		CHECK( staged.commitUnverified( destination, error ) == CommitResult::Published );
		CHECK( readFile( destination ) == payload );
	}
	CHECK( QFile::remove( destination ) );

	// One byte past the cap fails; no final file may appear even if commit is called.
	{
		StagedArchive staged;
		QString error;
		CHECK( staged.begin( destination, payload.size(), error ) );
		CHECK( staged.write( payload ) );
		CHECK( !staged.write( QByteArrayLiteral("e") ) );
		CHECK( !staged.transferError().isEmpty() );
		CHECK( staged.bytesReceived() == payload.size() );  // rejected chunk was not written

		error.clear();
		CHECK( staged.commitUnverified( destination, error ) == CommitResult::VerificationFailed );
		CHECK( error == staged.transferError() );
		CHECK( !QFileInfo::exists( destination ) );
		CHECK( stagingEntries( dir.path() ).isEmpty() );
	}

	// A single oversized chunk is rejected before anything is written.
	{
		StagedArchive staged;
		QString error;
		CHECK( staged.begin( destination, 2, error ) );
		CHECK( !staged.write( QByteArrayLiteral("abc") ) );
		CHECK( staged.bytesReceived() == 0 );
		CHECK( !QFileInfo::exists( destination ) );
		CHECK( stagingEntries( dir.path() ).isEmpty() );
	}
}

/// discard() and failed commits always remove the staging file.
void testStageCleanup()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );

	StagedArchive staged;
	QString error;
	CHECK( staged.begin( destination, 100, error ) );
	CHECK( staged.write( QByteArrayLiteral("partial data") ) );

	// Before the staging path is materialized (Linux may use O_TMPFILE), there
	// may be no directory entry yet, but the final path must still be absent.
	CHECK( stagingEntries( dir.path() ).size() <= 1 );
	CHECK( !QFileInfo::exists( destination ) );

	// Materializing the path must expose exactly one hidden staging file, and
	// discard() must remove it without touching the destination.
	CHECK( !staged.stagingPath().isEmpty() );
	CHECK( stagingEntries( dir.path() ).size() == 1 );

	staged.discard();
	CHECK( !staged.isOpen() );
	CHECK( stagingEntries( dir.path() ).isEmpty() );
	CHECK( !QFileInfo::exists( destination ) );

	// Destructor after a partial write leaves nothing behind either.
	{
		StagedArchive scoped;
		CHECK( scoped.begin( destination, 100, error ) );
		CHECK( scoped.write( QByteArrayLiteral("still partial") ) );
	}
	CHECK( stagingEntries( dir.path() ).isEmpty() );
	CHECK( !QFileInfo::exists( destination ) );

	// The same holds when the staging path was materialized before destruction.
	{
		StagedArchive scoped;
		CHECK( scoped.begin( destination, 100, error ) );
		CHECK( scoped.write( QByteArrayLiteral("materialized partial") ) );
		CHECK( !scoped.stagingPath().isEmpty() );
		CHECK( stagingEntries( dir.path() ).size() == 1 );
	}
	CHECK( stagingEntries( dir.path() ).isEmpty() );
	CHECK( !QFileInfo::exists( destination ) );
}

/// An existing destination is never replaced, and the staging file is removed.
void testPreexistingDestinationRefused()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );
	const QByteArray original = QByteArrayLiteral("original user data");
	CHECK( writeFile( destination, original ) );

	const QByteArray payload = QByteArrayLiteral("new archive");

	StagedArchive staged;
	QString error;
	CHECK( staged.begin( destination, payload.size(), error ) );
	CHECK( staged.write( payload ) );

	error.clear();
	CHECK( staged.commit( payload.size(), sha256( payload ), destination, error ) == CommitResult::PublishFailed );
	CHECK( error.contains( QLatin1String("refusing to replace") ) );
	CHECK( readFile( destination ) == original );
	CHECK( stagingEntries( dir.path() ).isEmpty() );

	// The legacy (unverified) path must refuse just as firmly.
	StagedArchive legacy;
	CHECK( legacy.begin( destination, payload.size(), error ) );
	CHECK( legacy.write( payload ) );
	error.clear();
	CHECK( legacy.commitUnverified( destination, error ) == CommitResult::PublishFailed );
	CHECK( readFile( destination ) == original );
	CHECK( stagingEntries( dir.path() ).isEmpty() );
}

/// A symlink at the destination is refused even though it is not a regular file.
void testSymlinkDestinationRefused()
{
#ifdef Q_OS_UNIX
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString target = dir.filePath( QStringLiteral("target.zip") );
	const QByteArray targetData = QByteArrayLiteral("symlink target data");
	CHECK( writeFile( target, targetData ) );

	const QString link = dir.filePath( QStringLiteral("archive.zip") );
	CHECK( ::symlink( QFile::encodeName( target ).constData(), QFile::encodeName( link ).constData() ) == 0 );
	CHECK( QFileInfo( link ).isSymLink() );

	const QByteArray payload = QByteArrayLiteral("archive that must not win");
	StagedArchive staged;
	QString error;
	CHECK( staged.begin( link, payload.size(), error ) );
	CHECK( staged.write( payload ) );
	error.clear();
	CHECK( staged.commit( payload.size(), sha256( payload ), link, error ) == CommitResult::PublishFailed );
	CHECK( QFileInfo( link ).isSymLink() );
	CHECK( readFile( target ) == targetData );
	CHECK( stagingEntries( dir.path() ).isEmpty() );

	// A dangling symlink is also a destination that must not be replaced.
	const QString dangling = dir.filePath( QStringLiteral("dangling.zip") );
	CHECK( ::symlink( "no-such-target", QFile::encodeName( dangling ).constData() ) == 0 );
	CHECK( QFileInfo( dangling ).isSymLink() );

	StagedArchive danglingStaged;
	CHECK( danglingStaged.begin( dangling, payload.size(), error ) );
	CHECK( danglingStaged.write( payload ) );
	error.clear();
	CHECK( danglingStaged.commit( payload.size(), sha256( payload ), dangling, error ) == CommitResult::PublishFailed );
	CHECK( QFileInfo( dangling ).isSymLink() );
	CHECK( !QFileInfo::exists( dir.filePath( QStringLiteral("no-such-target") ) ) );
	CHECK( stagingEntries( dir.path() ).isEmpty() );
#else
	std::fprintf( stderr, "SKIP symlink test: not a POSIX platform\n" );
#endif
}

/// Interrupted transfers never leave a partial file at the final path.
void testNoPartialFinalFile()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );

	// A transfer that stops mid-stream and is verified against the wrong length
	// leaves the final path absent.
	StagedArchive staged;
	QString error;
	CHECK( staged.begin( destination, 1024, error ) );
	CHECK( staged.write( QByteArrayLiteral("first half, ") ) );
	CHECK( !QFileInfo::exists( destination ) );
	CHECK( staged.write( QByteArrayLiteral("second half") ) );
	CHECK( !QFileInfo::exists( destination ) );
	error.clear();
	CHECK( staged.commit( 1024, sha256( QByteArrayLiteral("unrelated") ), destination, error ) == CommitResult::VerificationFailed );
	CHECK( !QFileInfo::exists( destination ) );
	CHECK( stagingEntries( dir.path() ).isEmpty() );

	// The low-level publication primitive refuses an existing destination too,
	// so even a caller that bypasses the class cannot overwrite a file.
	const QString existing = dir.filePath( QStringLiteral("existing.zip") );
	const QByteArray existingData = QByteArrayLiteral("keep me");
	CHECK( writeFile( existing, existingData ) );
	const QString source = dir.filePath( QStringLiteral("source.zip") );
	CHECK( writeFile( source, QByteArrayLiteral("new") ) );
	error.clear();
	CHECK( !CacowardsStaging::publishNoReplace( source, existing, error ) );
	CHECK( !error.isEmpty() );
	CHECK( readFile( existing ) == existingData );
}

/// An empty legacy transfer is rejected, and nothing is published.
void testEmptyUnverifiedRejected()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString destination = dir.filePath( QStringLiteral("archive.zip") );
	StagedArchive staged;
	QString error;
	CHECK( staged.begin( destination, 16, error ) );
	CHECK( staged.commitUnverified( destination, error ) == CommitResult::VerificationFailed );
	CHECK( !QFileInfo::exists( destination ) );
	CHECK( stagingEntries( dir.path() ).isEmpty() );
}

} // namespace


int main( int argc, char ** argv )
{
	QCoreApplication application( argc, argv );

	testValidPublishExactBytes();
	testWrongSizeLeavesNoFinalFile();
	testWrongDigestLeavesNoFinalFile();
	testTransferCap();
	testStageCleanup();
	testPreexistingDestinationRefused();
	testSymlinkDestinationRefused();
	testNoPartialFinalFile();
	testEmptyUnverifiedRejected();

	if (failures != 0)
	{
		std::fprintf( stderr, "%d check(s) failed\n", failures );
		return 1;
	}
	std::printf( "All CacowardsDownload checks passed\n" );
	return 0;
}