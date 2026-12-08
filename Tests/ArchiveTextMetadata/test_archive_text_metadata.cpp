//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: bounded parsing tests for Utils/ArchiveTextMetadata.hpp
//
// Uses only QtCore (plus minizip when available) and can be built without the
// rest of DoomRunnerUI:
//   ./Tests/ArchiveTextMetadata/run_qt_test.sh
//======================================================================================================================

#include "Utils/ArchiveTextMetadata.hpp"

#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QFile>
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

using ArchiveTextMetadata::Metadata;
using ArchiveTextMetadata::Result;
using ArchiveTextMetadata::Status;

bool writeFile( const QString & path, const QByteArray & bytes )
{
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
		return false;
	return file.write( bytes ) == bytes.size();
}

void checkNoControls( const QString & text )
{
	for (const QChar ch : text)
	{
		const ushort code = ch.unicode();
		CHECK( code >= 0x20 && code != 0x7F );
	}
}

void testClassicHeader()
{
	const QByteArray text =
		"===========================================================================\n"
		"Title                   : My Map\n"
		"Author                  : Alice\n"
		"Description             :\n"
		"  A small map.\n"
		"  With two lines.\n"
		"===========================================================================\n"
		"Date Finished           : May 6, 2024\n"
		"Filename                : mymap.wad\n";

	const Result result = ArchiveTextMetadata::parseBytes( text );
	CHECK( result.ok() );
	CHECK( result.metadata.title == QStringLiteral( "My Map" ) );
	CHECK( result.metadata.author == QStringLiteral( "Alice" ) );
	CHECK( result.metadata.description.contains( QStringLiteral( "A small map." ) ) );
	CHECK( result.metadata.description.contains( QStringLiteral( "With two lines." ) ) );
	CHECK( result.metadata.description.contains( QLatin1Char( '\n' ) ) );
	CHECK( result.metadata.dateText == QStringLiteral( "May 6, 2024" ) );
	CHECK( result.metadata.date == QDate( 2024, 5, 6 ) );
	CHECK( result.metadata.fileName == QStringLiteral( "mymap.wad" ) );
	CHECK( result.metadata.quality() == 8 );
}

void testDescriptionStopping()
{
	const QByteArray knownLabel =
		"Title: T\n"
		"Description: First line\n"
		"second line\n"
		"Author: Bob\n"
		"more text after the section\n";

	const Result byLabel = ArchiveTextMetadata::parseBytes( knownLabel );
	CHECK( byLabel.ok() );
	CHECK( byLabel.metadata.title == QStringLiteral( "T" ) );
	CHECK( byLabel.metadata.author == QStringLiteral( "Bob" ) );
	CHECK( byLabel.metadata.description == QStringLiteral( "First line\nsecond line" ) );

	const QByteArray rule =
		"Description:\n"
		"line one\n"
		"line two\n"
		"===========================================================================\n"
		"Title: After Rule\n";

	const Result byRule = ArchiveTextMetadata::parseBytes( rule );
	CHECK( byRule.ok() );
	CHECK( byRule.metadata.title == QStringLiteral( "After Rule" ) );
	CHECK( byRule.metadata.description == QStringLiteral( "line one\nline two" ) );
}

void testMalformedAndLimits()
{
	const Result empty = ArchiveTextMetadata::parseBytes( QByteArray() );
	CHECK( !empty.ok() );
	CHECK( empty.status == Status::NoMetadata );

	const Result noFields = ArchiveTextMetadata::parseBytes(
		QByteArray( "This is just a readme without classic header fields.\n" ) );
	CHECK( !noFields.ok() );
	CHECK( noFields.status == Status::NoMetadata );

	const QByteArray oversized( int( ArchiveTextMetadata::MaxTextBytes ) + 1, 'x' );
	const Result tooLarge = ArchiveTextMetadata::parseBytes( oversized );
	CHECK( !tooLarge.ok() );
	CHECK( tooLarge.status == Status::TooLarge );

	const Result dirty = ArchiveTextMetadata::parseBytes(
		QByteArray( "Title:  A\tB\x01" "C  \nAuthor: Real Name\n" ) );
	CHECK( dirty.ok() );
	CHECK( dirty.metadata.title == QStringLiteral( "A B C" ) );
	CHECK( dirty.metadata.author == QStringLiteral( "Real Name" ) );
	checkNoControls( dirty.metadata.title );
	checkNoControls( dirty.metadata.author );
	checkNoControls( dirty.metadata.description );
}

void testDecoding()
{
	// Valid UTF-8 keeps non-ASCII letters.
	const QByteArray utf8 = QByteArray( "Title: J\xC3\xA4germ\xC3\xB6rder\n" );
	const Result utf8Result = ArchiveTextMetadata::parseBytes( utf8 );
	CHECK( utf8Result.metadata.title == QString::fromUtf8( "Jägermörder" ) );

	// Invalid UTF-8 falls back to Windows-1252 instead of U+FFFD.
	QByteArray cp1252;
	cp1252.append( "Title: J" );
	cp1252.append( char( 0xE4 ) );
	cp1252.append( "germ" );
	cp1252.append( char( 0xF6 ) );
	cp1252.append( "rder\n" );
	const Result cp1252Result = ArchiveTextMetadata::parseBytes( cp1252 );
	CHECK( cp1252Result.metadata.title == QString::fromUtf8( "Jägermörder" ) );
	CHECK( !cp1252Result.metadata.title.contains( QChar( 0xFFFD ) ) );

	// UTF-8 BOM is removed.
	const QByteArray utf8Bom = QByteArray( "\xEF\xBB\xBFTitle: Bom\n" );
	CHECK( ArchiveTextMetadata::parseBytes( utf8Bom ).metadata.title == QStringLiteral( "Bom" ) );

	// UTF-16 LE BOM is honored.
	QByteArray utf16;
	utf16.append( char( 0xFF ) );
	utf16.append( char( 0xFE ) );
	const ushort units [] = { 'T', 'i', 't', 'l', 'e', ':', ' ', 'L', 'E' };
	for (const ushort unit : units)
	{
		utf16.append( char( unit & 0xFF ) );
		utf16.append( char( unit >> 8 ) );
	}
	CHECK( ArchiveTextMetadata::parseBytes( utf16 ).metadata.title == QStringLiteral( "LE" ) );

	// Bounded decode does not read past the requested prefix.
	const QByteArray longText = QByteArray( "Title: First\nTitle: Second\n" );
	const QString decodedPrefix = ArchiveTextMetadata::decodeText( longText, 11 );
	CHECK( decodedPrefix == QStringLiteral( "Title: Firs" ) );
}

void testDateAndIdentity()
{
	CHECK( ArchiveTextMetadata::parseBytes(
		QByteArray( "Date: 2024-05-06\n" ) ).metadata.date == QDate( 2024, 5, 6 ) );
	CHECK( ArchiveTextMetadata::parseBytes(
		QByteArray( "Date: 6th May 2024\n" ) ).metadata.date == QDate( 2024, 5, 6 ) );

	CHECK( ArchiveTextMetadata::archiveIdentity( QStringLiteral( "mymap.wad" ) )
		== QStringLiteral( "MYMAP" ) );
	CHECK( ArchiveTextMetadata::archiveIdentity( QStringLiteral( "dir/mymap_v2.wad" ) )
		== QStringLiteral( "MYMAP" ) );
	CHECK( ArchiveTextMetadata::archiveIdentity( QStringLiteral( "My Map (final).wad" ) )
		== QStringLiteral( "MYMAPFINAL" ) );
}

void testSidecar()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString target = directory.filePath( QStringLiteral( "my map.wad" ) );
	CHECK( writeFile( target, QByteArray( "not a wad" ) ) );
	const QString sidecar = directory.filePath( QStringLiteral( "my map.txt" ) );
	CHECK( writeFile( sidecar, QByteArray( "Title: Sidecar\nAuthor: Tester\n" ) ) );

	const QStringList candidates = ArchiveTextMetadata::sidecarTextPaths( target );
	CHECK( !candidates.isEmpty() );
	CHECK( candidates.first() == sidecar );

	const Result result = ArchiveTextMetadata::readSidecarTextMetadata( target );
	CHECK( result.ok() );
	CHECK( result.metadata.title == QStringLiteral( "Sidecar" ) );
	CHECK( result.metadata.author == QStringLiteral( "Tester" ) );
	CHECK( result.source == sidecar );

	// A leading dash and a full-name sidecar are handled safely.
	const QString dashTarget = directory.filePath( QStringLiteral( "-weird.wad" ) );
	CHECK( writeFile( dashTarget, QByteArray() ) );
	const QString dashSidecar = directory.filePath( QStringLiteral( "-weird.wad.txt" ) );
	CHECK( writeFile( dashSidecar, QByteArray( "Title: Weird\n" ) ) );
	const Result dashResult = ArchiveTextMetadata::readSidecarTextMetadata( dashTarget );
	CHECK( dashResult.ok() );
	CHECK( dashResult.metadata.title == QStringLiteral( "Weird" ) );

	const Result missing = ArchiveTextMetadata::readSidecarTextMetadata(
		directory.filePath( QStringLiteral( "missing.wad" ) ) );
	CHECK( !missing.ok() );
	CHECK( missing.status == Status::NotFound );

	const QString bigTarget = directory.filePath( QStringLiteral( "big.wad" ) );
	CHECK( writeFile( bigTarget, QByteArray() ) );
	const QString bigSidecar = directory.filePath( QStringLiteral( "big.txt" ) );
	CHECK( writeFile( bigSidecar, QByteArray( int( ArchiveTextMetadata::MaxTextBytes ) + 1, 'x' ) ) );
	const Result bigResult = ArchiveTextMetadata::readSidecarTextMetadata( bigTarget );
	CHECK( !bigResult.ok() );
	CHECK( bigResult.status == Status::TooLarge );

	const Result invalid = ArchiveTextMetadata::readSidecarTextMetadata( QString() );
	CHECK( !invalid.ok() );
	CHECK( invalid.status == Status::InvalidInput );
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

void testArchive()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );

	const QString archivePath = directory.filePath( QStringLiteral( "pack.zip" ) );
	CHECK( createZip( archivePath, {
		{ QStringLiteral( "docs/mymap.txt" ),
			QByteArray( "Title: My Map\nFilename: mymap.wad\nAuthor: Alice\n" ) },
		{ QStringLiteral( "other.TXT" ),
			QByteArray( "Title: Other Map\nFilename: other.wad\nAuthor: Bob\n" ) },
		{ QStringLiteral( "sound.dsp" ), QByteArray( "not text" ) },
	} ) );

	const Result byFile = ArchiveTextMetadata::readArchiveTextMetadata(
		archivePath, QStringLiteral( "mymap.wad" ) );
	CHECK( byFile.ok() );
	CHECK( byFile.metadata.title == QStringLiteral( "My Map" ) );
	CHECK( byFile.metadata.author == QStringLiteral( "Alice" ) );
	CHECK( byFile.source == QStringLiteral( "docs/mymap.txt" ) );

	const Result byTitle = ArchiveTextMetadata::readArchiveTextMetadata(
		archivePath, QString(), QStringLiteral( "Other Map" ) );
	CHECK( byTitle.ok() );
	CHECK( byTitle.metadata.title == QStringLiteral( "Other Map" ) );
	CHECK( byTitle.source == QStringLiteral( "other.TXT" ) );

	const Result ambiguous = ArchiveTextMetadata::readArchiveTextMetadata(
		archivePath, QStringLiteral( "nomatch.wad" ) );
	CHECK( !ambiguous.ok() );
	CHECK( ambiguous.status == Status::NoMetadata );

	// One document without a Filename field is accepted as belonging to the archive.
	const QString anonymousPath = directory.filePath( QStringLiteral( "anonymous.pk3" ) );
	CHECK( createZip( anonymousPath, {
		{ QStringLiteral( "README.txt" ), QByteArray( "Title: Anonymous\n" ) },
	} ) );
	const Result anonymous = ArchiveTextMetadata::readArchiveTextMetadata( anonymousPath );
	CHECK( anonymous.ok() );
	CHECK( anonymous.metadata.title == QStringLiteral( "Anonymous" ) );

	// A distribution archive whose name differs from its single playable file
	// still matches the document's Filename field.
	const QString distributionPath = directory.filePath( QStringLiteral( "abc123.zip" ) );
	CHECK( createZip( distributionPath, {
		{ QStringLiteral( "mymap.wad" ), QByteArray( "fake wad" ) },
		{ QStringLiteral( "README.txt" ),
			QByteArray( "Title: Distribution\nFilename: mymap.wad\n" ) },
	} ) );
	const Result distribution = ArchiveTextMetadata::readArchiveTextMetadata( distributionPath );
	CHECK( distribution.ok() );
	CHECK( distribution.metadata.title == QStringLiteral( "Distribution" ) );
	CHECK( distribution.source == QStringLiteral( "README.txt" ) );

	// Oversized text members are skipped rather than decompressed.
	const QString hugePath = directory.filePath( QStringLiteral( "huge.zip" ) );
	CHECK( createZip( hugePath, {
		{ QStringLiteral( "huge.txt" ),
			QByteArray( int( ArchiveTextMetadata::MaxTextBytes ) + 1, 'T' ) },
	} ) );
	const Result huge = ArchiveTextMetadata::readArchiveTextMetadata( hugePath );
	CHECK( !huge.ok() );
	CHECK( huge.status == Status::NoMetadata );

	// Non-text members alone produce no metadata.
	const QString binaryPath = directory.filePath( QStringLiteral( "binary.zip" ) );
	CHECK( createZip( binaryPath, {
		{ QStringLiteral( "data.bin" ), QByteArray( "binary" ) },
	} ) );
	const Result binary = ArchiveTextMetadata::readArchiveTextMetadata( binaryPath );
	CHECK( !binary.ok() );
	CHECK( binary.status == Status::NoMetadata );

	// Malformed archives fail cleanly.
	const QString brokenPath = directory.filePath( QStringLiteral( "broken.zip" ) );
	CHECK( writeFile( brokenPath, QByteArray( "this is not a zip" ) ) );
	const Result broken = ArchiveTextMetadata::readArchiveTextMetadata( brokenPath );
	CHECK( !broken.ok() );
	CHECK( broken.status == Status::CantOpen );

	const Result missing = ArchiveTextMetadata::readArchiveTextMetadata(
		directory.filePath( QStringLiteral( "missing.zip" ) ) );
	CHECK( !missing.ok() );
	CHECK( missing.status == Status::NotFound );

	// Non-container paths are rejected before touching the filesystem.
	const Result notArchive = ArchiveTextMetadata::readArchiveTextMetadata(
		directory.filePath( QStringLiteral( "mymap.wad" ) ) );
	CHECK( !notArchive.ok() );
	CHECK( notArchive.status == Status::NotArchive );

	CHECK( ArchiveTextMetadata::isMetadataTextName( QStringLiteral( "README.TXT" ) ) );
	CHECK( ArchiveTextMetadata::isMetadataTextName( QStringLiteral( "WADINFO" ) ) );
	CHECK( !ArchiveTextMetadata::isMetadataTextName( QStringLiteral( "README.md" ) ) );
}

#endif // ARCHIVE_TEXT_METADATA_HAS_MINIZIP

} // namespace


int main( int argc, char ** argv )
{
	QCoreApplication application( argc, argv );

	testClassicHeader();
	testDescriptionStopping();
	testMalformedAndLimits();
	testDecoding();
	testDateAndIdentity();
	testSidecar();

#if defined(ARCHIVE_TEXT_METADATA_HAS_MINIZIP)
	testArchive();
#else
	std::fprintf( stderr, "minizip not available; ZIP tests skipped\n" );
#endif

	if (failures != 0)
	{
		std::fprintf( stderr, "%d check(s) failed\n", failures );
		return 1;
	}

	std::printf( "All ArchiveTextMetadata checks passed\n" );
	return 0;
}