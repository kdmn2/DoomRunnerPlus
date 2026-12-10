//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: bounded parsing and checksum tests for CacowardsCatalog.hpp
//
// Uses only QtCore, so it can be built without the rest of DoomRunnerUI:
//   ./Tests/CacowardsCatalog/run_qt_test.sh
//======================================================================================================================

#include "CacowardsCatalog.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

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

using CacowardsCatalog::Catalog;
using CacowardsCatalog::MatchOptions;
using CacowardsCatalog::Reference;

const char * const validCatalog = R"JSON(
{
  "formatVersion": 1,
  "source": { "revision": "test-revision" },
  "references": [
    {
      "id": 42,
      "archivePath": "levels/doom2/a-c/abc.zip",
      "size": 3,
      "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
      "crc32": 891568578
    }
  ],
  "collections": [
    {
      "id": "cacowards-2004",
      "name": "Cacowards 2004",
      "year": 2004,
      "entries": [
        { "title": "ABC", "author": "Tester", "id": 42 }
      ]
    }
  ]
}
)JSON";

QByteArray withReferenceText( const QByteArray & referenceText )
{
	return QByteArray(R"JSON({
		"formatVersion": 1,
		"references": [ )JSON") + referenceText + R"JSON( ]
	})JSON";
}

void testArchivePaths()
{
	const char * valid [] = {
		"levels/doom2/a-c/abc.zip",
		"themes/one.zip",
		"a/b/c/X.ZIP",
	};
	const char * invalid [] = {
		"",
		"/levels/doom2/abc.zip",
		"../abc.zip",
		"levels/../abc.zip",
		"levels//abc.zip",
		"levels/./abc.zip",
		"levels\\abc.zip",
		"levels/abc.rar",
		"levels/abc.zip ",
		"levels/\xC3\xA4bc.zip",
		"levels/a:b.zip",
		"levels/a?b.zip",
	};
	for (const char * path : valid)
		CHECK( CacowardsCatalog::validArchivePath( QString::fromLatin1( path ) ) );
	for (const char * path : invalid)
		CHECK( !CacowardsCatalog::validArchivePath( QString::fromLatin1( path ) ) );
}

void testAutosortArchiveSubDir()
{
	// The placeholder label and an empty category both mean "unknown".
	CHECK( CacowardsCatalog::isUncategorizedCategory( QStringLiteral( "Uncategorized" ) ) );
	CHECK( CacowardsCatalog::isUncategorizedCategory( QString() ) );
	CHECK( !CacowardsCatalog::isUncategorizedCategory( QStringLiteral( "Winners" ) ) );

	// Autosort off: flat target directory.
	CHECK( CacowardsCatalog::autosortArchiveSubDir( 2004, QStringLiteral( "Winners" ), false ).isEmpty() );
	CHECK( CacowardsCatalog::autosortArchiveSubDir( 2004, QString(), false ).isEmpty() );

	// Known categories keep their own folder.
	CHECK( CacowardsCatalog::autosortArchiveSubDir( 2004, QStringLiteral( "Winners" ), true )
		== QStringLiteral( "Cacowards/2004/Winners" ) );
	CHECK( CacowardsCatalog::autosortArchiveSubDir( 2004, QStringLiteral( "Runners-Up" ), true )
		== QStringLiteral( "Cacowards/2004/Runners-Up" ) );

	// Unknown categories go directly under the year, without a fabricated folder.
	CHECK( CacowardsCatalog::autosortArchiveSubDir( 2004, QStringLiteral( "Uncategorized" ), true )
		== QStringLiteral( "Cacowards/2004" ) );
	CHECK( CacowardsCatalog::autosortArchiveSubDir( 2004, QString(), true )
		== QStringLiteral( "Cacowards/2004" ) );

	// The pre-adjustment layout is recognized only for unknown categories.
	CHECK( CacowardsCatalog::legacyUncategorizedSubDir( 2004, QStringLiteral( "Uncategorized" ) )
		== QStringLiteral( "Cacowards/2004/Uncategorized" ) );
	CHECK( CacowardsCatalog::legacyUncategorizedSubDir( 2004, QString() )
		== QStringLiteral( "Cacowards/2004/Uncategorized" ) );
	CHECK( CacowardsCatalog::legacyUncategorizedSubDir( 2004, QStringLiteral( "Winners" ) ).isEmpty() );
}

void testCatalogParsing()
{
	Catalog catalog;
	QString error;
	CHECK( CacowardsCatalog::parseCatalog( QByteArray( validCatalog ), catalog, &error ) );
	CHECK( error.isEmpty() );
	CHECK( catalog.isValid() );
	CHECK( catalog.references.size() == 1 );
	CHECK( catalog.collections.size() == 1 );
	CHECK( catalog.sourceRevision == QLatin1String("test-revision") );

	const Reference * reference = catalog.find( 42 );
	CHECK( reference != nullptr );
	if (reference)
	{
		CHECK( reference->id == 42 );
		CHECK( reference->size == 3 );
		CHECK( reference->sha256.size() == 32 );
		CHECK( reference->hasCrc32 );
		CHECK( reference->crc32 == 891568578u );
		CHECK( reference->isValid() );
	}

	CHECK( catalog.collections[ 0 ].entries.size() == 1 );
	CHECK( catalog.collections[ 0 ].entries[ 0 ].reference.id == 42 );

	// A duplicate with exactly the same fields is how a shared archive appears.
	Catalog duplicate;
	CHECK( CacowardsCatalog::parseCatalog(
		withReferenceText( R"JSON(
			{ "id": 42, "archivePath": "levels/doom2/a-c/abc.zip", "size": 3,
			  "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "crc32": 891568578 },
			{ "id": 42, "archivePath": "levels/doom2/a-c/abc.zip", "size": 3,
			  "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "crc32": 891568578 }
		)JSON" ),
		duplicate, &error ) );
	CHECK( duplicate.references.size() == 1 );

	// A conflicting duplicate must not be silently resolved.
	Catalog conflict;
	CHECK( !CacowardsCatalog::parseCatalog(
		withReferenceText( R"JSON(
			{ "id": 42, "archivePath": "levels/doom2/a-c/abc.zip", "size": 3,
			  "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "crc32": 891568578 },
			{ "id": 42, "archivePath": "levels/doom2/a-c/abc.zip", "size": 4,
			  "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "crc32": 891568578 }
		)JSON" ),
		conflict, &error ) );
	CHECK( error.contains( QLatin1String("conflicting duplicate") ) );

	// Unsafe path, bad digest, oversize size, bad format version and malformed JSON.
	Catalog rejected;
	CHECK( !CacowardsCatalog::parseCatalog(
		withReferenceText( R"JSON({ "id": 42, "archivePath": "/levels/abc.zip", "size": 3,
			"sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" })JSON" ),
		rejected, &error ) );
	CHECK( !CacowardsCatalog::parseCatalog(
		withReferenceText( R"JSON({ "id": 42, "archivePath": "levels/abc.zip", "size": 3,
			"sha256": "not-hex" })JSON" ),
		rejected, &error ) );
	CHECK( !CacowardsCatalog::parseCatalog(
		withReferenceText( R"JSON({ "id": 42, "archivePath": "levels/abc.zip", "size": 1e300,
			"sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" })JSON" ),
		rejected, &error ) );
	CHECK( !CacowardsCatalog::parseCatalog( QByteArray(
		R"JSON({ "formatVersion": 2, "references": [] })JSON" ), rejected, &error ) );
	CHECK( !CacowardsCatalog::parseCatalog( QByteArray( "{not json" ), rejected, &error ) );
	CHECK( !CacowardsCatalog::parseCatalog( QByteArray( "[]" ), rejected, &error ) );
	CHECK( !CacowardsCatalog::parseCatalog(
		QByteArray( int( CacowardsCatalog::MaxCatalogBytes + 1 ), 'x' ), rejected, &error ) );

	// Collection references must exist, and one collection must not repeat an ID.
	CHECK( !CacowardsCatalog::parseCatalog( QByteArray(R"JSON({
		"formatVersion": 1,
		"references": [{ "id": 1, "archivePath": "a.zip", "size": 1,
			"sha256": "0000000000000000000000000000000000000000000000000000000000000000" }],
		"collections": [{ "id": "cacowards-2004", "name": "x", "year": 2004,
			"entries": [{ "title": "x", "author": "", "id": 2 }] }]
	})JSON" ), rejected, &error ) );
	CHECK( !CacowardsCatalog::parseCatalog( QByteArray(R"JSON({
		"formatVersion": 1,
		"references": [{ "id": 1, "archivePath": "a.zip", "size": 1,
			"sha256": "0000000000000000000000000000000000000000000000000000000000000000" }],
		"collections": [{ "id": "cacowards-2004", "name": "x", "year": 2004,
			"entries": [{ "title": "x", "author": "", "id": 1 }, { "title": "y", "author": "", "id": 1 }] }]
	})JSON" ), rejected, &error ) );

	QByteArray uppercaseDigest;
	CHECK( CacowardsCatalog::parseSha256Hex(
		QStringLiteral("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"),
		uppercaseDigest ) );
	CHECK( uppercaseDigest.size() == 32 );
}

void testFileChecksums()
{
	QTemporaryDir directory;
	CHECK( directory.isValid() );
	const QString path = directory.filePath( QStringLiteral("abc.zip") );

	QFile file( path );
	CHECK( file.open( QIODevice::WriteOnly ) );
	CHECK( file.write( "abc", 3 ) == 3 );
	file.close();

	Catalog catalog;
	QString error;
	CHECK( CacowardsCatalog::parseCatalog( QByteArray( validCatalog ), catalog, &error ) );
	const Reference reference = catalog.references.value( 42 );

	QByteArray digest;
	CHECK( CacowardsCatalog::sha256OfFile( path, digest, &error ) );
	CHECK( digest == reference.sha256 );
	CHECK( CacowardsCatalog::sha256Hex( digest )
		== QStringLiteral("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") );

	quint32 crc = 0;
	CHECK( CacowardsCatalog::crc32OfFile( path, crc, &error ) );
	CHECK( crc == 891568578u );

	CHECK( CacowardsCatalog::matches( reference, path, &error ) );
	CHECK( CacowardsCatalog::matches( reference, path, MatchOptions{ true }, &error ) );

	// Same size, different bytes: SHA-256 must catch it.
	CHECK( file.open( QIODevice::WriteOnly | QIODevice::Truncate ) );
	CHECK( file.write( "abd", 3 ) == 3 );
	file.close();
	CHECK( !CacowardsCatalog::matches( reference, path, &error ) );
	CHECK( error.contains( QLatin1String("SHA-256 mismatch") ) );

	// Size is checked before hashing.
	CHECK( file.open( QIODevice::WriteOnly | QIODevice::Append ) );
	CHECK( file.write( "x", 1 ) == 1 );
	file.close();
	CHECK( !CacowardsCatalog::matches( reference, path, &error ) );
	CHECK( error.contains( QLatin1String("size mismatch") ) );

	// Missing files fail cleanly.
	CHECK( !CacowardsCatalog::matches( reference, directory.filePath( QStringLiteral("missing.zip") ), &error ) );
}

} // namespace


int main( int argc, char ** argv )
{
	QCoreApplication application( argc, argv );
	testArchivePaths();
	testAutosortArchiveSubDir();
	testCatalogParsing();
	testFileChecksums();

	if (failures != 0)
	{
		std::fprintf( stderr, "%d check(s) failed\n", failures );
		return 1;
	}
	std::printf( "All CacowardsCatalog checks passed\n" );
	return 0;
}