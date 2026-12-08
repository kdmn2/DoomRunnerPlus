//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: synthetic UI tests for the LocalLibraryDialog artwork preview and metadata scan
//
// Builds tiny WAD fixtures in a temporary directory and drives the dialog offscreen.  It verifies the explicit
// "Show artwork" action, the aspect-preserving scaled preview, the plain-text no-art/unsupported fallback, rejection
// of a stale completion after a selection change, the disabled action on a missing entry and the untouched existing
// actions.  It also verifies the "Scan metadata" action: a TXT sidecar fills the visible author/date while a personal
// title survives in the store, stale selections discard the result, and the action is disabled for missing or
// read-only entries.
//   ./Tests/LocalLibraryDialog/run_tests.sh
//======================================================================================================================

#include "LocalLibrary.hpp"
#include "LocalLibraryDialog.hpp"

#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QString>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QTreeWidgetItem>

#include <cstdio>
#include <functional>

// DoomFiles.cpp references dmb::fileSuffix from DoomModBundles.cpp, which pulls in the application's logging and
// file-info-cache translation units.  The artwork test only needs the suffix table, so provide the one symbol here.
namespace dmb { extern const QString fileSuffix = QStringLiteral("dmb"); }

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

QByteArray encodePng( const QImage & image )
{
	QBuffer buffer;
	if (!buffer.open( QIODevice::WriteOnly ))
		return QByteArray();
	if (!image.save( &buffer, "PNG" ))
		return QByteArray();
	return buffer.data();
}

/// A minimal one-lump PWAD that the artwork extractor understands.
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

QString writeFile( const QTemporaryDir & dir, const QString & name, const QByteArray & data )
{
	const QString path = dir.filePath( name );
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly ))
		return QString();
	if (file.write( data ) != data.size())
		return QString();
	return path;
}

/// Qt 5 and Qt 6 expose QLabel::pixmap() with different return types.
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

QTreeWidgetItem * findRow( QTreeWidget * view, const QString & recordId )
{
	for (int row = 0; row < view->topLevelItemCount(); ++row)
	{
		QTreeWidgetItem * item = view->topLevelItem( row );
		if (item && item->data( 0, Qt::UserRole ).toString() == recordId)
			return item;
	}
	return nullptr;
}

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

QPushButton * findButton( const QDialog & dialog, const QString & text )
{
	const QList< QPushButton * > buttons = dialog.findChildren< QPushButton * >();
	for (QPushButton * button : buttons)
	{
		if (button->text() == text)
			return button;
	}
	return nullptr;
}

/// The watchers share QFutureWatcherBase's metaobject (QFutureWatcher<T> has no Q_OBJECT), so neither an object
/// name nor findChild() can identify the scan watcher.  RTTI can: dynamic_cast succeeds only for the
/// QFutureWatcher< LibraryMetadataScan::Result > instance and rejects the sibling artwork watcher.
QFutureWatcherBase * findScanWatcher( const QDialog & dialog )
{
	for (QFutureWatcherBase * watcher : dialog.findChildren< QFutureWatcherBase * >())
	{
		if (dynamic_cast< QFutureWatcher< LibraryMetadataScan::Result > * >( watcher ))
			return watcher;
	}
	return nullptr;
}

} // namespace

int main( int argc, char * argv [] )
{
	QApplication app( argc, argv );
	doom::initFileNameSuffixes();

	if (QApplication::platformName() != QLatin1String("offscreen"))
		std::fprintf( stderr, "warning: expected the offscreen platform, running with \"%s\"\n",
			qUtf8Printable( QApplication::platformName() ) );

	QString tempBase = qEnvironmentVariable( "DRP_TEST_TMP" );
	if (tempBase.isEmpty())
		tempBase = QStringLiteral( "/var/tmp/drp-qt6-build" );
	QDir().mkpath( tempBase );

	QTemporaryDir tempDir( tempBase + QStringLiteral("/doomrunnerplus-local-library-dialog-XXXXXX") );
	if (!tempDir.isValid())
	{
		std::fprintf( stderr, "FAIL cannot create temporary directory under %s\n", qPrintable( tempBase ) );
		return 1;
	}

	LocalLibrary library( tempDir.filePath( QStringLiteral("library.json") ) );
	QString error;
	CHECK( library.load( &error ) );
	CHECK( library.isLoaded() );
	CHECK( !library.isReadOnly() );

	QImage source( 40, 30, QImage::Format_ARGB32 );
	source.fill( QColor( 25, 120, 200 ) );
	const QByteArray png = encodePng( source );
	CHECK( !png.isEmpty() );

	const QString artPath = writeFile( tempDir, QStringLiteral("with-art.wad"), makeWad( "TITLEPIC", png ) );
	const QString noArtPath = writeFile( tempDir, QStringLiteral("no-art.wad"),
	                                     makeWad( "PLAYPAL", QByteArray( 768, '\0' ) ) );
	const QString plainPath = writeFile( tempDir, QStringLiteral("plain.txt"),
	                                     QByteArray( "not a WAD or a ZIP" ) );
	const QString missingPath = writeFile( tempDir, QStringLiteral("missing.wad"), makeWad( "TITLEPIC", png ) );
	CHECK( !artPath.isEmpty() );
	CHECK( !noArtPath.isEmpty() );
	CHECK( !plainPath.isEmpty() );
	CHECK( !missingPath.isEmpty() );

	const QString artId = library.importLocalPath( artPath, &error );
	const QString noArtId = library.importLocalPath( noArtPath, &error );
	const QString plainId = library.importLocalPath( plainPath, &error );
	const QString missingId = library.importLocalPath( missingPath, &error );
	CHECK( !artId.isEmpty() );
	CHECK( !noArtId.isEmpty() );
	CHECK( !plainId.isEmpty() );
	CHECK( !missingId.isEmpty() );
	CHECK( QFile::remove( missingPath ) );

	bool addToPresetCalled = false;
	LocalLibraryDialog dialog( nullptr, library, QString(),
		[ &addToPresetCalled ]( const QString & ) { addToPresetCalled = true; } );

	auto * view = dialog.findChild< QTreeWidget * >( QStringLiteral("recordView") );
	auto * preview = dialog.findChild< QLabel * >( QStringLiteral("artworkPreviewLabel") );
	auto * showArtwork = dialog.findChild< QPushButton * >( QStringLiteral("showArtworkButton") );
	// The watchers have no object names.  setUpUi() creates the artwork watcher before the scan watcher, so
	// findChild()'s first match is the artwork watcher.  Waiting on it lets the invalidation checks below deliver
	// the late completion deterministically instead of racing the worker.
	auto * artworkWatcher = dialog.findChild< QFutureWatcherBase * >();
	CHECK( view != nullptr );
	CHECK( preview != nullptr );
	CHECK( showArtwork != nullptr );
	CHECK( artworkWatcher != nullptr );
	if (!view || !preview || !showArtwork || !artworkWatcher)
		return 1;

	// The existing actions must still be present.
	CHECK( findButton( dialog, QStringLiteral("Add to preset") ) != nullptr );
	CHECK( findButton( dialog, QStringLiteral("Import files...") ) != nullptr );
	CHECK( findButton( dialog, QStringLiteral("Relink...") ) != nullptr );
	CHECK( findButton( dialog, QStringLiteral("Edit...") ) != nullptr );

	CHECK( view->topLevelItemCount() == 4 );

	// Initially nothing is decoded; the preview only explains how to trigger it.
	CHECK( !hasPixmap( preview ) );
	CHECK( preview->text().contains( QStringLiteral("Show artwork") ) );

	// --- stale completion after an immediate selection change --------------------------------------------------
	QTreeWidgetItem * artRow = findRow( view, artId );
	QTreeWidgetItem * noArtRow = findRow( view, noArtId );
	QTreeWidgetItem * plainRow = findRow( view, plainId );
	QTreeWidgetItem * missingRow = findRow( view, missingId );
	CHECK( artRow != nullptr );
	CHECK( noArtRow != nullptr );
	CHECK( plainRow != nullptr );
	CHECK( missingRow != nullptr );
	if (!artRow || !noArtRow || !plainRow || !missingRow)
		return 1;

	view->setCurrentItem( artRow );
	QCoreApplication::processEvents();
	CHECK( showArtwork->isEnabled() );
	CHECK( !hasPixmap( preview ) );

	// Start a decode for the artwork file, change the selection away and back before the completion is
	// delivered.  Selecting the same record again means the defensive record-id check cannot mask a stale
	// result, so only the generation/pending invalidation can suppress it.
	showArtwork->click();
	view->setCurrentItem( noArtRow );
	QCoreApplication::processEvents();
	view->setCurrentItem( artRow );
	QCoreApplication::processEvents();
	// Block until the stale decode has actually finished, then deliver its queued completion.
	artworkWatcher->waitForFinished();
	QCoreApplication::processEvents();
	CHECK( !hasPixmap( preview ) );
	CHECK( preview->text().contains( QStringLiteral("Show artwork") ) );

	// --- present file with no accepted artwork ----------------------------------------------------------------
	view->setCurrentItem( noArtRow );
	QCoreApplication::processEvents();
	showArtwork->click();
	CHECK( waitFor( [ preview ] { return preview->text().contains( QStringLiteral("No embedded") ); } ) );
	CHECK( !hasPixmap( preview ) );

	// --- present file with a valid PNG TITLEPIC ----------------------------------------------------------------
	view->setCurrentItem( artRow );
	QCoreApplication::processEvents();
	showArtwork->click();
	CHECK( waitFor( [ preview ] { return hasPixmap( preview ); } ) );
	CHECK( hasPixmap( preview ) );
	CHECK( preview->text().isEmpty() );

	const QPixmap pixmap = currentPixmap( preview );
	const QSize contents = preview->contentsRect().size();
	CHECK( !pixmap.isNull() );
	CHECK( pixmap.width() <= contents.width() );
	CHECK( pixmap.height() <= contents.height() );
	CHECK( pixmap.width() == contents.width() || pixmap.height() == contents.height() );
	// The fixture is 40x30 (4:3); KeepAspectRatio must preserve that inside the label.
	const double aspect = double( pixmap.width() ) / double( pixmap.height() );
	CHECK( aspect > 1.30 && aspect < 1.37 );

	// --- present file that is not a supported container --------------------------------------------------------
	view->setCurrentItem( plainRow );
	QCoreApplication::processEvents();
	CHECK( showArtwork->isEnabled() );
	showArtwork->click();
	CHECK( waitFor( [ preview ] { return preview->text().contains( QStringLiteral("No embedded") ); } ) );
	CHECK( !hasPixmap( preview ) );

	// --- missing entry: the artwork action stays disabled ------------------------------------------------------
	view->setCurrentItem( missingRow );
	QCoreApplication::processEvents();
	CHECK( !showArtwork->isEnabled() );
	CHECK( !hasPixmap( preview ) );

	// --- closing while a decode is still pending must not resurrect the preview --------------------------------
	view->setCurrentItem( artRow );
	QCoreApplication::processEvents();
	showArtwork->click();
	QDialog & dialogBase = dialog;  // done() is part of QDialog's public API, the override itself is private
	dialogBase.done( QDialog::Accepted );
	// Wait for the in-flight decode and deliver its completion; it must be ignored after the dialog is done.
	artworkWatcher->waitForFinished();
	spinFor( 300 );  // give a late completion a chance to be delivered
	CHECK( !hasPixmap( preview ) );

	CHECK( !addToPresetCalled );

	//==================================================================================================================
	// Scan metadata action
	//==================================================================================================================
	// A synthetic WAD with a matching TXT sidecar.  The record starts with a personal title, so a scan must fill
	// the visible author/date while leaving the personal title untouched in the store.
	const QString scanWadPath = writeFile( tempDir, QStringLiteral("scan-me.wad"),
	                                       makeWad( "PLAYPAL", QByteArray( 768, '\0' ) ) );
	const QString scanTxtPath = writeFile( tempDir, QStringLiteral("scan-me.txt"),
		QByteArray( "Title: Scanned Title\n"
		            "Author: Scanned Author\n"
		            "Date: 2020-01-02\n" ) );
	CHECK( !scanWadPath.isEmpty() );
	CHECK( !scanTxtPath.isEmpty() );

	const QString scanId = library.importLocalPath( scanWadPath, &error );
	CHECK( !scanId.isEmpty() );
	LocalLibrary::MetadataPatch personalTitle;
	personalTitle.title = QStringLiteral("My Personal Title");
	CHECK( library.updateMetadata( scanId, personalTitle, &error ) );

	LocalLibraryDialog scanDialog( nullptr, library, QString(), []( const QString & ) {} );

	auto * scanView = scanDialog.findChild< QTreeWidget * >( QStringLiteral("recordView") );
	auto * scanButton = scanDialog.findChild< QPushButton * >( QStringLiteral("scanMetadataButton") );
	QFutureWatcherBase * scanWatcher = findScanWatcher( scanDialog );
	CHECK( scanView != nullptr );
	CHECK( scanButton != nullptr );
	CHECK( scanWatcher != nullptr );
	if (!scanView || !scanButton || !scanWatcher)
		return 1;

	QTreeWidgetItem * scanRow = findRow( scanView, scanId );
	QTreeWidgetItem * otherRow = findRow( scanView, artId );
	CHECK( scanRow != nullptr );
	CHECK( otherRow != nullptr );
	if (!scanRow || !otherRow)
		return 1;

	// --- deterministic stale-selection cancellation ----------------------------------------------------------
	// Start a scan, then move the selection before the queued completion is delivered.  Waiting on the scan
	// watcher (matched by its result type) guarantees the worker has finished before the completion is processed;
	// finishScan() must then discard the result because the selected record changed.
	scanView->setCurrentItem( scanRow );
	QCoreApplication::processEvents();
	CHECK( scanButton->isEnabled() );
	scanButton->click();
	scanView->setCurrentItem( otherRow );
	QCoreApplication::processEvents();
	scanWatcher->waitForFinished();
	QCoreApplication::processEvents();

	{
		const std::optional< LocalLibrary::Record > stale = library.recordById( scanId );
		CHECK( stale.has_value() );
		if (stale)
		{
			CHECK( stale->title == QStringLiteral("My Personal Title") );
			CHECK( stale->sourceTitle.isEmpty() );
			CHECK( stale->author.isEmpty() );
			CHECK( stale->date.isEmpty() );
		}
	}

	// --- writable, present record: the scan applies author/date and keeps the personal title ------------------
	scanRow = findRow( scanView, scanId );
	CHECK( scanRow != nullptr );
	if (!scanRow)
		return 1;
	scanView->setCurrentItem( scanRow );
	QCoreApplication::processEvents();
	CHECK( scanButton->isEnabled() );
	scanButton->click();
	scanWatcher->waitForFinished();
	QCoreApplication::processEvents();
	CHECK( scanButton->isEnabled() );

	{
		const std::optional< LocalLibrary::Record > scanned = library.recordById( scanId );
		CHECK( scanned.has_value() );
		if (scanned)
		{
			CHECK( scanned->title == QStringLiteral("My Personal Title") );
			CHECK( scanned->sourceTitle == QStringLiteral("Scanned Title") );
			CHECK( scanned->author == QStringLiteral("Scanned Author") );
			CHECK( scanned->date == QStringLiteral("2020-01-02") );
		}
	}

	// Re-read the store from disk: the personal title must survive the persisted scan metadata, while the scanned
	// author/date are stored as source values and as the effective (non-personal) fields.
	{
		LocalLibrary persistedLibrary( library.filePath() );
		QString persistedError;
		CHECK( persistedLibrary.load( &persistedError ) );
		const std::optional< LocalLibrary::Record > persisted = persistedLibrary.recordById( scanId );
		CHECK( persisted.has_value() );
		if (persisted)
		{
			CHECK( persisted->title == QStringLiteral("My Personal Title") );
			CHECK( persisted->sourceTitle == QStringLiteral("Scanned Title") );
			CHECK( persisted->author == QStringLiteral("Scanned Author") );
			CHECK( persisted->date == QStringLiteral("2020-01-02") );
			CHECK( persisted->hasPersonalField( QStringLiteral("title") ) );
		}
	}

	// populate() rebuilt the rows; the visible author/date must reflect the scan while the title stays personal.
	QTreeWidgetItem * refreshedScanRow = findRow( scanView, scanId );
	CHECK( refreshedScanRow != nullptr );
	if (refreshedScanRow)
	{
		CHECK( refreshedScanRow->text( 0 ) == QStringLiteral("My Personal Title") );
		CHECK( refreshedScanRow->text( 1 ) == QStringLiteral("Scanned Author") );
		CHECK( refreshedScanRow->text( 2 ) == QStringLiteral("2020-01-02") );
	}

	// --- missing entry: the scan action is disabled -----------------------------------------------------------
	QTreeWidgetItem * scanMissingRow = findRow( scanView, missingId );
	CHECK( scanMissingRow != nullptr );
	if (scanMissingRow)
	{
		scanView->setCurrentItem( scanMissingRow );
		QCoreApplication::processEvents();
		CHECK( !scanButton->isEnabled() );
	}

	// --- read-only library: the scan action is disabled and the banner explains the failure --------------------
	const QString corruptStorePath = writeFile( tempDir, QStringLiteral("corrupt-library.json"),
	                                            QByteArray( "{ this is not valid json" ) );
	CHECK( !corruptStorePath.isEmpty() );
	LocalLibrary readOnlyLibrary( corruptStorePath );
	QString readOnlyError;
	CHECK( !readOnlyLibrary.load( &readOnlyError ) );
	CHECK( readOnlyLibrary.isReadOnly() );

	LocalLibraryDialog readOnlyDialog( nullptr, readOnlyLibrary, readOnlyError, []( const QString & ) {} );
	auto * readOnlyScanButton = readOnlyDialog.findChild< QPushButton * >( QStringLiteral("scanMetadataButton") );
	CHECK( readOnlyScanButton != nullptr );
	if (readOnlyScanButton)
		CHECK( !readOnlyScanButton->isEnabled() );
	bool readOnlyBannerShown = false;
	for (QLabel * label : readOnlyDialog.findChildren< QLabel * >())
	{
		if (label->text().contains( QStringLiteral("could not be loaded") ))
			readOnlyBannerShown = true;
	}
	CHECK( readOnlyBannerShown );

	if (failures == 0)
		std::printf( "All LocalLibraryDialog artwork and scan tests passed.\n" );
	else
		std::printf( "%d LocalLibraryDialog artwork/scan test(s) failed.\n", failures );

	return failures == 0 ? 0 : 1;
}