//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: QtCore-only tests for Utils/LibraryMetadataScan.hpp
//
// Builds disposable sidecars and ZIP/PK3 fixtures and verifies that the adapter:
//  - never decodes a WAD as text,
//  - prefers a sidecar and lets archive text fill only missing fields,
//  - returns only non-empty title/author/description/date values,
//  - clamps values to the configured store limits and reports truncation,
//  - feeds LocalLibrary::applyScannedMetadata() while preserving personal fields.
//   ./Tests/LibraryMetadataScan/run_qt_test.sh
//======================================================================================================================

#include "Utils/LibraryMetadataScan.hpp"

#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <QPair>

#include <cstdio>

#if defined(ARCHIVE_TEXT_METADATA_HAS_MINIZIP)
	#include <minizip/zip.h>
	#include <zlib.h>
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

using LibraryMetadataScan::Limits;
using LibraryMetadataScan::Result;
using ArchiveTextMetadata::Status;

bool writeFile( const QString & path, const QByteArray & bytes )
{
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
		return false;
	return file.write( bytes ) == bytes.size();
}

void testSidecarAndNoWadParsing()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString wadPath = directory.filePath( QStringLiteral( "map.wad" ) );
	// The WAD bytes contain text that looks like metadata; it must never be parsed as text.
	CHECK( writeFile( wadPath, QByteArray( "Title: WAD BINARY\nAuthor: Should Not Appear\n" ) ) );

	const Result withoutSidecar = LibraryMetadataScan::scan( wadPath );
	CHECK( !withoutSidecar.ok() );
	CHECK( withoutSidecar.status == Status::NotFound );
	CHECK( !withoutSidecar.patch.title );
	CHECK( !withoutSidecar.patch.author );
	CHECK( withoutSidecar.error.contains( QStringLiteral( "not a ZIP/PK3" ) ) );

	const QString sidecarPath = directory.filePath( QStringLiteral( "map.txt" ) );
	CHECK( writeFile( sidecarPath,
		QByteArray( "Title: My Map\n"
			"Author: Alice\n"
			"Description:\n"
			"  First line.\n"
			"  Second line.\n"
			"Date: May 6, 2024\n" ) ) );

	const Result result = LibraryMetadataScan::scan( wadPath );
	CHECK( result.ok() );
	CHECK( result.status == Status::Success );
	CHECK( result.patch.title && *result.patch.title == QStringLiteral( "My Map" ) );
	CHECK( result.patch.author && *result.patch.author == QStringLiteral( "Alice" ) );
	CHECK( result.patch.description
		&& result.patch.description->contains( QStringLiteral( "First line." ) )
		&& result.patch.description->contains( QStringLiteral( "Second line." ) )
		&& result.patch.description->contains( QLatin1Char( '\n' ) ) );
	CHECK( result.patch.date && *result.patch.date == QStringLiteral( "2024-05-06" ) );
	CHECK( result.source == sidecarPath );
	CHECK( result.error.isEmpty() );
	CHECK( !result.trimmed );
	// The patch only carries text fields; artwork and collections are deliberately untouched.
	CHECK( !result.patch.artwork );
	CHECK( !result.patch.collections );
}

void testEmptyFieldsOmitted()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString target = directory.filePath( QStringLiteral( "empty.wad" ) );
	CHECK( writeFile( target, QByteArray() ) );
	CHECK( writeFile( directory.filePath( QStringLiteral( "empty.txt" ) ),
		QByteArray( "Title:\nAuthor: Bob\nDescription:\n\nDate:\n" ) ) );

	const Result result = LibraryMetadataScan::scan( target );
	CHECK( result.ok() );
	CHECK( !result.patch.title );
	CHECK( result.patch.author && *result.patch.author == QStringLiteral( "Bob" ) );
	CHECK( !result.patch.description );
	CHECK( !result.patch.date );
}

void testTrimming()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString target = directory.filePath( QStringLiteral( "long.wad" ) );
	CHECK( writeFile( target, QByteArray() ) );

	QByteArray text( "Title: " );
	text.append( QByteArray( 50, 'T' ) );
	text.append( "\nAuthor: " );
	text.append( QByteArray( 50, 'A' ) );
	text.append( "\nDescription:\n" );
	text.append( QByteArray( 200, 'D' ) );
	text.append( "\nDate: May 6, 2024\n" );
	CHECK( writeFile( directory.filePath( QStringLiteral( "long.txt" ) ), text ) );

	Limits limits;
	limits.maxTitleChars = 10;
	limits.maxAuthorChars = 10;
	limits.maxDescriptionChars = 20;
	limits.maxDateChars = 8;

	const Result result = LibraryMetadataScan::scan(
		target, QString(), QString(), limits );
	CHECK( result.ok() );
	CHECK( result.patch.title && result.patch.title->size() <= limits.maxTitleChars );
	CHECK( result.patch.author && result.patch.author->size() <= limits.maxAuthorChars );
	CHECK( result.patch.description && result.patch.description->size() <= limits.maxDescriptionChars );
	CHECK( result.patch.date && result.patch.date->size() <= limits.maxDateChars );
	CHECK( result.trimmed );
	CHECK( !result.warning.isEmpty() );
}

void testInvalidInput()
{
	const Result result = LibraryMetadataScan::scan( QString() );
	CHECK( !result.ok() );
	CHECK( result.status == Status::InvalidInput );
	CHECK( !result.error.isEmpty() );
}

#if defined(ARCHIVE_TEXT_METADATA_HAS_MINIZIP)

bool createZip(
	const QString & path,
	const QList< QPair< QString, QByteArray > > & entries )
{
	zipFile zip = zipOpen( path.toUtf8().constData(), APPEND_STATUS_CREATE );
	if (!zip)
		return false;

	bool ok = true;
	for (const auto & entry : entries)
	{
		if (zipOpenNewFileInZip(
				zip, entry.first.toUtf8().constData(), nullptr,
				nullptr, 0, nullptr, 0, nullptr,
				Z_DEFLATED, Z_DEFAULT_COMPRESSION ) != ZIP_OK)
		{
			ok = false;
			break;
		}
		if (!entry.second.isEmpty()
			&& zipWriteInFileInZip(
					zip, entry.second.constData(), unsigned( entry.second.size() ) ) != ZIP_OK)
		{
			ok = false;
		}
		if (zipCloseFileInZip( zip ) != ZIP_OK)
			ok = false;
		if (!ok)
			break;
	}

	if (zipClose( zip, nullptr ) != ZIP_OK)
		ok = false;
	return ok;
}

void testArchiveOnly()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString archivePath = directory.filePath( QStringLiteral( "pack.pk3" ) );
	CHECK( createZip( archivePath, {
		{ QStringLiteral( "README.txt" ),
			QByteArray( "Title: Archive Title\n"
				"Author: Archive Author\n"
				"Description: Archive description.\n"
				"Date: 2024-05-06\n"
				"Filename: pack.pk3\n" ) },
		{ QStringLiteral( "data.wad" ), QByteArray( "binary" ) },
	} ) );

	const Result result = LibraryMetadataScan::scan( archivePath );
	CHECK( result.ok() );
	CHECK( result.patch.title && *result.patch.title == QStringLiteral( "Archive Title" ) );
	CHECK( result.patch.author && *result.patch.author == QStringLiteral( "Archive Author" ) );
	CHECK( result.patch.description && *result.patch.description == QStringLiteral( "Archive description." ) );
	CHECK( result.patch.date && *result.patch.date == QStringLiteral( "2024-05-06" ) );
	CHECK( result.source == QStringLiteral( "README.txt" ) );
}

void testSidecarMergesWithArchive()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString archivePath = directory.filePath( QStringLiteral( "mixed.pk3" ) );
	CHECK( createZip( archivePath, {
		{ QStringLiteral( "README.txt" ),
			QByteArray( "Title: Archive Title\n"
				"Author: Archive Author\n"
				"Description: Archive description.\n"
				"Date: 2024-05-06\n"
				"Filename: mixed.pk3\n" ) },
	} ) );

	const QString sidecarPath = directory.filePath( QStringLiteral( "mixed.txt" ) );
	CHECK( writeFile( sidecarPath, QByteArray( "Title: Sidecar Title\n" ) ) );

	const Result result = LibraryMetadataScan::scan( archivePath );
	CHECK( result.ok() );
	// The sidecar wins for the field it supplies; the archive fills the rest.
	CHECK( result.patch.title && *result.patch.title == QStringLiteral( "Sidecar Title" ) );
	CHECK( result.patch.author && *result.patch.author == QStringLiteral( "Archive Author" ) );
	CHECK( result.patch.description && *result.patch.description == QStringLiteral( "Archive description." ) );
	CHECK( result.patch.date && *result.patch.date == QStringLiteral( "2024-05-06" ) );
	CHECK( result.source == sidecarPath );
}

void testAmbiguousArchive()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString archivePath = directory.filePath( QStringLiteral( "ambiguous.zip" ) );
	CHECK( createZip( archivePath, {
		{ QStringLiteral( "a.txt" ),
			QByteArray( "Title: A\nFilename: a.wad\n" ) },
		{ QStringLiteral( "b.txt" ),
			QByteArray( "Title: B\nFilename: b.wad\n" ) },
	} ) );

	// Two unrelated documents and no matching identity: the reader must not guess.
	const Result result = LibraryMetadataScan::scan( archivePath );
	CHECK( !result.ok() );
	CHECK( result.status == Status::NoMetadata );
	CHECK( !result.patch.title );
}

#endif // ARCHIVE_TEXT_METADATA_HAS_MINIZIP

void testApplyScannedMetadataIntegration()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString wadPath = directory.filePath( QStringLiteral( "game.wad" ) );
	CHECK( writeFile( wadPath, QByteArray( "fake wad" ) ) );
	CHECK( writeFile( directory.filePath( QStringLiteral( "game.txt" ) ),
		QByteArray( "Title: Scanned Title\n"
			"Author: Scanned Author\n"
			"Description: Scanned description.\n"
			"Date: 2024-05-06\n" ) ) );

	LocalLibrary library( directory.filePath( QStringLiteral( "library.json" ) ) );
	QString error;
	CHECK( library.load( &error ) );

	const QString id = library.importLocalPath( wadPath, &error );
	CHECK( !id.isEmpty() );

	const std::optional< LocalLibrary::Record > imported = library.recordById( id );
	CHECK( imported.has_value() );
	const QString storedPath = imported->path;

	// Make the title personal; a later scan must not overwrite it.
	LocalLibrary::MetadataPatch personal;
	personal.title = QStringLiteral( "Personal Title" );
	CHECK( library.updateMetadata( id, personal, &error ) );

	const Result scanResult = LibraryMetadataScan::scan( storedPath );
	CHECK( scanResult.ok() );
	CHECK( library.applyScannedMetadata( id, storedPath, scanResult.patch, &error ) );

	const std::optional< LocalLibrary::Record > record = library.recordById( id );
	CHECK( record.has_value() );
	CHECK( record->title == QStringLiteral( "Personal Title" ) );
	CHECK( record->sourceTitle == QStringLiteral( "Scanned Title" ) );
	CHECK( record->author == QStringLiteral( "Scanned Author" ) );
	CHECK( record->description == QStringLiteral( "Scanned description." ) );
	CHECK( record->date == QStringLiteral( "2024-05-06" ) );
	CHECK( record->personalFields.contains( QStringLiteral( "title" ) ) );
	CHECK( !record->personalFields.contains( QStringLiteral( "author" ) ) );

	// A scan result for another path must be rejected instead of applied to this record.
	const QString otherPath = directory.filePath( QStringLiteral( "other.wad" ) );
	CHECK( writeFile( otherPath, QByteArray( "fake wad" ) ) );
	CHECK( !library.applyScannedMetadata( id, otherPath, scanResult.patch, &error ) );
	CHECK( !error.isEmpty() );
}

} // namespace


int main( int argc, char ** argv )
{
	QCoreApplication application( argc, argv );

	testSidecarAndNoWadParsing();
	testEmptyFieldsOmitted();
	testTrimming();
	testInvalidInput();
	testApplyScannedMetadataIntegration();

#if defined(ARCHIVE_TEXT_METADATA_HAS_MINIZIP)
	testArchiveOnly();
	testSidecarMergesWithArchive();
	testAmbiguousArchive();
#else
	std::fprintf( stderr, "minizip not available; archive tests skipped\n" );
#endif

	if (failures != 0)
	{
		std::fprintf( stderr, "%d check(s) failed\n", failures );
		return 1;
	}

	std::printf( "All LibraryMetadataScan checks passed\n" );
	return 0;
}
