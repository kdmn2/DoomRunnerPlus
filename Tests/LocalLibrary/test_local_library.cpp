//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: unit tests for the persistent LocalLibrary JSON store
//
// Uses only QtCore, so it can be built without the rest of DoomRunnerUI:
//   ./Tests/LocalLibrary/run_tests.sh
//======================================================================================================================

#include "LocalLibrary.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>
#include <QUuid>

#include <cstdio>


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

bool writeBytes( const QString & path, const QByteArray & bytes )
{
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
		return false;
	return file.write( bytes ) == bytes.size();
}

QByteArray readBytes( const QString & path )
{
	QFile file( path );
	if (!file.open( QIODevice::ReadOnly ))
		return {};
	return file.readAll();
}

bool createFile( const QString & path, const QByteArray & content = "test content" )
{
	return writeBytes( path, content );
}

QString makeStorePath( const QTemporaryDir & dir, const char * name = "local-library.json" )
{
	return dir.filePath( QString::fromLatin1( name ) );
}

/// Serializes a store exactly like LocalLibrary::writeSnapshot() does, so a fixture's byte count is meaningful.
QByteArray serializeStore( const QJsonObject & root )
{
	QByteArray bytes = QJsonDocument( root ).toJson( QJsonDocument::Indented );
	bytes.append( '\n' );
	return bytes;
}

/// Builds a valid store that ends up just below LocalLibrary::MaxStoreBytes.
/** The records carry the same fields that LocalLibrary::writeSnapshot() emits, so the bytes on disk stay close to
  * what a rewrite of the loaded snapshot would produce.  The last record is shortened so the total lands a small,
  * deterministic gap below the limit; a later legal edit that grows the store past the limit must be rejected. */
QByteArray buildNearLimitStore( const QString & fixtureDir, int & recordCount )
{
	constexpr qint64 TargetGap = 2048;
	constexpr int FillLength = 100000;   // well below the reader's 128 KiB description limit
	constexpr qint64 MaxAdjustable = 120000;

	QJsonObject root;
	root.insert( QStringLiteral("format"), QStringLiteral("doomrunnerplus-local-library") );
	root.insert( QStringLiteral("formatVersion"), 1 );
	root.insert( QStringLiteral("playedReceipts"), QJsonArray() );

	const qint64 baseSize = static_cast< qint64 >( serializeStore( root ).size() );

	const QString fill( FillLength, QLatin1Char( 'a' ) );
	auto makeRecord = [ & ]( int index, const QString & description )
	{
		QJsonObject record;
		record.insert( QStringLiteral("id"), QUuid::createUuid().toString( QUuid::WithoutBraces ) );
		record.insert( QStringLiteral("path"),
			QDir( fixtureDir ).filePath( QStringLiteral("%1.wad").arg( index ) ) );
		record.insert( QStringLiteral("missing"), false );
		record.insert( QStringLiteral("title"), QString() );
		record.insert( QStringLiteral("author"), QString() );
		record.insert( QStringLiteral("description"), description );
		record.insert( QStringLiteral("date"), QString() );
		record.insert( QStringLiteral("artwork"), QString() );
		record.insert( QStringLiteral("sourceTitle"), QString() );
		record.insert( QStringLiteral("sourceAuthor"), QString() );
		record.insert( QStringLiteral("sourceDescription"), QString() );
		record.insert( QStringLiteral("sourceDate"), QString() );
		record.insert( QStringLiteral("sourceArtwork"), QString() );
		record.insert( QStringLiteral("personalFields"), QJsonArray() );
		record.insert( QStringLiteral("collections"), QJsonArray() );
		record.insert( QStringLiteral("source"), QString() );
		record.insert( QStringLiteral("sourceId"), QString() );
		record.insert( QStringLiteral("elapsedSeconds"), 0 );
		record.insert( QStringLiteral("lastPlayed"), QString() );
		record.insert( QStringLiteral("importedAt"), QString() );
		record.insert( QStringLiteral("updatedAt"), QString() );
		return record;
	};

	// Measure the per-record cost from one full record, then size the array in one or two correction steps.
	QJsonArray single;
	single.append( makeRecord( 0, fill ) );
	root.insert( QStringLiteral("records"), single );
	const qint64 perRecord = static_cast< qint64 >( serializeStore( root ).size() ) - baseSize;
	root.remove( QStringLiteral("records") );

	int count = int( (LocalLibrary::MaxStoreBytes - TargetGap - baseSize) / perRecord );
	if (count < 2)
		count = 2;

	for ( int attempt = 0; attempt < 8; ++attempt )
	{
		QJsonArray records;
		for ( int i = 0; i < count; ++i )
			records.append( makeRecord( i, i + 1 == count ? QString() : fill ) );
		root.insert( QStringLiteral("records"), records );

		const qint64 size = static_cast< qint64 >( serializeStore( root ).size() );
		const qint64 needed = LocalLibrary::MaxStoreBytes - TargetGap - size;
		if (needed >= 0 && needed <= MaxAdjustable)
		{
			QJsonObject last = records.last().toObject();
			last.insert( QStringLiteral("description"),
				QString( int( needed ), QLatin1Char( 'a' ) ) );
			records.replace( records.size() - 1, last );
			root.insert( QStringLiteral("records"), records );
			recordCount = count;
			return serializeStore( root );
		}

		count += needed > 0 ? 1 : -1;
		if (count < 2)
			count = 2;
	}

	std::fprintf( stderr, "FAIL: could not size the near-limit fixture\n" );
	++failures;
	recordCount = 0;
	return {};
}

void testFreshLoadAndPersistence()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );
	CHECK( error.isEmpty() );
	CHECK( library.isLoaded() );
	CHECK( !library.isReadOnly() );
	CHECK( library.records().isEmpty() );
	CHECK( !QFileInfo::exists( storePath ) );

	const QString filePath = dir.filePath( "a.wad" );
	CHECK( createFile( filePath, "abc" ) );

	const QString id = library.importLocalPath( filePath, &error );
	CHECK( !id.isEmpty() );
	CHECK( error.isEmpty() );
	CHECK( LocalLibrary::isValidRecordId( id ) );

	const auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->id == id );
		CHECK( record->path == LocalLibrary::canonicalPath( filePath ) );
		CHECK( !record->missing );
		CHECK( record->fileSize == 3 );
		CHECK( !record->importedAt.isEmpty() );
		CHECK( !record->updatedAt.isEmpty() );
	}

	CHECK( QFileInfo::exists( storePath ) );

	// Persistence: a second instance reads the same record.
	LocalLibrary reloaded( storePath );
	CHECK( reloaded.load( &error ) );
	CHECK( error.isEmpty() );
	CHECK( reloaded.records().size() == 1 );
	const auto reloadedRecord = reloaded.recordById( id );
	CHECK( reloadedRecord.has_value() );
	if (reloadedRecord)
	{
		CHECK( reloadedRecord->path == record->path );
		CHECK( reloadedRecord->fileSize == 3 );
		CHECK( !reloadedRecord->missing );
	}
}

void testDedupByCanonicalPath()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString filePath = dir.filePath( "a.wad" );
	CHECK( createFile( filePath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	const QString firstId = library.importLocalPath( filePath, &error );
	CHECK( !firstId.isEmpty() );
	CHECK( library.records().size() == 1 );

	LocalLibrary::ImportInfo info;
	info.path = filePath;
	info.title = "Imported title";
	info.author = "Imported author";
	const QString secondId = library.importDownload( info, &error );
	CHECK( secondId == firstId );
	CHECK( library.records().size() == 1 );

	// A different spelling of the same absolute path must also de-duplicate.
	const QString equivalentPath = dir.path() + QStringLiteral("/sub/../a.wad");
	const QString thirdId = library.importLocalPath( equivalentPath, &error );
	CHECK( thirdId == firstId );
	CHECK( library.records().size() == 1 );

	const auto record = library.recordById( firstId );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->title == QStringLiteral("Imported title") );
		CHECK( record->author == QStringLiteral("Imported author") );
	}
}

void testPersonalMetadataSurvivesLaterImport()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString filePath = dir.filePath( "a.wad" );
	CHECK( createFile( filePath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	LocalLibrary::ImportInfo info;
	info.path = filePath;
	info.title = QStringLiteral("Source title 1");
	info.author = QStringLiteral("Source author 1");
	info.description = QStringLiteral("Source description 1");
	info.date = QStringLiteral("2020-01-01");
	info.artwork = QStringLiteral("art/one");
	info.collections = { QStringLiteral("cacowards"), QStringLiteral("favorites") };
	info.source = QStringLiteral("idgames");
	info.sourceId = QStringLiteral("42");

	const QString id = library.importDownload( info, &error );
	CHECK( !id.isEmpty() );

	LocalLibrary::MetadataPatch patch;
	patch.title = QStringLiteral("My title");
	patch.description = QStringLiteral("My description");
	patch.collections = QStringList{ QStringLiteral("favorites"), QStringLiteral("mine") };
	CHECK( library.updateMetadata( id, patch, &error ) );
	CHECK( error.isEmpty() );

	auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->title == QStringLiteral("My title") );
		CHECK( record->sourceTitle == QStringLiteral("Source title 1") );
		CHECK( record->author == QStringLiteral("Source author 1") );
		CHECK( record->description == QStringLiteral("My description") );
		CHECK( record->hasPersonalField( QStringLiteral("title") ) );
		CHECK( record->hasPersonalField( QStringLiteral("description") ) );
		CHECK( record->hasPersonalField( QStringLiteral("collections") ) );
		CHECK( !record->hasPersonalField( QStringLiteral("author") ) );
		CHECK( record->collections == QStringList({ QStringLiteral("favorites"), QStringLiteral("mine") }) );
	}

	// A later scan/download must update source metadata without touching personal text.
	info.title = QStringLiteral("Source title 2");
	info.author = QStringLiteral("Source author 2");
	info.collections = { QStringLiteral("cacowards"), QStringLiteral("new") };
	const QString secondId = library.importDownload( info, &error );
	CHECK( secondId == id );
	CHECK( library.records().size() == 1 );

	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->title == QStringLiteral("My title") );
		CHECK( record->sourceTitle == QStringLiteral("Source title 2") );
		CHECK( record->author == QStringLiteral("Source author 2") );
		CHECK( record->description == QStringLiteral("My description") );
		// "collections" is personal, so source tags are not merged back in.
		CHECK( record->collections == QStringList({ QStringLiteral("favorites"), QStringLiteral("mine") }) );
	}

	// And the personal state is persisted.
	LocalLibrary reloaded( storePath );
	CHECK( reloaded.load( &error ) );
	const auto reloadedRecord = reloaded.recordById( id );
	CHECK( reloadedRecord.has_value() );
	if (reloadedRecord)
	{
		CHECK( reloadedRecord->title == QStringLiteral("My title") );
		CHECK( reloadedRecord->hasPersonalField( QStringLiteral("title") ) );
	}
}

void testMovedRenamedAndMissing()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString oldPath = dir.filePath( "a.wad" );
	const QString newPath = dir.filePath( "renamed.wad" );
	CHECK( createFile( oldPath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	const QString id = library.importLocalPath( oldPath, &error );
	CHECK( !id.isEmpty() );

	LocalLibrary::MetadataPatch patch;
	patch.title = QStringLiteral("Keep me");
	CHECK( library.updateMetadata( id, patch, &error ) );

	CHECK( QFile::rename( oldPath, newPath ) );

	// The record is not deleted just because the file moved; it becomes explicitly missing.
	auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->missing );
		CHECK( record->fileSize == -1 );
	}
	CHECK( library.records().size() == 1 );

	// Explicit relink preserves identity and personal metadata.
	CHECK( library.relink( id, newPath, &error ) );
	CHECK( error.isEmpty() );
	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->id == id );
		CHECK( record->path == LocalLibrary::canonicalPath( newPath ) );
		CHECK( !record->missing );
		CHECK( record->title == QStringLiteral("Keep me") );
	}

	// Deleting the file marks it missing but never removes the record.
	CHECK( QFile::remove( newPath ) );
	library.refreshMissingStates();
	CHECK( library.records().size() == 1 );
	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->missing );

	LocalLibrary reloaded( storePath );
	CHECK( reloaded.load( &error ) );
	CHECK( reloaded.records().size() == 1 );
	const auto reloadedRecord = reloaded.recordById( id );
	CHECK( reloadedRecord.has_value() );
	if (reloadedRecord)
		CHECK( reloadedRecord->missing );

	// Relinking onto a path owned by another record is refused.
	const QString otherPath = dir.filePath( "other.wad" );
	CHECK( createFile( otherPath ) );
	const QString otherId = library.importLocalPath( otherPath, &error );
	CHECK( !otherId.isEmpty() );
	CHECK( !library.relink( id, otherPath, &error ) );
	CHECK( !error.isEmpty() );
	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->path == LocalLibrary::canonicalPath( newPath ) );
}

void testMoveFile()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString oldPath = dir.filePath( "a.wad" );
	const QString newPath = dir.filePath( "moved.wad" );
	CHECK( createFile( oldPath, "payload" ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	const QString id = library.importLocalPath( oldPath, &error );
	CHECK( !id.isEmpty() );

	LocalLibrary::MetadataPatch patch;
	patch.title = QStringLiteral("Moved title");
	CHECK( library.updateMetadata( id, patch, &error ) );

	CHECK( library.moveFile( id, newPath, &error ) );
	CHECK( error.isEmpty() );
	CHECK( !QFileInfo::exists( oldPath ) );
	CHECK( QFileInfo::exists( newPath ) );
	CHECK( readBytes( newPath ) == QByteArray( "payload" ) );

	auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->id == id );
		CHECK( record->path == LocalLibrary::canonicalPath( newPath ) );
		CHECK( !record->missing );
		CHECK( record->title == QStringLiteral("Moved title") );
	}

	// Refuse moving onto a path that belongs to another record.
	const QString otherPath = dir.filePath( "other.wad" );
	CHECK( createFile( otherPath ) );
	const QString otherId = library.importLocalPath( otherPath, &error );
	CHECK( !otherId.isEmpty() );
	CHECK( !library.moveFile( id, otherPath, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( QFileInfo::exists( newPath ) );
	CHECK( QFileInfo::exists( otherPath ) );

	// Refuse moving onto an unrelated existing file.
	const QString existingPath = dir.filePath( "existing.wad" );
	CHECK( createFile( existingPath ) );
	CHECK( !library.moveFile( id, existingPath, &error ) );
	CHECK( QFileInfo::exists( newPath ) );

	// Moving a missing source is refused; relink is the explicit fallback.
	CHECK( QFile::remove( newPath ) );
	CHECK( !library.moveFile( id, dir.filePath( "again.wad" ), &error ) );
	CHECK( !error.isEmpty() );
	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->missing );
}

void testSourceIdProvenanceAndPlayStats()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString firstPath = dir.filePath( "a.wad" );
	const QString secondPath = dir.filePath( "b.wad" );
	CHECK( createFile( firstPath ) );
	CHECK( createFile( secondPath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	LocalLibrary::ImportInfo info;
	info.path = firstPath;
	info.title = QStringLiteral("Title 1");
	info.source = QStringLiteral("idgames");
	info.sourceId = QStringLiteral("12345");

	const QString id = library.importDownload( info, &error );
	CHECK( !id.isEmpty() );

	// The same source id at a distinct live path is a separate local file, not a move.
	info.path = secondPath;
	info.title = QStringLiteral("Title 2");
	const QString secondId = library.importDownload( info, &error );
	CHECK( !secondId.isEmpty() );
	CHECK( secondId != id );
	CHECK( library.records().size() == 2 );

	auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->path == LocalLibrary::canonicalPath( firstPath ) );
		CHECK( record->source == QStringLiteral("idgames") );
		CHECK( record->sourceId == QStringLiteral("12345") );
		CHECK( record->title == QStringLiteral("Title 1") );
		CHECK( !record->missing );
	}

	const auto secondRecord = library.recordById( secondId );
	CHECK( secondRecord.has_value() );
	if (secondRecord)
	{
		CHECK( secondRecord->path == LocalLibrary::canonicalPath( secondPath ) );
		CHECK( secondRecord->sourceId == QStringLiteral("12345") );
		CHECK( secondRecord->title == QStringLiteral("Title 2") );
		CHECK( !secondRecord->missing );
	}

	// Re-importing the first path still de-duplicates by path and updates only that record.
	info.path = firstPath;
	info.title = QStringLiteral("Title 1b");
	const QString againId = library.importDownload( info, &error );
	CHECK( againId == id );
	CHECK( library.records().size() == 2 );

	CHECK( library.recordPlayed( id, 60, &error ) );
	CHECK( library.recordPlayed( id, 30, &error ) );
	CHECK( !library.recordPlayed( id, -1, &error ) );

	LocalLibrary reloaded( storePath );
	CHECK( reloaded.load( &error ) );
	CHECK( reloaded.records().size() == 2 );
	const auto reloadedRecord = reloaded.recordById( id );
	CHECK( reloadedRecord.has_value() );
	if (reloadedRecord)
	{
		CHECK( reloadedRecord->elapsedSeconds == 90 );
		CHECK( reloadedRecord->title == QStringLiteral("Title 1b") );
		CHECK( !reloadedRecord->lastPlayed.isEmpty() );
	}
}

void testSourceIdProvenanceKeepsDistinctRecords()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString firstPath = dir.filePath( "first.wad" );
	const QString secondPath = dir.filePath( "second.wad" );
	const QString movedPath = dir.filePath( "moved.wad" );
	const QString thirdPath = dir.filePath( "third.wad" );
	CHECK( createFile( firstPath, "first" ) );
	CHECK( createFile( secondPath, "second" ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	LocalLibrary::ImportInfo info;
	info.path = firstPath;
	info.title = QStringLiteral("First source title");
	info.author = QStringLiteral("First source author");
	info.source = QStringLiteral("idgames");
	info.sourceId = QStringLiteral("777");
	const QString firstId = library.importDownload( info, &error );
	CHECK( !firstId.isEmpty() );
	CHECK( error.isEmpty() );

	LocalLibrary::MetadataPatch patch;
	patch.title = QStringLiteral("First personal title");
	CHECK( library.updateMetadata( firstId, patch, &error ) );

	// A second download with the same source id but a distinct live path is a separate local file.
	info.path = secondPath;
	info.title = QStringLiteral("Second source title");
	info.author = QStringLiteral("Second source author");
	const QString secondId = library.importDownload( info, &error );
	CHECK( !secondId.isEmpty() );
	CHECK( secondId != firstId );
	CHECK( library.records().size() == 2 );

	// Both live paths remain listed under their own UUIDs.
	const auto firstByPath = library.recordByPath( firstPath );
	CHECK( firstByPath.has_value() );
	if (firstByPath)
	{
		CHECK( firstByPath->id == firstId );
		CHECK( !firstByPath->missing );
	}
	const auto secondByPath = library.recordByPath( secondPath );
	CHECK( secondByPath.has_value() );
	if (secondByPath)
	{
		CHECK( secondByPath->id == secondId );
		CHECK( !secondByPath->missing );
	}

	// Re-importing either path de-duplicates by path, preserves personal text and keeps the paths separate.
	info.path = firstPath;
	info.title = QStringLiteral("First source title v2");
	info.author = QStringLiteral("First source author v2");
	CHECK( library.importDownload( info, &error ) == firstId );
	info.path = secondPath;
	info.title = QStringLiteral("Second source title v2");
	info.author = QStringLiteral("Second source author");
	CHECK( library.importDownload( info, &error ) == secondId );
	CHECK( library.records().size() == 2 );

	// Restart: both records, their UUIDs and their metadata survive a reload with duplicate source ids.
	{
		LocalLibrary restarted( storePath );
		CHECK( restarted.load( &error ) );
		CHECK( error.isEmpty() );
		CHECK( restarted.records().size() == 2 );

		const auto firstRecord = restarted.recordById( firstId );
		CHECK( firstRecord.has_value() );
		if (firstRecord)
		{
			CHECK( firstRecord->path == LocalLibrary::canonicalPath( firstPath ) );
			CHECK( firstRecord->source == QStringLiteral("idgames") );
			CHECK( firstRecord->sourceId == QStringLiteral("777") );
			CHECK( firstRecord->title == QStringLiteral("First personal title") );
			CHECK( firstRecord->sourceTitle == QStringLiteral("First source title v2") );
			CHECK( firstRecord->author == QStringLiteral("First source author v2") );
			CHECK( firstRecord->hasPersonalField( QStringLiteral("title") ) );
		}

		const auto secondRecord = restarted.recordById( secondId );
		CHECK( secondRecord.has_value() );
		if (secondRecord)
		{
			CHECK( secondRecord->path == LocalLibrary::canonicalPath( secondPath ) );
			CHECK( secondRecord->sourceId == QStringLiteral("777") );
			CHECK( secondRecord->title == QStringLiteral("Second source title v2") );
			CHECK( secondRecord->author == QStringLiteral("Second source author") );
		}
	}

	// Deleting a file marks its record missing but never removes it.
	CHECK( QFile::remove( firstPath ) );
	library.refreshMissingStates();
	CHECK( library.records().size() == 2 );
	auto missingRecord = library.recordById( firstId );
	CHECK( missingRecord.has_value() );
	if (missingRecord)
	{
		CHECK( missingRecord->missing );
		CHECK( missingRecord->path == LocalLibrary::canonicalPath( firstPath ) );
		CHECK( missingRecord->title == QStringLiteral("First personal title") );
	}

	// The missing record also survives a restart; only an explicit relink recovers it.
	{
		LocalLibrary restartedMissing( storePath );
		CHECK( restartedMissing.load( &error ) );
		CHECK( restartedMissing.records().size() == 2 );
		const auto stillMissing = restartedMissing.recordById( firstId );
		CHECK( stillMissing.has_value() );
		if (stillMissing)
			CHECK( stillMissing->missing );
	}

	// A fresh download at yet another path with the same source id does not steal the missing record.
	CHECK( createFile( thirdPath, "third" ) );
	info.path = thirdPath;
	info.title = QStringLiteral("Third source title");
	info.author = QString();
	const QString thirdId = library.importDownload( info, &error );
	CHECK( !thirdId.isEmpty() );
	CHECK( thirdId != firstId );
	CHECK( thirdId != secondId );
	CHECK( library.records().size() == 3 );
	missingRecord = library.recordById( firstId );
	CHECK( missingRecord.has_value() );
	if (missingRecord)
	{
		CHECK( missingRecord->missing );
		CHECK( missingRecord->path == LocalLibrary::canonicalPath( firstPath ) );
	}

	// Explicit relink is the move recovery workflow: same id and personal metadata, now pointing at the file.
	CHECK( createFile( movedPath, "first moved" ) );
	CHECK( library.relink( firstId, movedPath, &error ) );
	CHECK( error.isEmpty() );
	const auto relinkedRecord = library.recordById( firstId );
	CHECK( relinkedRecord.has_value() );
	if (relinkedRecord)
	{
		CHECK( relinkedRecord->id == firstId );
		CHECK( relinkedRecord->path == LocalLibrary::canonicalPath( movedPath ) );
		CHECK( !relinkedRecord->missing );
		CHECK( relinkedRecord->title == QStringLiteral("First personal title") );
		CHECK( relinkedRecord->sourceId == QStringLiteral("777") );
	}
	CHECK( library.records().size() == 3 );

	// The relink is persisted and still does not disturb the other records.
	LocalLibrary reloaded( storePath );
	CHECK( reloaded.load( &error ) );
	CHECK( reloaded.records().size() == 3 );
	const auto reloadedFirst = reloaded.recordById( firstId );
	CHECK( reloadedFirst.has_value() );
	if (reloadedFirst)
	{
		CHECK( reloadedFirst->path == LocalLibrary::canonicalPath( movedPath ) );
		CHECK( !reloadedFirst->missing );
		CHECK( reloadedFirst->title == QStringLiteral("First personal title") );
	}
	CHECK( reloaded.recordById( secondId ).has_value() );
	CHECK( reloaded.recordById( thirdId ).has_value() );
}

void testCorruptAndUnsupportedPreserved()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString sourcePath = dir.filePath( "a.wad" );
	CHECK( createFile( sourcePath ) );

	// Corrupted JSON: loading fails and no mutation may overwrite the bytes.
	const QByteArray corrupt = "{ this is not valid JSON\n";
	CHECK( writeBytes( storePath, corrupt ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( !library.load( &error ) );
		CHECK( !error.isEmpty() );
		CHECK( library.isReadOnly() );
		CHECK( library.records().isEmpty() );

		const QString id = library.importLocalPath( sourcePath, &error );
		CHECK( id.isEmpty() );
		CHECK( !error.isEmpty() );
		CHECK( readBytes( storePath ) == corrupt );
	}

	// Unsupported format version: same read-only guarantee.
	const QByteArray unsupported = R"JSON({
		"format": "doomrunnerplus-local-library",
		"formatVersion": 2,
		"records": []
	})JSON";
	CHECK( writeBytes( storePath, unsupported ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( !library.load( &error ) );
		CHECK( library.isReadOnly() );
		const QString id = library.importLocalPath( sourcePath, &error );
		CHECK( id.isEmpty() );
		CHECK( readBytes( storePath ) == unsupported );
	}

	// Wrong root marker.
	const QByteArray wrongFormat = R"JSON({
		"format": "some-other-app",
		"formatVersion": 1,
		"records": []
	})JSON";
	CHECK( writeBytes( storePath, wrongFormat ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( !library.load( &error ) );
		CHECK( library.isReadOnly() );
		CHECK( readBytes( storePath ) == wrongFormat );
	}

	// Empty file is not a silently valid empty library.
	CHECK( writeBytes( storePath, QByteArray() ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( !library.load( &error ) );
		CHECK( library.isReadOnly() );
		CHECK( readBytes( storePath ).isEmpty() );
	}

	// Corrupting the file after a successful load must make the next mutation fail without writing.
	CHECK( QFile::remove( storePath ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( library.load( &error ) );  // empty store path is a valid empty library
		CHECK( library.importLocalPath( sourcePath, &error ).size() > 0 );

		const QByteArray lateCorruption = R"JSON({ "format": "doomrunnerplus-local-library", )JSON";
		CHECK( writeBytes( storePath, lateCorruption ) );
		const QString id = library.importLocalPath( sourcePath, &error );
		CHECK( id.isEmpty() );
		CHECK( library.isReadOnly() );
		CHECK( readBytes( storePath ) == lateCorruption );
	}

	// Duplicate paths inside one store are rejected as corruption.
	QJsonObject root;
	root.insert( QStringLiteral("format"), QStringLiteral("doomrunnerplus-local-library") );
	root.insert( QStringLiteral("formatVersion"), 1 );
	QJsonArray records;
	QJsonObject first;
	first.insert( QStringLiteral("id"), QStringLiteral("11111111-1111-1111-1111-111111111111") );
	first.insert( QStringLiteral("path"), LocalLibrary::canonicalPath( sourcePath ) );
	QJsonObject second = first;
	second.insert( QStringLiteral("id"), QStringLiteral("22222222-2222-2222-2222-222222222222") );
	records.append( first );
	records.append( second );
	root.insert( QStringLiteral("records"), records );
	const QByteArray duplicatePaths = QJsonDocument( root ).toJson();
	CHECK( writeBytes( storePath, duplicatePaths ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( !library.load( &error ) );
		CHECK( library.isReadOnly() );
		CHECK( readBytes( storePath ) == duplicatePaths );
	}
}

void testLocking()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString sourcePath = dir.filePath( "a.wad" );
	CHECK( createFile( sourcePath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	QLockFile heldLock( library.lockFilePath() );
	CHECK( heldLock.tryLock() );

	const QString blockedId = library.importLocalPath( sourcePath, &error );
	CHECK( blockedId.isEmpty() );
	CHECK( error.contains( QStringLiteral("lock"), Qt::CaseInsensitive ) );
	CHECK( !QFileInfo::exists( storePath ) );

	heldLock.unlock();
	CHECK( !heldLock.isLocked() );
	const QString id = library.importLocalPath( sourcePath, &error );
	CHECK( !id.isEmpty() );
	CHECK( QFileInfo::exists( storePath ) );
}

void testConcurrentInstancesDoNotLoseWrites()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString firstPath = dir.filePath( "a.wad" );
	const QString secondPath = dir.filePath( "b.wad" );
	CHECK( createFile( firstPath ) );
	CHECK( createFile( secondPath ) );

	LocalLibrary first( storePath );
	LocalLibrary second( storePath );
	QString error;
	CHECK( first.load( &error ) );
	CHECK( second.load( &error ) );
	CHECK( first.records().isEmpty() );
	CHECK( second.records().isEmpty() );

	// Both instances loaded the same empty snapshot.  The second write must reload the latest
	// content under its lock instead of overwriting the first instance's record.
	const QString firstId = first.importLocalPath( firstPath, &error );
	CHECK( !firstId.isEmpty() );
	const QString secondId = second.importLocalPath( secondPath, &error );
	CHECK( !secondId.isEmpty() );
	CHECK( secondId != firstId );

	CHECK( first.reload( &error ) );
	CHECK( first.records().size() == 2 );
	CHECK( first.recordById( firstId ).has_value() );
	CHECK( first.recordById( secondId ).has_value() );
	CHECK( second.records().size() == 2 );
}

void testWriteFailure()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// Use a regular file as the parent "directory" so creating the store must fail.
	const QString blockerPath = dir.filePath( "blocker" );
	CHECK( createFile( blockerPath, "not a directory" ) );
	const QString storePath = blockerPath + QStringLiteral( "/sub/local-library.json" );

	const QString sourcePath = dir.filePath( "a.wad" );
	CHECK( createFile( sourcePath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );
	CHECK( !QFileInfo::exists( storePath ) );

	const QString id = library.importLocalPath( sourcePath, &error );
	CHECK( id.isEmpty() );
	CHECK( !error.isEmpty() );
	CHECK( library.records().isEmpty() );
	CHECK( !library.isReadOnly() );  // an I/O failure is not a corrupted store
	CHECK( !QFileInfo::exists( storePath ) );
}

void testRecordPlayedOnceReplayAndRestart()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString filePath = dir.filePath( "a.wad" );
	CHECK( createFile( filePath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );
	const QString id = library.importLocalPath( filePath, &error );
	CHECK( !id.isEmpty() );

	const QString session = QStringLiteral("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee");
	const QDateTime firstFinish = QDateTime::fromString( QStringLiteral("2026-01-02T03:04:05Z"), Qt::ISODate );
	CHECK( firstFinish.isValid() );

	CHECK( library.recordPlayedOnce( session, id, 60, firstFinish, &error ) );
	CHECK( error.isEmpty() );

	auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->elapsedSeconds == 60 );
		CHECK( QDateTime::fromString( record->lastPlayed, Qt::ISODate ).toUTC() == firstFinish.toUTC() );
	}

	// Replaying the same receipt must be acknowledged but must not add time again.
	CHECK( library.recordPlayedOnce( session, id, 60, firstFinish, &error ) );
	CHECK( error.isEmpty() );
	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->elapsedSeconds == 60 );

	// A different receipt is a different session and is accepted.
	const QString secondSession = QStringLiteral("11111111-2222-3333-4444-555555555555");
	const QDateTime secondFinish = firstFinish.addSecs( 60 );
	CHECK( library.recordPlayedOnce( secondSession, id, 15, secondFinish, &error ) );
	CHECK( error.isEmpty() );
	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->elapsedSeconds == 75 );
		CHECK( QDateTime::fromString( record->lastPlayed, Qt::ISODate ).toUTC() == secondFinish.toUTC() );
	}

	// The receipt survives a process restart, so the same session cannot be counted twice.
	LocalLibrary restarted( storePath );
	CHECK( restarted.load( &error ) );
	CHECK( error.isEmpty() );
	CHECK( restarted.recordPlayedOnce( session, id, 60, firstFinish, &error ) );
	CHECK( error.isEmpty() );
	record = restarted.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->elapsedSeconds == 75 );

	// ... but a fresh receipt still works after the restart.
	const QString thirdSession = QStringLiteral("99999999-8888-7777-6666-555555555555");
	CHECK( restarted.recordPlayedOnce( thirdSession, id, 5, firstFinish.addSecs( 120 ), &error ) );
	CHECK( error.isEmpty() );
	record = restarted.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->elapsedSeconds == 80 );

	// Invalid receipts and invalid timestamps are rejected without writing.
	CHECK( !restarted.recordPlayedOnce( QStringLiteral("not-a-uuid"), id, 1, firstFinish, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( !restarted.recordPlayedOnce( secondSession, id, 1, QDateTime(), &error ) );
	CHECK( !error.isEmpty() );
	record = restarted.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->elapsedSeconds == 80 );
}

void testRecordPlayedOnceOutOfOrder()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString filePath = dir.filePath( "a.wad" );
	CHECK( createFile( filePath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );
	const QString id = library.importLocalPath( filePath, &error );
	CHECK( !id.isEmpty() );

	const QDateTime newer = QDateTime::fromString( QStringLiteral("2026-05-05T10:00:00Z"), Qt::ISODate );
	const QDateTime older = QDateTime::fromString( QStringLiteral("2026-05-05T09:00:00Z"), Qt::ISODate );
	CHECK( newer.isValid() );
	CHECK( older.isValid() );

	CHECK( library.recordPlayedOnce( QStringLiteral("aaaaaaaa-0000-0000-0000-000000000001"),
		id, 40, newer, &error ) );
	CHECK( error.isEmpty() );

	// A receipt that finishes earlier is still a distinct session: its time counts, but lastPlayed stays newer.
	CHECK( library.recordPlayedOnce( QStringLiteral("aaaaaaaa-0000-0000-0000-000000000002"),
		id, 25, older, &error ) );
	CHECK( error.isEmpty() );

	auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->elapsedSeconds == 65 );
		CHECK( QDateTime::fromString( record->lastPlayed, Qt::ISODate ).toUTC() == newer.toUTC() );
	}

	// A later receipt moves lastPlayed forward.
	const QDateTime newest = newer.addSecs( 3600 );
	CHECK( library.recordPlayedOnce( QStringLiteral("aaaaaaaa-0000-0000-0000-000000000003"),
		id, 10, newest, &error ) );
	CHECK( error.isEmpty() );
	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->elapsedSeconds == 75 );
		CHECK( QDateTime::fromString( record->lastPlayed, Qt::ISODate ).toUTC() == newest.toUTC() );
	}

	// Monotonic lastPlayed and the dedup state both survive a restart.
	LocalLibrary restarted( storePath );
	CHECK( restarted.load( &error ) );
	CHECK( restarted.recordPlayedOnce( QStringLiteral("aaaaaaaa-0000-0000-0000-000000000004"),
		id, 5, older.addSecs( -60 ), &error ) );
	CHECK( error.isEmpty() );
	record = restarted.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->elapsedSeconds == 80 );
		CHECK( QDateTime::fromString( record->lastPlayed, Qt::ISODate ).toUTC() == newest.toUTC() );
	}
}

void testRecordPlayedOnceConcurrentWriters()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString filePath = dir.filePath( "a.wad" );
	CHECK( createFile( filePath ) );

	LocalLibrary first( storePath );
	LocalLibrary second( storePath );
	QString error;
	CHECK( first.load( &error ) );
	CHECK( second.load( &error ) );

	const QString id = first.importLocalPath( filePath, &error );
	CHECK( !id.isEmpty() );
	CHECK( second.reload( &error ) );

	const QString session = QStringLiteral("bbbbbbbb-0000-0000-0000-000000000001");
	const QDateTime when = QDateTime::fromString( QStringLiteral("2026-06-06T12:00:00Z"), Qt::ISODate );

	// Both instances try to record the same session; the second one reloads under the lock and sees the receipt.
	CHECK( first.recordPlayedOnce( session, id, 30, when, &error ) );
	CHECK( error.isEmpty() );
	CHECK( second.recordPlayedOnce( session, id, 30, when, &error ) );
	CHECK( error.isEmpty() );

	CHECK( first.reload( &error ) );
	auto record = first.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->elapsedSeconds == 30 );

	// Distinct sessions written by different instances must all be counted.
	CHECK( first.recordPlayedOnce( QStringLiteral("bbbbbbbb-0000-0000-0000-000000000002"),
		id, 20, when.addSecs( 60 ), &error ) );
	CHECK( error.isEmpty() );
	CHECK( second.recordPlayedOnce( QStringLiteral("bbbbbbbb-0000-0000-0000-000000000003"),
		id, 10, when.addSecs( 120 ), &error ) );
	CHECK( error.isEmpty() );

	CHECK( first.reload( &error ) );
	record = first.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->elapsedSeconds == 60 );

	CHECK( second.reload( &error ) );
	record = second.recordById( id );
	CHECK( record.has_value() );
	if (record)
		CHECK( record->elapsedSeconds == 60 );
}

void testPlayedReceiptsCorruption()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString sourcePath = dir.filePath( "a.wad" );
	CHECK( createFile( sourcePath ) );

	const QString recordId = QStringLiteral("11111111-1111-1111-1111-111111111111");
	const QString session = QStringLiteral("22222222-2222-2222-2222-222222222222");
	const QDateTime when = QDateTime::fromString( QStringLiteral("2026-07-07T08:09:10Z"), Qt::ISODate );

	auto storeJson = [ & ]( bool withReceipts, const QJsonValue & receipts )
	{
		QJsonObject root;
		root.insert( QStringLiteral("format"), QStringLiteral("doomrunnerplus-local-library") );
		root.insert( QStringLiteral("formatVersion"), 1 );
		QJsonArray records;
		QJsonObject record;
		record.insert( QStringLiteral("id"), recordId );
		record.insert( QStringLiteral("path"), LocalLibrary::canonicalPath( sourcePath ) );
		records.append( record );
		root.insert( QStringLiteral("records"), records );
		if (withReceipts)
			root.insert( QStringLiteral("playedReceipts"), receipts );
		return QJsonDocument( root ).toJson();
	};

	// A v1 store without the receipts field is valid; the field is created by the first accepted receipt.
	const QByteArray withoutReceipts = storeJson( false, QJsonValue() );
	CHECK( writeBytes( storePath, withoutReceipts ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( library.load( &error ) );
		CHECK( error.isEmpty() );
		CHECK( library.recordPlayedOnce( session, recordId, 7, when, &error ) );
		CHECK( error.isEmpty() );

		LocalLibrary reloaded( storePath );
		CHECK( reloaded.load( &error ) );
		CHECK( reloaded.recordPlayedOnce( session, recordId, 7, when, &error ) );
		CHECK( error.isEmpty() );
		const auto record = reloaded.recordById( recordId );
		CHECK( record.has_value() );
		if (record)
			CHECK( record->elapsedSeconds == 7 );
	}

	// Each malformed field must make the store read-only without rewriting the bytes.
	const QJsonValue malformed [] = {
		QJsonValue( QStringLiteral("not an array") ),
		QJsonValue( QJsonObject() ),
		QJsonValue( QJsonArray{ 1 } ),
		QJsonValue( QJsonArray{ QStringLiteral("not-a-uuid") } ),
		QJsonValue( QJsonArray{ session, session } ),
	};
	for (const QJsonValue & receipts : malformed)
	{
		const QByteArray bytes = storeJson( true, receipts );
		CHECK( writeBytes( storePath, bytes ) );
		{
			LocalLibrary library( storePath );
			QString error;
			CHECK( !library.load( &error ) );
			CHECK( !error.isEmpty() );
			CHECK( library.isReadOnly() );
			CHECK( !library.recordPlayedOnce( QStringLiteral("33333333-3333-3333-3333-333333333333"),
				recordId, 1, when, &error ) );
			CHECK( !error.isEmpty() );
			CHECK( readBytes( storePath ) == bytes );
		}
	}
}

void testPlayedReceiptsCapacity()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString sourcePath = dir.filePath( "a.wad" );
	CHECK( createFile( sourcePath ) );

	const QString recordId = QStringLiteral("11111111-1111-1111-1111-111111111111");

	QJsonObject root;
	root.insert( QStringLiteral("format"), QStringLiteral("doomrunnerplus-local-library") );
	root.insert( QStringLiteral("formatVersion"), 1 );
	QJsonArray records;
	QJsonObject record;
	record.insert( QStringLiteral("id"), recordId );
	record.insert( QStringLiteral("path"), LocalLibrary::canonicalPath( sourcePath ) );
	records.append( record );
	root.insert( QStringLiteral("records"), records );

	QJsonArray receipts;
	for (int i = 0; i < LocalLibrary::MaxPlayedReceipts; ++i)
	{
		receipts.append( QUuid::createUuid().toString( QUuid::WithoutBraces ) );
	}
	root.insert( QStringLiteral("playedReceipts"), receipts );

	const QByteArray fullStore = QJsonDocument( root ).toJson();
	CHECK( fullStore.size() < LocalLibrary::MaxStoreBytes );
	CHECK( writeBytes( storePath, fullStore ) );

	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( library.load( &error ) );
		CHECK( error.isEmpty() );

		const QByteArray before = readBytes( storePath );
		const QString freshSession = QUuid::createUuid().toString( QUuid::WithoutBraces );
		CHECK( !library.recordPlayedOnce( freshSession, recordId, 10, QDateTime::currentDateTimeUtc(), &error ) );
		CHECK( !error.isEmpty() );
		CHECK( error.contains( QStringLiteral("maximum"), Qt::CaseInsensitive ) );
		CHECK( readBytes( storePath ) == before );  // nothing pruned and nothing written

		const auto stored = library.recordById( recordId );
		CHECK( stored.has_value() );
		if (stored)
			CHECK( stored->elapsedSeconds == 0 );
	}

	// A store that already exceeds the documented bound is malformed and must not be rewritten.
	receipts.append( QUuid::createUuid().toString( QUuid::WithoutBraces ) );
	root.insert( QStringLiteral("playedReceipts"), receipts );
	const QByteArray tooMany = QJsonDocument( root ).toJson();
	CHECK( writeBytes( storePath, tooMany ) );
	{
		LocalLibrary library( storePath );
		QString error;
		CHECK( !library.load( &error ) );
		CHECK( library.isReadOnly() );
		CHECK( readBytes( storePath ) == tooMany );
	}
}

void testWriteLimitKeepsStoreReadable()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir, "near-limit.json" );

	int recordCount = 0;
	const QByteArray fixture = buildNearLimitStore( dir.filePath( "fixture" ), recordCount );
	CHECK( recordCount >= 2 );
	CHECK( !fixture.isEmpty() );
	CHECK( static_cast< qint64 >( fixture.size() ) <= LocalLibrary::MaxStoreBytes );
	CHECK( static_cast< qint64 >( fixture.size() ) > LocalLibrary::MaxStoreBytes - 8192 );  // just below
	CHECK( writeBytes( storePath, fixture ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );
	CHECK( error.isEmpty() );
	CHECK( !library.isReadOnly() );
	CHECK( library.records().size() == recordCount );

	const QList< LocalLibrary::Record > loaded = library.records();
	CHECK( loaded.size() == recordCount );
	if (loaded.isEmpty())
		return;
	const QString id = loaded.first().id;

	// A small legal edit that still fits proves the near-limit store is genuinely writable.
	LocalLibrary::MetadataPatch smallPatch;
	smallPatch.title = QStringLiteral("x");
	CHECK( library.updateMetadata( id, smallPatch, &error ) );
	CHECK( error.isEmpty() );

	const QByteArray before = readBytes( storePath );
	CHECK( static_cast< qint64 >( before.size() ) <= LocalLibrary::MaxStoreBytes );
	CHECK( static_cast< qint64 >( before.size() ) > LocalLibrary::MaxStoreBytes - 8192 );

	// This edit is legal field-wise, but it would push the store past MaxStoreBytes and therefore past what
	// readSnapshot() accepts.  It must fail instead of writing a store that the next load would reject.
	LocalLibrary::MetadataPatch oversizedPatch;
	oversizedPatch.title = QString( 4096, QLatin1Char( 'b' ) );
	CHECK( !library.updateMetadata( id, oversizedPatch, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( error.contains( QStringLiteral("maximum"), Qt::CaseInsensitive )
		|| error.contains( QStringLiteral("too large"), Qt::CaseInsensitive ) );

	// The existing bytes must be untouched...
	CHECK( readBytes( storePath ) == before );

	// ...and so must the in-memory records.
	CHECK( library.records().size() == recordCount );
	const auto unchanged = library.recordById( id );
	CHECK( unchanged.has_value() );
	if (unchanged)
		CHECK( unchanged->title == QStringLiteral("x") );

	// The store is still a valid, writable store: reload succeeds and is not read-only.
	CHECK( library.reload( &error ) );
	CHECK( error.isEmpty() );
	CHECK( !library.isReadOnly() );
	CHECK( library.records().size() == recordCount );

	// An edit that shrinks the store still succeeds, so the guard only rejects over-limit writes.
	LocalLibrary::MetadataPatch shrinkPatch;
	shrinkPatch.description = QStringLiteral("short");
	CHECK( library.updateMetadata( id, shrinkPatch, &error ) );
	CHECK( error.isEmpty() );
	CHECK( readBytes( storePath ).size() < before.size() );

	CHECK( library.reload( &error ) );
	CHECK( error.isEmpty() );
	CHECK( !library.isReadOnly() );
	const auto shrunk = library.recordById( id );
	CHECK( shrunk.has_value() );
	if (shrunk)
		CHECK( shrunk->description == QStringLiteral("short") );
}

LocalLibrary::LocalImport makeBatchItem( const QString & path, const QString & title = QString() )
{
	LocalLibrary::LocalImport item;
	item.path = path;
	item.title = title;
	return item;
}

void testBatchLocalImportAddsDedupsAndPreservesMetadata()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString firstPath = dir.filePath( "a.wad" );
	const QString secondPath = dir.filePath( "b.wad" );
	const QString thirdPath = dir.filePath( "c.pk3" );
	CHECK( createFile( firstPath, "aaa" ) );
	CHECK( createFile( secondPath, "bbbb" ) );
	CHECK( createFile( thirdPath, "c" ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	// One batch importing three distinct files, with two duplicates.  The duplicates use both the same spelling
	// and a different spelling of the same absolute path.
	QList< LocalLibrary::LocalImport > batch = {
		makeBatchItem( firstPath, QStringLiteral("Alpha") ),
		makeBatchItem( secondPath, QStringLiteral("Beta") ),
		makeBatchItem( thirdPath, QStringLiteral("Gamma") ),
		makeBatchItem( firstPath, QStringLiteral("Alpha again") ),
		makeBatchItem( dir.path() + QStringLiteral("/sub/../b.wad"), QStringLiteral("Beta again") ),
	};

	CHECK( library.importLocalPaths( batch, QStringLiteral("cacowards-extracted"),
		QStringList{ QStringLiteral("Cacowards"), QStringLiteral("Downloaded") }, &error ) );
	CHECK( error.isEmpty() );
	CHECK( library.records().size() == 3 );

	const auto firstRecord = library.recordByPath( firstPath );
	CHECK( firstRecord.has_value() );
	QString firstId;
	if (firstRecord)
	{
		firstId = firstRecord->id;
		CHECK( LocalLibrary::isValidRecordId( firstId ) );
		CHECK( firstRecord->title == QStringLiteral("Alpha again") );
		CHECK( firstRecord->source == QStringLiteral("cacowards-extracted") );
		CHECK( firstRecord->sourceId.isEmpty() );
		CHECK( firstRecord->collections
			== QStringList({ QStringLiteral("Cacowards"), QStringLiteral("Downloaded") }) );
		CHECK( !firstRecord->missing );
		CHECK( firstRecord->fileSize == 3 );
	}

	const auto secondRecord = library.recordByPath( secondPath );
	CHECK( secondRecord.has_value() );
	if (secondRecord)
	{
		CHECK( secondRecord->id != firstId );
		CHECK( secondRecord->title == QStringLiteral("Beta again") );
		CHECK( secondRecord->fileSize == 4 );
	}

	const auto thirdRecord = library.recordByPath( thirdPath );
	CHECK( thirdRecord.has_value() );
	if (thirdRecord)
	{
		CHECK( thirdRecord->title == QStringLiteral("Gamma") );
		CHECK( thirdRecord->fileSize == 1 );
	}

	// A user edit becomes personal and must survive a later batch and a restart.
	LocalLibrary::MetadataPatch patch;
	patch.title = QStringLiteral("My Alpha");
	patch.description = QStringLiteral("My description");
	CHECK( library.updateMetadata( firstId, patch, &error ) );
	CHECK( error.isEmpty() );

	LocalLibrary reloaded( storePath );
	CHECK( reloaded.load( &error ) );
	CHECK( reloaded.records().size() == 3 );

	QList< LocalLibrary::LocalImport > secondBatch = {
		makeBatchItem( firstPath, QStringLiteral("Source title 2") ),
		makeBatchItem( secondPath, QStringLiteral("Beta") ),
		makeBatchItem( thirdPath, QStringLiteral("Gamma") ),
	};
	CHECK( reloaded.importLocalPaths( secondBatch, QStringLiteral("cacowards-extracted"),
		QStringList{ QStringLiteral("Cacowards"), QStringLiteral("Downloaded") }, &error ) );
	CHECK( error.isEmpty() );
	CHECK( reloaded.records().size() == 3 );

	const auto reloadedFirst = reloaded.recordByPath( firstPath );
	CHECK( reloadedFirst.has_value() );
	if (reloadedFirst)
	{
		CHECK( reloadedFirst->id == firstId );
		CHECK( reloadedFirst->title == QStringLiteral("My Alpha") );
		CHECK( reloadedFirst->sourceTitle == QStringLiteral("Source title 2") );
		CHECK( reloadedFirst->description == QStringLiteral("My description") );
		CHECK( reloadedFirst->hasPersonalField( QStringLiteral("title") ) );
	}

	// A different file in the same batch keeps its own stable id across the restart.
	const auto reloadedSecond = reloaded.recordByPath( secondPath );
	CHECK( reloadedSecond.has_value() );
	if (reloadedSecond && secondRecord)
		CHECK( reloadedSecond->id == secondRecord->id );

	// An empty batch is a successful no-op and does not create a store.
	QTemporaryDir emptyDir;
	CHECK( emptyDir.isValid() );
	const QString emptyStorePath = makeStorePath( emptyDir );
	LocalLibrary emptyLibrary( emptyStorePath );
	CHECK( emptyLibrary.load( &error ) );
	CHECK( emptyLibrary.importLocalPaths( {}, QStringLiteral("src"), {}, &error ) );
	CHECK( error.isEmpty() );
	CHECK( !QFileInfo::exists( emptyStorePath ) );
}

void testBatchLocalImportInvalidIsAtomic()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString firstPath = dir.filePath( "a.wad" );
	const QString secondPath = dir.filePath( "b.wad" );
	CHECK( createFile( firstPath ) );
	CHECK( createFile( secondPath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	// A batch containing an invalid item persists none of its valid items.
	QList< LocalLibrary::LocalImport > invalidBatch = {
		makeBatchItem( firstPath, QStringLiteral("Alpha") ),
		makeBatchItem( QString(), QStringLiteral("Empty path") ),
	};
	CHECK( !library.importLocalPaths( invalidBatch, QStringLiteral("src"),
		QStringList{ QStringLiteral("tag") }, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( library.records().isEmpty() );
	CHECK( !QFileInfo::exists( storePath ) );

	// Same for an over-long title.
	QList< LocalLibrary::LocalImport > longTitleBatch = {
		makeBatchItem( firstPath, QString( 5000, QLatin1Char( 'a' ) ) ),
	};
	CHECK( !library.importLocalPaths( longTitleBatch, QStringLiteral("src"), {}, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( library.records().isEmpty() );
	CHECK( !QFileInfo::exists( storePath ) );

	// Establish a valid record, then prove a failing batch leaves the store and in-memory state untouched.
	const QString existingId = library.importLocalPath( firstPath, &error );
	CHECK( !existingId.isEmpty() );
	const QByteArray before = readBytes( storePath );

	QList< LocalLibrary::LocalImport > failingBatch = {
		makeBatchItem( secondPath, QStringLiteral("Beta") ),
		makeBatchItem( QString(), QStringLiteral("Empty path") ),
	};
	CHECK( !library.importLocalPaths( failingBatch, QStringLiteral("src"), {}, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( library.records().size() == 1 );
	CHECK( !library.recordByPath( secondPath ).has_value() );
	CHECK( library.recordById( existingId ).has_value() );
	CHECK( readBytes( storePath ) == before );
}

void testBatchLocalImportWriteFailureIsAtomic()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// Use a regular file as the parent "directory" so creating the store must fail.
	const QString blockerPath = dir.filePath( "blocker" );
	CHECK( createFile( blockerPath, "not a directory" ) );
	const QString storePath = blockerPath + QStringLiteral( "/sub/local-library.json" );

	const QString firstPath = dir.filePath( "a.wad" );
	const QString secondPath = dir.filePath( "b.wad" );
	CHECK( createFile( firstPath ) );
	CHECK( createFile( secondPath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	QList< LocalLibrary::LocalImport > batch = {
		makeBatchItem( firstPath, QStringLiteral("Alpha") ),
		makeBatchItem( secondPath, QStringLiteral("Beta") ),
	};
	CHECK( !library.importLocalPaths( batch, QStringLiteral("src"),
		QStringList{ QStringLiteral("tag") }, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( library.records().isEmpty() );
	CHECK( !library.isReadOnly() );  // an I/O failure is not a corrupted store
	CHECK( !QFileInfo::exists( storePath ) );
}

/// Reads one record object straight from a store file, so tests can check fields that recordById() refreshes.
QJsonObject storedRecord( const QString & storePath, const QString & recordId )
{
	const QJsonDocument document = QJsonDocument::fromJson( readBytes( storePath ) );
	if (!document.isObject())
		return {};
	const QJsonArray records = document.object().value( QStringLiteral("records") ).toArray();
	for (const QJsonValue & value : records)
	{
		const QJsonObject record = value.toObject();
		if (record.value( QStringLiteral("id") ).toString() == recordId)
			return record;
	}
	return {};
}

void testApplyScannedMetadataPreservesPersonalFields()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString filePath = dir.filePath( "a.wad" );
	CHECK( createFile( filePath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	LocalLibrary::ImportInfo info;
	info.path = filePath;
	info.title = QStringLiteral("Source title");
	info.author = QStringLiteral("Source author");
	info.description = QStringLiteral("Source description");
	info.date = QStringLiteral("2020-01-01");
	info.artwork = QStringLiteral("art/one");
	info.collections = { QStringLiteral("cacowards"), QStringLiteral("favorites") };
	info.source = QStringLiteral("idgames");
	info.sourceId = QStringLiteral("42");

	const QString id = library.importDownload( info, &error );
	CHECK( !id.isEmpty() );

	// The user edits the title; every other field is still source-derived.
	LocalLibrary::MetadataPatch personal;
	personal.title = QStringLiteral("My title");
	CHECK( library.updateMetadata( id, personal, &error ) );
	CHECK( library.recordPlayed( id, 90, &error ) );

	const auto before = library.recordById( id );
	CHECK( before.has_value() );

	// A scan fills in inferred values.  It must not turn them into personal edits, and it must not touch
	// artwork or collections even though the patch carries them.
	LocalLibrary::MetadataPatch scanned;
	scanned.title = QStringLiteral("Inferred title");
	scanned.author = QStringLiteral("Inferred author");
	scanned.description = QStringLiteral("Inferred description");
	scanned.date = QStringLiteral("2024-05-06");
	scanned.artwork = QStringLiteral("art/ignored");
	scanned.collections = QStringList{ QStringLiteral("ignored") };

	CHECK( library.applyScannedMetadata( id, filePath, scanned, &error ) );
	CHECK( error.isEmpty() );

	const auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record && before)
	{
		// The personal title wins, but the inferred source title is recorded.
		CHECK( record->title == QStringLiteral("My title") );
		CHECK( record->sourceTitle == QStringLiteral("Inferred title") );
		CHECK( record->hasPersonalField( QStringLiteral("title") ) );

		// Non-personal fields follow the scan and become source metadata without becoming personal.
		CHECK( record->author == QStringLiteral("Inferred author") );
		CHECK( record->sourceAuthor == QStringLiteral("Inferred author") );
		CHECK( record->description == QStringLiteral("Inferred description") );
		CHECK( record->sourceDescription == QStringLiteral("Inferred description") );
		CHECK( record->date == QStringLiteral("2024-05-06") );
		CHECK( record->sourceDate == QStringLiteral("2024-05-06") );
		CHECK( !record->hasPersonalField( QStringLiteral("author") ) );
		CHECK( !record->hasPersonalField( QStringLiteral("description") ) );
		CHECK( !record->hasPersonalField( QStringLiteral("date") ) );
		CHECK( record->personalFields == QStringList{ QStringLiteral("title") } );

		// Artwork, collections, identity and play history are untouched.
		CHECK( record->artwork == QStringLiteral("art/one") );
		CHECK( record->sourceArtwork == QStringLiteral("art/one") );
		CHECK( record->collections == before->collections );
		CHECK( record->id == id );
		CHECK( record->path == before->path );
		CHECK( record->source == QStringLiteral("idgames") );
		CHECK( record->sourceId == QStringLiteral("42") );
		CHECK( record->importedAt == before->importedAt );
		CHECK( record->elapsedSeconds == 90 );
		CHECK( record->lastPlayed == before->lastPlayed );
	}

	// A second identical scan is a harmless no-op and still succeeds.
	CHECK( library.applyScannedMetadata( id, filePath, scanned, &error ) );
	CHECK( error.isEmpty() );

	// Everything above must survive reopening the store.
	LocalLibrary reloaded( storePath );
	CHECK( reloaded.load( &error ) );
	CHECK( error.isEmpty() );
	const auto reloadedRecord = reloaded.recordById( id );
	CHECK( reloadedRecord.has_value() );
	if (reloadedRecord)
	{
		CHECK( reloadedRecord->title == QStringLiteral("My title") );
		CHECK( reloadedRecord->sourceTitle == QStringLiteral("Inferred title") );
		CHECK( reloadedRecord->author == QStringLiteral("Inferred author") );
		CHECK( reloadedRecord->description == QStringLiteral("Inferred description") );
		CHECK( reloadedRecord->date == QStringLiteral("2024-05-06") );
		CHECK( reloadedRecord->personalFields == QStringList{ QStringLiteral("title") } );
		CHECK( reloadedRecord->collections == QStringList({ QStringLiteral("cacowards"), QStringLiteral("favorites") }) );
		CHECK( reloadedRecord->source == QStringLiteral("idgames") );
		CHECK( reloadedRecord->sourceId == QStringLiteral("42") );
		CHECK( reloadedRecord->elapsedSeconds == 90 );
	}
}

void testApplyScannedMetadataPathGuardAndMissingRecord()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );
	const QString storePath = makeStorePath( dir );
	const QString oldPath = dir.filePath( "a.wad" );
	const QString newPath = dir.filePath( "renamed.wad" );
	CHECK( createFile( oldPath ) );

	LocalLibrary library( storePath );
	QString error;
	CHECK( library.load( &error ) );

	const QString id = library.importLocalPath( oldPath, &error );
	CHECK( !id.isEmpty() );

	// Relink the record, as if the user moved the file after the scan started.
	CHECK( library.relink( id, newPath, &error ) );
	CHECK( error.isEmpty() );
	CHECK( QFile::rename( oldPath, newPath ) );
	const QByteArray before = readBytes( storePath );

	LocalLibrary::MetadataPatch patch;
	patch.description = QStringLiteral("Scanned description");

	// The stale path from before the relink must be refused without writing.
	CHECK( !library.applyScannedMetadata( id, oldPath, patch, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( readBytes( storePath ) == before );
	const auto unchanged = library.recordById( id );
	CHECK( unchanged.has_value() );
	if (unchanged)
		CHECK( unchanged->sourceDescription.isEmpty() );

	// An unknown id is refused and never registers a new record.
	CHECK( !library.applyScannedMetadata( QStringLiteral("11111111-1111-1111-1111-111111111111"),
		newPath, patch, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( library.records().size() == 1 );
	CHECK( readBytes( storePath ) == before );

	// An empty expected path cannot identify a scanned file.
	CHECK( !library.applyScannedMetadata( id, QString(), patch, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( readBytes( storePath ) == before );

	// Invalid inferred text is rejected before anything is written.
	LocalLibrary::MetadataPatch oversized;
	oversized.description = QString( 128 * 1024 + 1, QLatin1Char( 'x' ) );
	CHECK( !library.applyScannedMetadata( id, newPath, oversized, &error ) );
	CHECK( !error.isEmpty() );
	CHECK( readBytes( storePath ) == before );

	// The current path is accepted.
	error.clear();
	CHECK( library.applyScannedMetadata( id, newPath, patch, &error ) );
	CHECK( error.isEmpty() );
	auto record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->description == QStringLiteral("Scanned description") );
		CHECK( record->sourceDescription == QStringLiteral("Scanned description") );
		CHECK( record->source.isEmpty() );
		CHECK( record->sourceId.isEmpty() );
	}

	// A record whose file is missing can still receive scanned metadata, and its stored missing state,
	// file size, path, identity and play history are retained.
	CHECK( QFile::remove( newPath ) );
	library.refreshMissingStates();
	LocalLibrary::MetadataPatch personal;
	personal.artwork = QStringLiteral("art/keep");
	error.clear();
	CHECK( library.updateMetadata( id, personal, &error ) );
	CHECK( error.isEmpty() );

	QJsonObject persisted = storedRecord( storePath, id );
	CHECK( persisted.value( QStringLiteral("missing") ).toBool() );
	CHECK( persisted.value( QStringLiteral("path") ).toString() == LocalLibrary::canonicalPath( newPath ) );
	const QJsonValue persistedSize = persisted.value( QStringLiteral("size") );

	LocalLibrary::MetadataPatch scanned;
	scanned.date = QStringLiteral("2025-01-02");
	error.clear();
	CHECK( library.applyScannedMetadata( id, newPath, scanned, &error ) );
	CHECK( error.isEmpty() );

	record = library.recordById( id );
	CHECK( record.has_value() );
	if (record)
	{
		CHECK( record->missing );
		CHECK( record->date == QStringLiteral("2025-01-02") );
		CHECK( record->artwork == QStringLiteral("art/keep") );
		CHECK( record->hasPersonalField( QStringLiteral("artwork") ) );
		CHECK( record->id == id );
	}

	persisted = storedRecord( storePath, id );
	CHECK( persisted.value( QStringLiteral("missing") ).toBool() );
	CHECK( persisted.value( QStringLiteral("path") ).toString() == LocalLibrary::canonicalPath( newPath ) );
	CHECK( persisted.value( QStringLiteral("size") ) == persistedSize );
	CHECK( persisted.value( QStringLiteral("date") ).toString() == QStringLiteral("2025-01-02") );
}

} // namespace


int main( int argc, char * argv [] )
{
	QCoreApplication app( argc, argv );
	QCoreApplication::setApplicationName( QStringLiteral( "LocalLibraryTests" ) );
	Q_UNUSED( app );

	testFreshLoadAndPersistence();
	testDedupByCanonicalPath();
	testPersonalMetadataSurvivesLaterImport();
	testMovedRenamedAndMissing();
	testMoveFile();
	testSourceIdProvenanceAndPlayStats();
	testSourceIdProvenanceKeepsDistinctRecords();
	testRecordPlayedOnceReplayAndRestart();
	testRecordPlayedOnceOutOfOrder();
	testRecordPlayedOnceConcurrentWriters();
	testPlayedReceiptsCorruption();
	testPlayedReceiptsCapacity();
	testWriteLimitKeepsStoreReadable();
	testBatchLocalImportAddsDedupsAndPreservesMetadata();
	testBatchLocalImportInvalidIsAtomic();
	testBatchLocalImportWriteFailureIsAtomic();
	testApplyScannedMetadataPreservesPersonalFields();
	testApplyScannedMetadataPathGuardAndMissingRecord();
	testCorruptAndUnsupportedPreserved();
	testLocking();
	testConcurrentInstancesDoNotLoseWrites();
	testWriteFailure();

	if (failures == 0)
	{
		std::fprintf( stderr, "All LocalLibrary tests passed.\n" );
		return 0;
	}

	std::fprintf( stderr, "%d LocalLibrary test(s) failed.\n", failures );
	return 1;
}
