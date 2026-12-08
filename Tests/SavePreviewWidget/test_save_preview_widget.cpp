//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: offscreen Qt Widgets tests for Sources/Widgets/SavePreviewWidget.hpp
//
// Build and run:
//   ./Tests/SavePreviewWidget/run_tests.sh
//
// Every fixture is synthesized in a temporary directory: real ZIP archives are written with minizip and real PNGs
// with zlib.  No user save, setting, image or network resource is touched.  The widget is driven on the offscreen
// platform; the asynchronous reader/decode path is exercised through the normal Qt event loop.
//======================================================================================================================

#include "Widgets/SavePreviewWidget.hpp"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLayoutItem>
#include <QPixmap>
#include <QString>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <minizip/zip.h>
#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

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

//----------------------------------------------------------------------------------------------------------------------
// event-loop helpers

/// Spins the event loop until predicate() is true or the timeout expires.
bool waitFor( const std::function< bool() > & predicate, int timeoutMs = 5000 )
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < timeoutMs)
	{
		QCoreApplication::processEvents( QEventLoop::AllEvents, 25 );
		if (predicate())
			return true;
	}
	return predicate();
}

void spinFor( int milliseconds )
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < milliseconds)
		QCoreApplication::processEvents( QEventLoop::AllEvents, 25 );
}

//----------------------------------------------------------------------------------------------------------------------
// widget accessors (production file stays read-only; labels are reached through its layout/object names)

QLabel * imageLabel( SavePreviewWidget & widget )
{
	return widget.findChild< QLabel * >( QStringLiteral("savePreviewImage") );
}

QLabel * titleLabel( SavePreviewWidget & widget )
{
	auto * root = qobject_cast< QHBoxLayout * >( widget.layout() );
	if (!root || !root->itemAt( 1 ))
		return nullptr;
	auto * textLayout = root->itemAt( 1 )->layout();
	if (!textLayout || !textLayout->itemAt( 0 ))
		return nullptr;
	return qobject_cast< QLabel * >( textLayout->itemAt( 0 )->widget() );
}

QLabel * detailLabel( SavePreviewWidget & widget )
{
	auto * root = qobject_cast< QHBoxLayout * >( widget.layout() );
	if (!root || !root->itemAt( 1 ))
		return nullptr;
	auto * textLayout = root->itemAt( 1 )->layout();
	if (!textLayout || !textLayout->itemAt( 1 ))
		return nullptr;
	return qobject_cast< QLabel * >( textLayout->itemAt( 1 )->widget() );
}

bool hasPixmap( const QLabel * label )
{
#if QT_VERSION >= QT_VERSION_CHECK( 6, 0, 0 )
	return !label->pixmap().isNull();
#else
	const QPixmap * pixmap = label->pixmap();
	return pixmap && !pixmap->isNull();
#endif
}

QPixmap currentPixmap( const QLabel * label )
{
#if QT_VERSION >= QT_VERSION_CHECK( 6, 0, 0 )
	return label->pixmap();
#else
	const QPixmap * pixmap = label->pixmap();
	return pixmap ? *pixmap : QPixmap();
#endif
}

//----------------------------------------------------------------------------------------------------------------------
// byte / fixture helpers

bool writeBytes( const QString & path, const QByteArray & bytes )
{
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
		return false;
	return file.write( bytes ) == bytes.size();
}

QByteArray bigEndian32( quint32 value )
{
	QByteArray bytes( 4, '\0' );
	bytes[0] = char( ( value >> 24 ) & 0xFF );
	bytes[1] = char( ( value >> 16 ) & 0xFF );
	bytes[2] = char( ( value >> 8 ) & 0xFF );
	bytes[3] = char( value & 0xFF );
	return bytes;
}

struct ZipEntry
{
	QByteArray name;
	QByteArray data;
	bool store = true;
};

bool createZip( const QString & path, const std::vector< ZipEntry > & entries )
{
	zipFile zip = zipOpen( path.toUtf8().constData(), APPEND_STATUS_CREATE );
	if (!zip)
		return false;

	for (const ZipEntry & entry : entries)
	{
		const int method = entry.store ? 0 : Z_DEFLATED;
		if (zipOpenNewFileInZip( zip, entry.name.constData(), nullptr,
		                         nullptr, 0, nullptr, 0, nullptr,
		                         method, Z_DEFAULT_COMPRESSION ) != ZIP_OK)
		{
			zipClose( zip, nullptr );
			return false;
		}

		if (!entry.data.isEmpty()
		    && zipWriteInFileInZip( zip, entry.data.constData(),
		                            static_cast< unsigned >( entry.data.size() ) ) != ZIP_OK)
		{
			zipCloseFileInZip( zip );
			zipClose( zip, nullptr );
			return false;
		}

		if (zipCloseFileInZip( zip ) != ZIP_OK)
		{
			zipClose( zip, nullptr );
			return false;
		}
	}

	return zipClose( zip, nullptr ) == ZIP_OK;
}

QString writeSave( const QTemporaryDir & dir, const QString & name,
                   const std::vector< ZipEntry > & entries )
{
	const QString path = dir.filePath( name );
	CHECK( createZip( path, entries ) );
	return path;
}

void appendPngChunk( QByteArray & png, const char * type, const QByteArray & data )
{
	png.append( bigEndian32( static_cast< quint32 >( data.size() ) ) );
	const int typeOffset = png.size();
	png.append( type, 4 );
	png.append( data );

	uLong crc = crc32( 0L, Z_NULL, 0 );
	crc = crc32( crc, reinterpret_cast< const Bytef * >( png.constData() + typeOffset ),
	             static_cast< uInt >( 4 + data.size() ) );
	png.append( bigEndian32( static_cast< quint32 >( crc ) ) );
}

/// Builds a genuinely decodable RGBA PNG with the requested dimensions.
QByteArray makeValidPng( int width, int height )
{
	QByteArray png;
	png.append( "\x89PNG\r\n\x1a\n", 8 );

	QByteArray ihdr;
	ihdr.append( bigEndian32( static_cast< quint32 >( width ) ) );
	ihdr.append( bigEndian32( static_cast< quint32 >( height ) ) );
	ihdr.append( char( 8 ) );   // bit depth
	ihdr.append( char( 6 ) );   // colour type: RGBA
	ihdr.append( char( 0 ) );   // compression
	ihdr.append( char( 0 ) );   // filter
	ihdr.append( char( 0 ) );   // interlace
	appendPngChunk( png, "IHDR", ihdr );

	QByteArray raw;
	raw.reserve( height * ( 1 + width * 4 ) );
	for (int y = 0; y < height; ++y)
	{
		raw.append( char( 0 ) );   // filter: none
		for (int x = 0; x < width; ++x)
		{
			raw.append( char( 0x20 + ( x & 0x3F ) ) );
			raw.append( char( 0x40 + ( y & 0x3F ) ) );
			raw.append( char( 0x80 ) );
			raw.append( char( 0xFF ) );
		}
	}

	uLongf compressedSize = compressBound( static_cast< uLong >( raw.size() ) );
	QByteArray compressed( int( compressedSize ), '\0' );
	const int result = compress2( reinterpret_cast< Bytef * >( compressed.data() ), &compressedSize,
	                              reinterpret_cast< const Bytef * >( raw.constData() ),
	                              static_cast< uLong >( raw.size() ), Z_BEST_COMPRESSION );
	if (result != Z_OK)
		return {};
	compressed.resize( int( compressedSize ) );
	appendPngChunk( png, "IDAT", compressed );
	appendPngChunk( png, "IEND", QByteArray() );

	return png;
}

//----------------------------------------------------------------------------------------------------------------------
// test cases

void testPlainTextMetadataAndBoundedImage( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	const QString rawTitle = QStringLiteral("Save <b>Title</b> & <i>literal</i>");
	const QByteArray json = QByteArray( "{\"Title\":\"Save <b>Title</b> & <i>literal</i>\","
	                                    "\"Current Map\":\"MAP01\",\"Engine\":\"GZDoom\"}" );
	const QByteArray png = makeValidPng( 800, 100 );
	CHECK( !png.isEmpty() );

	const QString path = writeSave( dir, QStringLiteral("plain text.zds"), {
		{ "info.json", json },
		{ "savepic.png", png },
	} );

	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );
	CHECK( image && title && detail );
	if (!image || !title || !detail)
		return;

	widget.setSaveFile( path );
	CHECK( !widget.isHidden() );   // the loading state is already visible
	CHECK( detail->text().contains( QStringLiteral("Loading save preview...") ) );

	CHECK( waitFor( [ detail ] {
		return !detail->text().contains( QStringLiteral("Loading save preview...") );
	} ) );

	// Metadata is shown verbatim, not interpreted as rich text.
	CHECK( title->textFormat() == Qt::PlainText );
	CHECK( detail->textFormat() == Qt::PlainText );
	CHECK( title->text() == rawTitle );
	CHECK( detail->text() == QStringLiteral("Map: MAP01  |  Engine: GZDoom") );

	// 800x100 must be scaled into the 256x192 box with the 8:1 aspect preserved.
	CHECK( hasPixmap( image ) );
	const QPixmap pixmap = currentPixmap( image );
	CHECK( !pixmap.isNull() );
	CHECK( pixmap.width() == 256 );
	CHECK( pixmap.height() == 32 );
	const double aspect = pixmap.height() > 0
		? double( pixmap.width() ) / double( pixmap.height() )
		: 0.0;
	CHECK( aspect > 7.9 && aspect < 8.1 );
	CHECK( image->text().isEmpty() );

	// A 4:3 image is bounded by both axes: 640x480 -> 256x192.
	const QString boxedPath = writeSave( dir, QStringLiteral("boxed.zds"), {
		{ "info.json", QByteArray( "{\"Title\":\"Boxed Image\"}" ) },
		{ "savepic.png", makeValidPng( 640, 480 ) },
	} );
	widget.setSaveFile( boxedPath );
	CHECK( waitFor( [ title ] {
		return title->text() == QStringLiteral("Boxed Image");
	} ) );
	const QPixmap boxed = currentPixmap( image );
	CHECK( !boxed.isNull() );
	CHECK( boxed.width() == 256 );
	CHECK( boxed.height() == 192 );
}

void testMetadataOnlyFallback( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	const QString path = writeSave( dir, QStringLiteral("metadata-only.zds"), {
		{ "info.json", QByteArray( "{\"Title\":\"Metadata Only\",\"Current Map\":\"MAP02\"}" ) },
	} );

	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );

	widget.setSaveFile( path );
	CHECK( waitFor( [ detail ] {
		return detail->text().contains( QStringLiteral("No preview image") );
	} ) );

	CHECK( !widget.isHidden() );
	CHECK( title->text() == QStringLiteral("Metadata Only") );
	CHECK( detail->text() == QStringLiteral("Map: MAP02  |  No preview image") );
	CHECK( image->text() == QStringLiteral("No preview image") );
	CHECK( !hasPixmap( image ) );
}

void testMalformedMetadataKeepsImage( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	const QByteArray png = makeValidPng( 2, 2 );
	const QString path = writeSave( dir, QStringLiteral("broken-metadata.zds"), {
		{ "info.json", QByteArray( "{\"Title\":\"truncated\"" ) },
		{ "savepic.png", png },
	} );

	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );

	widget.setSaveFile( path );
	CHECK( waitFor( [ detail ] {
		return detail->text().contains( QStringLiteral("No save metadata") );
	} ) );

	CHECK( !widget.isHidden() );
	CHECK( title->text() == QStringLiteral("broken-metadata") );
	CHECK( detail->text() == QStringLiteral("No save metadata") );
	CHECK( hasPixmap( image ) );
	const QPixmap pixmap = currentPixmap( image );
	CHECK( pixmap.width() == 2 );
	CHECK( pixmap.height() == 2 );
}

void testMalformedAndOrdinarySaveFallback( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );

	const QString brokenPath = dir.filePath( QStringLiteral("broken save.zds") );
	CHECK( writeBytes( brokenPath, QByteArray( "this is not a zip archive" ) ) );

	widget.setSaveFile( brokenPath );
	CHECK( waitFor( [ detail ] {
		return detail->text().contains( QStringLiteral("Not a readable .zds archive") );
	} ) );

	CHECK( !widget.isHidden() );
	CHECK( title->text() == QStringLiteral("broken save") );
	CHECK( image->text() == QStringLiteral("No preview image") );
	CHECK( !hasPixmap( image ) );

	// A valid ZIP with neither target member.
	const QString emptyPath = writeSave( dir, QStringLiteral("no-preview.zds"), {
		{ "globals.json", QByteArray( "{}" ) },
		{ "readme.txt", QByteArray( "hello" ) },
	} );
	widget.setSaveFile( emptyPath );
	CHECK( waitFor( [ detail ] {
		return detail->text().contains( QStringLiteral("No preview information in this save") );
	} ) );
	CHECK( title->text() == QStringLiteral("no-preview") );
	CHECK( !hasPixmap( image ) );

	// An ordinary (non-.zds) save must hide the panel and clear it.
	const QString ordinaryPath = dir.filePath( QStringLiteral("ordinary.sav") );
	CHECK( writeBytes( ordinaryPath, QByteArray( "ordinary save bytes" ) ) );

	widget.setSaveFile( ordinaryPath );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );
	CHECK( image->text().isEmpty() );
	CHECK( !hasPixmap( image ) );
}

void testInactiveAndNonZdsHiding( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );

	const QString path = writeSave( dir, QStringLiteral("inactive.zds"), {
		{ "info.json", QByteArray( "{\"Title\":\"Inactive Save\",\"Current Map\":\"MAP03\"}" ) },
	} );

	// Deactivating clears the presentation immediately.
	widget.setActive( false );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );

	// Selecting a .zds while inactive must not start a visible preview.
	widget.setSaveFile( path );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );

	// Reactivating shows the remembered selection.
	widget.setActive( true );
	CHECK( waitFor( [ title ] {
		return title->text() == QStringLiteral("Inactive Save");
	} ) );
	CHECK( !widget.isHidden() );

	// Non-.zds and empty paths hide and clear again.
	widget.setSaveFile( dir.filePath( QStringLiteral("ordinary.sav") ) );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );

	widget.setSaveFile( QString() );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( !hasPixmap( image ) );
}

void testRapidSelectionAndClearDiscardStaleResults( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );

	// A carries both a distinctive title and an image; B is metadata-only.
	const QString alphaPath = writeSave( dir, QStringLiteral("alpha.zds"), {
		{ "info.json", QByteArray( "{\"Title\":\"STALE-ALPHA\",\"Current Map\":\"MAP10\"}" ) },
		{ "savepic.png", makeValidPng( 800, 100 ) },
	} );
	const QString bravoPath = writeSave( dir, QStringLiteral("bravo.zds"), {
		{ "info.json", QByteArray( "{\"Title\":\"BRAVO\",\"Current Map\":\"MAP09\"}" ) },
	} );

	widget.setActive( true );

	// Select A and then B before either completion can be delivered.
	widget.setSaveFile( alphaPath );
	CHECK( detail->text().contains( QStringLiteral("Loading save preview...") ) );
	widget.setSaveFile( bravoPath );
	CHECK( detail->text().contains( QStringLiteral("Loading save preview...") ) );

	bool sawStaleTitle = false;
	bool sawStaleImage = false;
	QElapsedTimer selectionTimer;
	selectionTimer.start();
	while (selectionTimer.elapsed() < 5000 && title->text() != QStringLiteral("BRAVO"))
	{
		QCoreApplication::processEvents( QEventLoop::AllEvents, 25 );
		if (title->text() == QStringLiteral("STALE-ALPHA"))
			sawStaleTitle = true;
		if (hasPixmap( image ) && title->text() != QStringLiteral("BRAVO"))
			sawStaleImage = true;
	}

	CHECK( !sawStaleTitle );
	CHECK( !sawStaleImage );
	CHECK( title->text() == QStringLiteral("BRAVO") );
	CHECK( detail->text() == QStringLiteral("Map: MAP09  |  No preview image") );
	CHECK( !hasPixmap( image ) );

	// Clear while A is outstanding: the late completion must not repopulate the panel.
	widget.setSaveFile( alphaPath );
	CHECK( detail->text().contains( QStringLiteral("Loading save preview...") ) );
	widget.clearPreview();
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );
	CHECK( image->text().isEmpty() );

	spinFor( 500 );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );
	CHECK( !hasPixmap( image ) );

	// Deactivate while A is outstanding: no late result may appear, and reactivating reloads it.
	widget.setSaveFile( alphaPath );
	CHECK( detail->text().contains( QStringLiteral("Loading save preview...") ) );
	widget.setActive( false );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );

	spinFor( 500 );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );

	widget.setActive( true );
	CHECK( waitFor( [ title ] {
		return title->text() == QStringLiteral("STALE-ALPHA");
	} ) );
	CHECK( !widget.isHidden() );
	CHECK( hasPixmap( image ) );
}

void testReactivationOfOrdinarySaveStaysHidden( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );

	// An ordinary (non-.zds) save must never show the ZDoom archive error panel, not even when the launch
	// mode is toggled off and back on while the same path stays selected.
	const QString ordinaryPath = dir.filePath( QStringLiteral("reactivation.sav") );
	CHECK( writeBytes( ordinaryPath, QByteArray( "ordinary save bytes" ) ) );

	widget.setActive( true );
	widget.setSaveFile( ordinaryPath );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );

	widget.setActive( false );
	CHECK( widget.isHidden() );

	// Reactivation must re-check the suffix rather than trust a nonempty remembered path.
	widget.setActive( true );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );
	CHECK( image->text().isEmpty() );
	CHECK( !hasPixmap( image ) );

	// Give any incorrectly scheduled asynchronous read time to complete and (wrongly) populate the panel.
	spinFor( 500 );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );
	CHECK( !detail->text().contains( QStringLiteral(".zds") ) );
	CHECK( !hasPixmap( image ) );

	// Re-selecting the very same ordinary path while active must also keep it hidden.
	widget.setSaveFile( ordinaryPath );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( detail->text().isEmpty() );
	spinFor( 250 );
	CHECK( widget.isHidden() );
	CHECK( title->text().isEmpty() );
	CHECK( !detail->text().contains( QStringLiteral(".zds") ) );

	// A real .zds selection still previews after the same deactivate/reactivate cycle.
	const QString zdsPath = writeSave( dir, QStringLiteral("reactivation.zds"), {
		{ "info.json", QByteArray( "{\"Title\":\"Reactivated ZDS\"}" ) },
	} );
	widget.setSaveFile( zdsPath );
	CHECK( waitFor( [ title ] {
		return title->text() == QStringLiteral("Reactivated ZDS");
	} ) );
	CHECK( !widget.isHidden() );

	widget.setActive( false );
	CHECK( widget.isHidden() );
	widget.setActive( true );
	CHECK( waitFor( [ title ] {
		return title->text() == QStringLiteral("Reactivated ZDS");
	} ) );
	CHECK( !widget.isHidden() );
}

void testUppercaseSuffix( SavePreviewWidget & widget, const QTemporaryDir & dir )
{
	const QString path = writeSave( dir, QStringLiteral("UPPER.ZDS"), {
		{ "info.json", QByteArray( "{\"Title\":\"Upper Case Suffix\"}" ) },
	} );

	QLabel * title = titleLabel( widget );
	widget.setSaveFile( path );
	CHECK( waitFor( [ title ] {
		return title->text() == QStringLiteral("Upper Case Suffix");
	} ) );
	CHECK( !widget.isHidden() );
}

} // namespace

int main( int argc, char * argv [] )
{
	QApplication app( argc, argv );

	if (QApplication::platformName() != QLatin1String("offscreen"))
		std::fprintf( stderr, "warning: expected the offscreen platform, running with \"%s\"\n",
			qUtf8Printable( QApplication::platformName() ) );

	QString tempBase = qEnvironmentVariable( "DRP_TEST_TMP" );
	if (tempBase.isEmpty())
		tempBase = QStringLiteral( "/var/tmp/drp-qt6-build" );
	QDir().mkpath( tempBase );

	QTemporaryDir tempDir( tempBase + QStringLiteral("/doomrunnerplus-save-preview-widget-XXXXXX") );
	if (!tempDir.isValid())
	{
		std::fprintf( stderr, "FAIL cannot create temporary directory under %s\n", qPrintable( tempBase ) );
		return 1;
	}

	SavePreviewWidget widget;
	CHECK( widget.isHidden() );   // the constructor hides an empty panel

	QLabel * image = imageLabel( widget );
	QLabel * title = titleLabel( widget );
	QLabel * detail = detailLabel( widget );
	CHECK( image != nullptr );
	CHECK( title != nullptr );
	CHECK( detail != nullptr );
	if (!image || !title || !detail)
	{
		std::fprintf( stderr, "FAIL the widget layout no longer exposes its labels\n" );
		return 1;
	}

	widget.setActive( true );
	CHECK( widget.isHidden() );   // no selected save yet

	testPlainTextMetadataAndBoundedImage( widget, tempDir );
	testMetadataOnlyFallback( widget, tempDir );
	testMalformedMetadataKeepsImage( widget, tempDir );
	testMalformedAndOrdinarySaveFallback( widget, tempDir );
	testInactiveAndNonZdsHiding( widget, tempDir );
	testRapidSelectionAndClearDiscardStaleResults( widget, tempDir );
	testReactivationOfOrdinarySaveStaysHidden( widget, tempDir );
	testUppercaseSuffix( widget, tempDir );

	if (failures == 0)
		std::printf( "SavePreviewWidget: all checks passed\n" );
	else
		std::printf( "%d SavePreviewWidget check(s) failed\n", failures );

	return failures == 0 ? 0 : 1;
}
