//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: synthetic tests for the embedded TITLEPIC artwork extractor
//
// Builds small WAD/PK3 fixtures in a temporary directory and verifies that only bounded, valid PNG data is accepted.
//   ./Tests/TitleArtwork/run_tests.sh
//======================================================================================================================

#include "Utils/TitleArtwork.hpp"

#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include <cstdio>

#include <minizip/zip.h>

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

void appendLittleEndian32( QByteArray & out, quint32 value )
{
	out.append( char( value & 0xFF ) );
	out.append( char( (value >> 8) & 0xFF ) );
	out.append( char( (value >> 16) & 0xFF ) );
	out.append( char( (value >> 24) & 0xFF ) );
}

void appendBigEndian32( QByteArray & out, quint32 value )
{
	out.append( char( (value >> 24) & 0xFF ) );
	out.append( char( (value >> 16) & 0xFF ) );
	out.append( char( (value >> 8) & 0xFF ) );
	out.append( char( value & 0xFF ) );
}

QByteArray encodeImage( const QImage & image, const char * format )
{
	QBuffer buffer;
	if (!buffer.open( QIODevice::WriteOnly ))
		return QByteArray();
	if (!image.save( &buffer, format ))
		return QByteArray();
	return buffer.data();
}

/// A structurally valid PNG signature/IHDR with caller-controlled dimensions and no real pixel data.
QByteArray makePngHeader( quint32 width, quint32 height )
{
	static const unsigned char signature [8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };

	QByteArray png;
	png.append( reinterpret_cast< const char * >( signature ), int( sizeof(signature) ) );
	appendBigEndian32( png, 13 );  // IHDR payload length
	png.append( "IHDR", 4 );
	appendBigEndian32( png, width );
	appendBigEndian32( png, height );
	png.append( char( 8 ) );   // bit depth
	png.append( char( 6 ) );   // color type: RGBA
	png.append( char( 0 ) );   // compression
	png.append( char( 0 ) );   // filter
	png.append( char( 0 ) );   // interlace
	png.append( QByteArray( 4, '\0' ) );  // CRC is irrelevant, the header is rejected before decoding
	return png;
}

QByteArray makeWad( const QByteArray & lumpName, const QByteArray & lumpData )
{
	const quint32 dataOffset = 12;
	const quint32 directoryOffset = dataOffset + quint32( lumpData.size() );

	QByteArray wad;
	wad.append( "PWAD", 4 );
	appendLittleEndian32( wad, 1 );
	appendLittleEndian32( wad, directoryOffset );
	wad.append( lumpData );
	appendLittleEndian32( wad, dataOffset );
	appendLittleEndian32( wad, quint32( lumpData.size() ) );

	QByteArray paddedName = lumpName.left( 8 );
	paddedName.resize( 8 );
	wad.append( paddedName );

	return wad;
}

QByteArray makeRawWad( quint32 numLumps, quint32 directoryOffset, const QByteArray & body )
{
	QByteArray wad;
	wad.append( "PWAD", 4 );
	appendLittleEndian32( wad, numLumps );
	appendLittleEndian32( wad, directoryOffset );
	wad.append( body );
	return wad;
}

QByteArray makeWadDirectoryEntry( quint32 dataOffset, quint32 size, const QByteArray & name )
{
	QByteArray entry;
	appendLittleEndian32( entry, dataOffset );
	appendLittleEndian32( entry, size );
	QByteArray paddedName = name.left( 8 );
	paddedName.resize( 8 );
	entry.append( paddedName );
	return entry;
}

QString writeFile( const QTemporaryDir & dir, const QString & name, const QByteArray & data )
{
	const QString path = dir.filePath( name );
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly ))
		return QString();
	file.write( data );
	file.close();
	return path;
}

bool writeZip( const QString & path, const QByteArray & entryName, const QByteArray & data )
{
	zipFile zip = zipOpen( path.toUtf8().constData(), APPEND_STATUS_CREATE );
	if (!zip)
		return false;

	bool ok = zipOpenNewFileInZip( zip, entryName.constData(), nullptr,
	                               nullptr, 0, nullptr, 0, nullptr, 0, 0 ) == ZIP_OK;
	if (ok)
		ok = zipWriteInFileInZip( zip, data.constData(), unsigned( data.size() ) ) == ZIP_OK;
	if (ok)
		ok = zipCloseFileInZip( zip ) == ZIP_OK;
	if (zipClose( zip, nullptr ) != ZIP_OK)
		ok = false;
	return ok;
}

void testValidPngInWad( const QTemporaryDir & dir )
{
	const QImage source = [] {
		QImage image( 7, 5, QImage::Format_ARGB32 );
		image.fill( QColor( 12, 34, 56 ) );
		return image;
	}();
	const QByteArray png = encodeImage( source, "PNG" );
	CHECK( !png.isEmpty() );

	const QString path = writeFile( dir, "valid.wad", makeWad( "TITLEPIC", png ) );
	CHECK( !path.isEmpty() );

	const QImage result = doom::extractTitleArtwork( path );
	CHECK( !result.isNull() );
	CHECK( result.width() == 7 );
	CHECK( result.height() == 5 );
	CHECK( result.pixelColor( 0, 0 ) == QColor( 12, 34, 56 ) );
}

void testValidPngInZip( const QTemporaryDir & dir )
{
	const QImage source = [] {
		QImage image( 3, 4, QImage::Format_ARGB32 );
		image.fill( QColor( 200, 10, 90 ) );
		return image;
	}();
	const QByteArray png = encodeImage( source, "PNG" );
	CHECK( !png.isEmpty() );

	const QString path = dir.filePath( "valid.pk3" );
	CHECK( writeZip( path, "graphics/TITLEPIC.png", png ) );

	const QImage result = doom::extractTitleArtwork( path );
	CHECK( !result.isNull() );
	CHECK( result.width() == 3 );
	CHECK( result.height() == 4 );
	CHECK( result.pixelColor( 1, 1 ) == QColor( 200, 10, 90 ) );
}

void testMalformedWadDirectory( const QTemporaryDir & dir )
{
	// The directory points past the end of the file.
	const QString outOfRange = writeFile( dir, "dir-out-of-range.wad",
	                                      makeRawWad( 1, 0xFFFFFFF0u, QByteArray( 16, '\0' ) ) );
	CHECK( !outOfRange.isEmpty() );
	CHECK( doom::extractTitleArtwork( outOfRange ).isNull() );

	// The lump count is absurd and must be rejected before allocating a directory.
	const QString hugeCount = writeFile( dir, "huge-count.wad",
	                                     makeRawWad( 0xFFFFFFFFu, 12, QByteArray( 16, '\0' ) ) );
	CHECK( !hugeCount.isEmpty() );
	CHECK( doom::extractTitleArtwork( hugeCount ).isNull() );

	// A directory entry points past the end of the file.
	QByteArray body = "ABCD";
	body.append( makeWadDirectoryEntry( 0xFFFFFF00u, 10, "TITLEPIC" ) );
	const QString lumpOutOfRange = writeFile( dir, "lump-out-of-range.wad",
	                                          makeRawWad( 1, 12 + 4, body ) );
	CHECK( !lumpOutOfRange.isEmpty() );
	CHECK( doom::extractTitleArtwork( lumpOutOfRange ).isNull() );
}

void testUnsupportedImages( const QTemporaryDir & dir )
{
	// A classic flat 320x200 paletted Doom patch is deliberately out of scope.
	QByteArray patch( 320 * 200, '\0' );
	patch[0] = char( 0x40 );
	patch[1] = char( 0x01 );
	const QString patchPath = writeFile( dir, "paletted-patch.wad", makeWad( "TITLEPIC", patch ) );
	CHECK( !patchPath.isEmpty() );
	CHECK( doom::extractTitleArtwork( patchPath ).isNull() );

	// A valid BMP is still an unsupported image format.
	QImage bmpSource( 4, 4, QImage::Format_ARGB32 );
	bmpSource.fill( QColor( 1, 2, 3 ) );
	const QByteArray bmp = encodeImage( bmpSource, "BMP" );
	CHECK( !bmp.isEmpty() );
	const QString bmpPath = writeFile( dir, "unsupported-bmp.wad", makeWad( "TITLEPIC", bmp ) );
	CHECK( !bmpPath.isEmpty() );
	CHECK( doom::extractTitleArtwork( bmpPath ).isNull() );
}

void testOversizedDimensions( const QTemporaryDir & dir )
{
	// Both dimensions are within the per-axis limit but the pixel count is not.
	const QByteArray pixelBomb = makePngHeader( 5000, 5000 );
	CHECK( !pixelBomb.isEmpty() );
	const QString pixelBombPath = writeFile( dir, "pixel-bomb.wad", makeWad( "TITLEPIC", pixelBomb ) );
	CHECK( !pixelBombPath.isEmpty() );
	CHECK( doom::extractTitleArtwork( pixelBombPath ).isNull() );

	// A single dimension is far beyond the per-axis limit.
	const QByteArray dimensionBomb = makePngHeader( 100000, 100000 );
	const QString dimensionBombPath = writeFile( dir, "dimension-bomb.wad",
	                                             makeWad( "TITLEPIC", dimensionBomb ) );
	CHECK( !dimensionBombPath.isEmpty() );
	CHECK( doom::extractTitleArtwork( dimensionBombPath ).isNull() );

	// The same limits apply to archive members.
	const QString zipPath = dir.filePath( "pixel-bomb.pk3" );
	CHECK( writeZip( zipPath, "TITLEPIC.png", pixelBomb ) );
	CHECK( doom::extractTitleArtwork( zipPath ).isNull() );
}

void testNullFallbacks( const QTemporaryDir & dir )
{
	// Missing file.
	CHECK( doom::extractTitleArtwork( dir.filePath( "does-not-exist.wad" ) ).isNull() );

	// Empty file.
	const QString emptyPath = writeFile( dir, "empty.wad", QByteArray() );
	CHECK( !emptyPath.isEmpty() );
	CHECK( doom::extractTitleArtwork( emptyPath ).isNull() );

	// Valid WAD without a TITLEPIC lump.
	const QString noTitlePath = writeFile( dir, "no-title.wad",
	                                       makeWad( "PLAYPAL", QByteArray( 768, '\0' ) ) );
	CHECK( !noTitlePath.isEmpty() );
	CHECK( doom::extractTitleArtwork( noTitlePath ).isNull() );

	// Valid ZIP without a TITLEPIC member.
	const QString noTitleZip = dir.filePath( "no-title.pk3" );
	CHECK( writeZip( noTitleZip, "README.txt", QByteArray( "nothing here" ) ) );
	CHECK( doom::extractTitleArtwork( noTitleZip ).isNull() );

	// Empty path.
	CHECK( doom::extractTitleArtwork( QString() ).isNull() );
}

} // namespace

int main( int argc, char * argv [] )
{
	QCoreApplication app( argc, argv );

	QString tempBase = qEnvironmentVariable( "DRP_TEST_TMP" );
	if (tempBase.isEmpty())
		tempBase = QStringLiteral( "/var/tmp/drp-qt6-build" );
	QDir().mkpath( tempBase );

	QTemporaryDir tempDir( tempBase + QStringLiteral("/doomrunnerplus-titleartwork-XXXXXX") );
	if (!tempDir.isValid())
	{
		std::fprintf( stderr, "FAIL cannot create temporary directory under %s\n", qPrintable( tempBase ) );
		return 1;
	}

	testValidPngInWad( tempDir );
	testValidPngInZip( tempDir );
	testMalformedWadDirectory( tempDir );
	testUnsupportedImages( tempDir );
	testOversizedDimensions( tempDir );
	testNullFallbacks( tempDir );

	if (failures == 0)
		std::printf( "All TitleArtwork tests passed.\n" );
	else
		std::printf( "%d TitleArtwork test(s) failed.\n", failures );

	return failures == 0 ? 0 : 1;
}
