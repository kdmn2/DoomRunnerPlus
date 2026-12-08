//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: Step 2 library browser dialog - list, import, relink, edit and add to preset (header-only)
//======================================================================================================================

#ifndef LOCAL_LIBRARY_DIALOG_INCLUDED
#define LOCAL_LIBRARY_DIALOG_INCLUDED


#include "LocalLibrary.hpp"
#include "DoomFiles.hpp"  // doom::getModSuffixes
#include "Utils/LibraryMetadataScan.hpp"
#include "Utils/TitleArtwork.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QUrl>
#include <QDesktopServices>
#include <QMessageBox>
#include <QString>
#include <QStringList>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QHeaderView>
#include <QPushButton>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QChar>
#include <QCloseEvent>
#include <QFutureWatcher>
#include <QPixmap>
#include <QSize>
#include <QtConcurrent/QtConcurrentRun>

#include <functional>
#include <optional>


//======================================================================================================================
// small, shared helpers
//
// These live in a named namespace so every translation unit that includes this header sees the same inline
// definitions.  Nothing here touches the library store, the network or the file system beyond stat().

namespace local_library_dialog_detail {


/// Mirrors the limits enforced by LocalLibrary::updateMetadata().
constexpr int MaxTitleLength = 4096;
constexpr int MaxDescriptionLength = 128 * 1024;

/// Archives that are not engine-loadable as a plain mod file.  PK3/PKZ are intentionally allowed (the engines load
/// them directly); a generic ZIP or 7z has to be extracted or downloaded as a proper mod archive.
inline bool isGenericArchiveSuffix( const QString & suffix )
{
	return suffix == QLatin1String("zip")
		|| suffix == QLatin1String("7z")
		|| suffix == QLatin1String("pk7");
}

/// True only for a file that currently exists and that the Doom engines can load directly.
inline bool isEngineLoadableFile( const QFileInfo & file )
{
	if (!file.isFile())
		return false;

	const QString suffix = file.suffix().toLower();
	if (suffix.isEmpty() || isGenericArchiveSuffix( suffix ))
		return false;

	// The same table the rest of the application uses.  main() calls doom::initFileNameSuffixes() before any UI
	// is created, so this is populated by the time the dialog can be opened.
	return doom::getModSuffixes().contains( suffix );
}

/// Title shown in the list; metadata may be empty, the file name is a better fallback than a blank row.
inline QString displayTitle( const LocalLibrary::Record & record )
{
	if (!record.title.isEmpty())
		return record.title;
	const QString fileName = QFileInfo( record.path ).fileName();
	return fileName.isEmpty() ? QStringLiteral("(untitled)") : fileName;
}

/// "12 min; last 2026-12-08T12:00:00Z" - both parts are optional.
inline QString formatPlayHistory( const LocalLibrary::Record & record )
{
	QStringList parts;

	if (record.elapsedSeconds > 0)
	{
		const qint64 minutes = record.elapsedSeconds / 60;
		if (minutes < 1)
			parts << QStringLiteral("%1 s").arg( record.elapsedSeconds );
		else if (minutes < 60)
			parts << QStringLiteral("%1 min").arg( minutes );
		else
			parts << QStringLiteral("%1 h %2 min").arg( minutes / 60 ).arg( minutes % 60 );
	}

	if (!record.lastPlayed.isEmpty())
		parts << QStringLiteral("last %1").arg( record.lastPlayed );

	return parts.join( QStringLiteral("; ") );
}

/// File dialog filter built from the engine's own suffix table.
inline QString loadableFileFilter()
{
	QStringList patterns;
	for (const QString & suffix : doom::getModSuffixes())
		patterns << QStringLiteral("*.") + suffix;

	if (patterns.isEmpty())
		return QStringLiteral("All files (*)");

	return QStringLiteral("Engine-loadable files (%1);;All files (*)").arg( patterns.join( QLatin1Char(' ') ) );
}

/// QMessageBox::warning() and friends use AutoText and would interpret "<...>" in a path as rich text.  Every
/// message in this dialog can contain untrusted metadata, so force plain text.
inline void showPlainMessage( QWidget * parent, QMessageBox::Icon icon, const QString & title, const QString & text )
{
	QMessageBox box( icon, title, text, QMessageBox::Ok, parent );
	box.setTextFormat( Qt::PlainText );
	box.exec();
}


} // namespace local_library_dialog_detail


//======================================================================================================================
/** Non-modal-capable browser for the persistent LocalLibrary store.
  *
  * This class deliberately has no Q_OBJECT, so it can be included directly by another widget without adding a new
  * source file to DoomRunner.pro or running moc.  It never downloads or scans directories.  Embedded title artwork
  * is decoded only when the user explicitly asks for it, in a worker thread, and the resulting preview lives only in
  * this dialog (nothing is copied to the store, the repository or a cache).  Apart from that it only lists the store,
  * imports paths the user picks, relinks a missing record explicitly, edits personal metadata, optionally reads a
  * TXT sidecar or embedded archive TXT for non-personal metadata and hands an engine-loadable path to the supplied
  * callback.
  *
  * The callback is only invoked by the "Add to preset" button.  The caller remains responsible for validating the
  * path again and for changing the preset; this dialog does not touch preset state.
  */
class LocalLibraryDialog : public QDialog
{

 public:

	LocalLibraryDialog(
		QWidget * parent,
		LocalLibrary & library,
		const QString & loadError,
		const std::function< void( const QString & ) > & addToPreset
	)
		: QDialog( parent )
		, library( library )
		, addToPreset( addToPreset )
	{
		setWindowTitle( QStringLiteral("Local library") );
		resize( 1000, 600 );
		setWindowModality( Qt::WindowModal );

		setUpUi( loadError );
		populate();
	}

 private:

	void setUpUi( const QString & loadError )
	{
		auto * mainLayout = new QVBoxLayout( this );

		bannerLabel = new QLabel( this );
		bannerLabel->setTextFormat( Qt::PlainText );
		bannerLabel->setWordWrap( true );
		bannerLabel->setTextInteractionFlags( Qt::TextSelectableByMouse );
		mainLayout->addWidget( bannerLabel );

		QString bannerText;
		const bool readOnly = library.isReadOnly();
		if (!loadError.isEmpty())
		{
			bannerText = QStringLiteral("The local library could not be loaded: %1").arg( loadError );
		}
		else if (readOnly)
		{
			bannerText = library.errorString().isEmpty()
				? QStringLiteral("The local library is read-only.")
				: QStringLiteral("The local library is read-only: %1").arg( library.errorString() );
		}
		if (readOnly)
		{
			if (!bannerText.isEmpty())
				bannerText += QLatin1Char('\n');
			bannerText += QStringLiteral("Browsing, revealing folders and adding present files to a preset still work; "
				"importing, relinking and editing are disabled.");
		}
		if (bannerText.isEmpty())
		{
			bannerLabel->hide();
		}
		else
		{
			bannerLabel->setText( bannerText );
			bannerLabel->show();
		}

		headingLabel = new QLabel( this );
		headingLabel->setTextFormat( Qt::PlainText );
		mainLayout->addWidget( headingLabel );

		// A small preview of the embedded TITLEPIC.  It is intentionally not part of the record list: decoding a
		// file for every row or repaint would stall the UI, so it is only filled by the explicit "Show artwork"
		// action below.
		auto * artworkRow = new QHBoxLayout();
		artworkRow->setContentsMargins( 0, 0, 0, 0 );
		artworkPreviewLabel = new QLabel( this );
		artworkPreviewLabel->setObjectName( QStringLiteral("artworkPreviewLabel") );
		artworkPreviewLabel->setTextFormat( Qt::PlainText );
		artworkPreviewLabel->setAlignment( Qt::AlignCenter );
		artworkPreviewLabel->setWordWrap( true );
		artworkPreviewLabel->setFrameShape( QFrame::StyledPanel );
		artworkPreviewLabel->setFixedSize( 180, 180 );
		artworkPreviewLabel->setText( artworkPlaceholderText() );
		artworkRow->addWidget( artworkPreviewLabel, 0, Qt::AlignTop );
		artworkRow->addStretch( 1 );
		mainLayout->addLayout( artworkRow );

		recordView = new QTreeWidget( this );
		recordView->setObjectName( QStringLiteral("recordView") );
		recordView->setColumnCount( 6 );
		recordView->setHeaderLabels( {
			QStringLiteral("Title"),
			QStringLiteral("Author"),
			QStringLiteral("Date"),
			QStringLiteral("State"),
			QStringLiteral("Play history"),
			QStringLiteral("Path"),
		} );
		recordView->setRootIsDecorated( false );
		recordView->setUniformRowHeights( true );
		recordView->setAlternatingRowColors( true );
		recordView->setSelectionMode( QAbstractItemView::SingleSelection );
		recordView->setSelectionBehavior( QAbstractItemView::SelectRows );
		recordView->setEditTriggers( QAbstractItemView::NoEditTriggers );

		QHeaderView * header = recordView->header();
		header->setSectionResizeMode( 0, QHeaderView::Interactive );
		header->resizeSection( 0, 240 );
		header->setSectionResizeMode( 1, QHeaderView::Interactive );
		header->resizeSection( 1, 150 );
		header->setSectionResizeMode( 2, QHeaderView::Interactive );
		header->resizeSection( 2, 110 );
		header->setSectionResizeMode( 3, QHeaderView::ResizeToContents );
		header->setSectionResizeMode( 4, QHeaderView::ResizeToContents );
		header->setSectionResizeMode( 5, QHeaderView::Stretch );

		mainLayout->addWidget( recordView, 1 );

		statusLabel = new QLabel( this );
		statusLabel->setTextFormat( Qt::PlainText );
		statusLabel->setWordWrap( true );
		statusLabel->setTextInteractionFlags( Qt::TextSelectableByMouse );
		mainLayout->addWidget( statusLabel );

		auto * buttonRow = new QHBoxLayout();

		importButton = new QPushButton( QStringLiteral("Import files..."), this );
		editButton = new QPushButton( QStringLiteral("Edit..."), this );
		relinkButton = new QPushButton( QStringLiteral("Relink..."), this );
		revealButton = new QPushButton( QStringLiteral("Reveal folder"), this );
		showArtworkButton = new QPushButton( QStringLiteral("Show artwork"), this );
		showArtworkButton->setObjectName( QStringLiteral("showArtworkButton") );
		scanMetadataButton = new QPushButton( QStringLiteral("Scan metadata"), this );
		scanMetadataButton->setObjectName( QStringLiteral("scanMetadataButton") );
		refreshButton = new QPushButton( QStringLiteral("Refresh"), this );
		addButton = new QPushButton( QStringLiteral("Add to preset"), this );
		closeButton = new QPushButton( QStringLiteral("Close"), this );

		buttonRow->addWidget( importButton );
		buttonRow->addWidget( editButton );
		buttonRow->addWidget( relinkButton );
		buttonRow->addWidget( revealButton );
		buttonRow->addWidget( showArtworkButton );
		buttonRow->addWidget( scanMetadataButton );
		buttonRow->addStretch( 1 );
		buttonRow->addWidget( refreshButton );
		buttonRow->addWidget( addButton );
		buttonRow->addWidget( closeButton );

		mainLayout->addLayout( buttonRow );

		connect( importButton, &QPushButton::clicked, this, [ this ] { importFiles(); } );
		connect( editButton, &QPushButton::clicked, this, [ this ] { editSelected(); } );
		connect( relinkButton, &QPushButton::clicked, this, [ this ] { relinkSelected(); } );
		connect( revealButton, &QPushButton::clicked, this, [ this ] { revealSelected(); } );
		connect( showArtworkButton, &QPushButton::clicked, this, [ this ] { requestArtwork(); } );
		connect( scanMetadataButton, &QPushButton::clicked, this, [ this ] { scanSelectedMetadata(); } );
		connect( refreshButton, &QPushButton::clicked, this, [ this ] { refreshList(); } );
		connect( addButton, &QPushButton::clicked, this, [ this ] { addSelectedToPreset(); } );
		connect( closeButton, &QPushButton::clicked, this, &QDialog::accept );

		// The watcher is parented to the dialog, so a completion that arrives after the dialog was destroyed is
		// simply dropped.  The request generation guards the window between a selection change and the signal.
		artworkWatcher = new QFutureWatcher< QImage >( this );
		connect( artworkWatcher, &QFutureWatcher< QImage >::finished, this, [ this ] { finishArtwork(); } );

		// One scan at a time.  The request context is copied into the watcher path (id + stored path) and is
		// checked again on the GUI thread before the result is applied.
		scanWatcher = new QFutureWatcher< LibraryMetadataScan::Result >( this );
		connect( scanWatcher, &QFutureWatcher< LibraryMetadataScan::Result >::finished, this,
			[ this ] { finishScan(); } );

		connect( recordView, &QTreeWidget::itemSelectionChanged, this, [ this ] { selectionChanged(); } );
	}

	/// Fills the list from the library.  records() only stats the known paths; it does not scan directories.
	void populate( const QString & selectId = QString() )
	{
		const QString previous = selectId.isEmpty() ? selectedId() : selectId;

		recordView->clear();

		const QList< LocalLibrary::Record > records = library.records();

		int missingCount = 0;
		QTreeWidgetItem * toSelect = nullptr;

		for (const LocalLibrary::Record & record : records)
		{
			if (record.missing)
				++missingCount;

			auto * item = new QTreeWidgetItem( recordView );
			item->setData( 0, Qt::UserRole, record.id );
			item->setText( 0, local_library_dialog_detail::displayTitle( record ) );
			item->setText( 1, record.author );
			item->setText( 2, record.date );
			item->setText( 3, record.missing ? QStringLiteral("Missing") : QStringLiteral("Present") );
			item->setText( 4, local_library_dialog_detail::formatPlayHistory( record ) );
			item->setText( 5, record.path );

			if (record.missing)
			{
				const QBrush brush( QColor( 145, 145, 145 ) );
				for (int column = 0; column < recordView->columnCount(); ++column)
					item->setForeground( column, brush );
			}

			if (!previous.isEmpty() && record.id == previous)
				toSelect = item;
		}

		headingLabel->setText(
			QStringLiteral("%1 entries (%2 missing)").arg( records.size() ).arg( missingCount )
		);

		if (!toSelect && recordView->topLevelItemCount() > 0)
			toSelect = recordView->topLevelItem( 0 );

		if (toSelect)
		{
			recordView->setCurrentItem( toSelect );
			recordView->scrollToItem( toSelect );
		}

		updateActionState();
	}

	QString selectedId() const
	{
		const QTreeWidgetItem * item = recordView ? recordView->currentItem() : nullptr;
		return item ? item->data( 0, Qt::UserRole ).toString() : QString();
	}

	std::optional< LocalLibrary::Record > selectedRecord() const
	{
		const QString id = selectedId();
		if (id.isEmpty())
			return std::nullopt;
		return library.recordById( id );
	}

	void setStatus( const QString & text )
	{
		statusLabel->setText( text );
	}

	void updateActionState()
	{
		const std::optional< LocalLibrary::Record > record = selectedRecord();
		const bool readOnly = library.isReadOnly();

		const bool present = record && !record->missing && QFileInfo( record->path ).isFile();
		const bool loadable = present && local_library_dialog_detail::isEngineLoadableFile( QFileInfo( record->path ) );

		importButton->setEnabled( !readOnly );
		editButton->setEnabled( !readOnly && record.has_value() );
		relinkButton->setEnabled( !readOnly && record && record->missing );
		revealButton->setEnabled( record.has_value() );
		showArtworkButton->setEnabled( present );
		scanMetadataButton->setEnabled( !readOnly && present && !scanRequestPending );
		addButton->setEnabled( record.has_value() && loadable && bool( addToPreset ) );

		importButton->setToolTip( readOnly
			? QStringLiteral("The local library is read-only.")
			: QString() );
		editButton->setToolTip( readOnly
			? QStringLiteral("The local library is read-only.")
			: QString() );
		relinkButton->setToolTip( !record
			? QStringLiteral("Select a library entry first.")
			: (!record->missing
				? QStringLiteral("Only a missing entry can be relinked.")
				: (readOnly ? QStringLiteral("The local library is read-only.") : QString())) );
		revealButton->setToolTip( !record ? QStringLiteral("Select a library entry first.") : QString() );
		showArtworkButton->setToolTip( !record
			? QStringLiteral("Select a library entry first.")
			: (!present
				? QStringLiteral("Only a present file can be previewed.")
				: QStringLiteral("Extract and preview the title artwork embedded in the selected file.")) );
		scanMetadataButton->setToolTip( !record
			? QStringLiteral("Select a library entry first.")
			: (!present
				? QStringLiteral("Only a present file can be scanned.")
				: (readOnly
					? QStringLiteral("The local library is read-only.")
					: (scanRequestPending
						? QStringLiteral("A metadata scan is already running.")
						: QStringLiteral("Read a TXT sidecar or embedded archive TXT and apply its metadata.")))) );
		addButton->setToolTip( !addToPreset
			? QStringLiteral("No preset callback was supplied.")
			: (!record
				? QStringLiteral("Select a library entry first.")
				: (!present
					? QStringLiteral("The file is missing. Relink it before adding it to a preset.")
					: (!loadable
						? QStringLiteral("Select a present engine-loadable file (WAD, PK3, DEH, ...). "
							"Generic ZIP/7z archives are not added directly.")
						: QString()))) );
	}

	/// Called when the current row changes.  Any outstanding decode is invalidated so its result can never be
	/// shown for the newly selected entry.
	void selectionChanged()
	{
		invalidateArtworkRequest();
		artworkPreviewLabel->setToolTip( QString() );
		showArtworkPlaceholder( artworkPlaceholderText() );
		updateActionState();
	}

	/// The explicit "Show artwork" action.  Decoding happens on a worker thread so the UI stays responsive even
	/// for a large archive; only one request is observed at a time.
	void requestArtwork()
	{
		const std::optional< LocalLibrary::Record > record = selectedRecord();
		if (!record)
			return;

		const QFileInfo info( record->path );
		if (record->missing || !info.isFile())
		{
			artworkPreviewLabel->setToolTip( QString() );
			showArtworkPlaceholder(
				QStringLiteral("The selected entry has no present file, so there is no artwork to show.") );
			return;
		}

		// A new request supersedes any older one, even for the same record.
		artworkRequestGeneration = invalidateArtworkRequest();
		artworkRequestId = record->id;
		artworkRequestPending = true;

		showArtworkPlaceholder( QStringLiteral("Loading artwork...") );
		artworkPreviewLabel->setToolTip( record->path );

		const QString path = record->path;
		artworkWatcher->setFuture( QtConcurrent::run( [ path ]()
		{
			QImage image = doom::extractTitleArtwork( path );
			// Downscale on the worker thread; the dialog only has to fit the small preview label.
			if (!image.isNull() && (image.width() > 512 || image.height() > 512))
				image = image.scaled( QSize( 512, 512 ), Qt::KeepAspectRatio, Qt::SmoothTransformation );
			return image;
		} ) );
	}

	void finishArtwork()
	{
		if (!artworkRequestPending)
			return;
		if (artworkRequestGeneration != artworkGeneration)
			return;

		// Defensive: a result for a record that is no longer selected is stale even if the generation matched.
		const std::optional< LocalLibrary::Record > record = selectedRecord();
		if (!record || record->id != artworkRequestId)
			return;

		artworkRequestPending = false;

		const QImage image = artworkWatcher->result();
		if (image.isNull())
		{
			showArtworkPlaceholder( QStringLiteral(
				"No embedded PNG TITLEPIC artwork was found in this file, or its format is unsupported." ) );
			return;
		}

		QSize target = artworkPreviewLabel->contentsRect().size();
		if (target.width() <= 0 || target.height() <= 0)
			target = artworkPreviewLabel->size();
		if (target.width() <= 0 || target.height() <= 0)
			target = QSize( 160, 160 );

		artworkPreviewLabel->setPixmap(
			QPixmap::fromImage( image ).scaled( target, Qt::KeepAspectRatio, Qt::SmoothTransformation )
		);
	}

	/// Invalidates any outstanding decode and returns the new generation.
	int invalidateArtworkRequest()
	{
		++artworkGeneration;
		artworkRequestPending = false;
		artworkRequestId.clear();
		return artworkGeneration;
	}

	void showArtworkPlaceholder( const QString & text )
	{
		artworkPreviewLabel->setPixmap( QPixmap() );
		artworkPreviewLabel->setText( text );
	}

	static QString artworkPlaceholderText()
	{
		return QStringLiteral(
			"Select a present file and press \"Show artwork\" to preview its embedded title image." );
	}

	/// The explicit "Scan metadata" action.  Only a present record in a writable library can be scanned.  The
	/// worker receives copies of the path/name/title, never the dialog, the library or the record.
	void scanSelectedMetadata()
	{
		if (scanRequestPending)
			return;

		if (library.isReadOnly())
		{
			setStatus( QStringLiteral(
				"The local library is read-only, so scanned metadata cannot be saved." ) );
			updateActionState();
			return;
		}

		const std::optional< LocalLibrary::Record > record = selectedRecord();
		if (!record)
			return;

		const QFileInfo info( record->path );
		if (record->missing || !info.isFile())
		{
			setStatus( QStringLiteral("Only a present file can be scanned for metadata.") );
			updateActionState();
			return;
		}

		// Immutable request context.  It is checked again on the GUI thread before anything is applied.
		scanRequestId = record->id;
		scanRequestPath = record->path;
		scanRequestPending = true;
		scanRequestGeneration = ++scanGeneration;

		const QString path = record->path;
		const QString expectedFileName = info.fileName();
		const QString expectedTitle = record->title;

		setStatus( QStringLiteral("Scanning \"%1\" for text metadata...")
			.arg( local_library_dialog_detail::displayTitle( *record ) ) );
		updateActionState();

		scanWatcher->setFuture( QtConcurrent::run( [ path, expectedFileName, expectedTitle ]()
		{
			return LibraryMetadataScan::scan( path, expectedFileName, expectedTitle );
		} ) );
	}

	/// Runs on the GUI thread.  Drops the result unless the same record, at the same stored path, is still
	/// selected and the dialog still owns the request.
	void finishScan()
	{
		if (!scanRequestPending)
			return;
		if (scanRequestGeneration != scanGeneration)
			return;

		const QString requestId = scanRequestId;
		const QString requestPath = scanRequestPath;

		// A selection change, a relink or a closed dialog invalidates the request even if the future completed.
		const std::optional< LocalLibrary::Record > selected = selectedRecord();
		if (!selected || selected->id != requestId || selected->path != requestPath)
		{
			scanRequestPending = false;
			scanRequestId.clear();
			scanRequestPath.clear();
			setStatus( QStringLiteral(
				"The selection changed or the entry was relinked; the scan result was discarded." ) );
			updateActionState();
			return;
		}

		scanRequestPending = false;

		const LibraryMetadataScan::Result result = scanWatcher->result();

		if (!result.ok())
		{
			setStatus( result.error.isEmpty()
				? QStringLiteral("The metadata scan produced no usable title, author, description or date.")
				: result.error );
			updateActionState();
			return;
		}

		QString applyError;
		if (!library.applyScannedMetadata( requestId, requestPath, result.patch, &applyError ))
		{
			setStatus( applyError.isEmpty()
				? QStringLiteral("The scanned metadata could not be saved.")
				: applyError );
			updateActionState();
			return;
		}

		// Keep the selection on the scanned record while refreshing every visible field, including the date.
		populate( requestId );

		const std::optional< LocalLibrary::Record > updated = library.recordById( requestId );
		const LocalLibrary::Record & shown = updated ? *updated : *selected;

		const bool changed = shown.title != selected->title
			|| shown.author != selected->author
			|| shown.description != selected->description
			|| shown.date != selected->date;

		QString status = changed
			? QStringLiteral("Applied scanned metadata for \"%1\".")
				.arg( local_library_dialog_detail::displayTitle( shown ) )
			: QStringLiteral("Scan finished for \"%1\"; no visible fields changed "
				"(personal metadata or identical values).")
				.arg( local_library_dialog_detail::displayTitle( shown ) );
		if (!result.source.isEmpty())
			status += QStringLiteral(" Source: %1.").arg( result.source );
		if (!result.warning.isEmpty())
			status += QLatin1Char(' ') + result.warning;
		setStatus( status );
		updateActionState();
	}

	/// Invalidates any outstanding scan.  The worker may still finish, but its result is ignored.
	void invalidateScanRequest()
	{
		++scanGeneration;
		scanRequestPending = false;
		scanRequestId.clear();
		scanRequestPath.clear();
	}

	void importFiles()
	{
		if (library.isReadOnly())
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Import files"),
				QStringLiteral("The local library is read-only, so files cannot be imported.")
			);
			updateActionState();
			return;
		}

		const QStringList paths = QFileDialog::getOpenFileNames(
			this,
			QStringLiteral("Import files into the local library"),
			lastDir,
			local_library_dialog_detail::loadableFileFilter()
		);
		if (paths.isEmpty())
			return;

		lastDir = QFileInfo( paths.first() ).absolutePath();

		int importedCount = 0;
		QString lastImportedId;
		QStringList failures;

		for (const QString & path : paths)
		{
			QString error;
			const QString id = library.importLocalPath( path, &error );
			if (id.isEmpty())
			{
				failures << QStringLiteral("%1: %2").arg( QFileInfo( path ).fileName(), error );
			}
			else
			{
				++importedCount;
				lastImportedId = id;
			}
		}

		populate( lastImportedId );

		if (!failures.isEmpty())
		{
			constexpr int maxFailuresShown = 10;
			const int shown = qMin( failures.size(), maxFailuresShown );
			QString text = failures.mid( 0, shown ).join( QLatin1Char('\n') );
			if (failures.size() > shown)
				text += QLatin1Char('\n')
					+ QStringLiteral("... and %1 more.").arg( failures.size() - shown );

			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Import files"),
				QStringLiteral("Some files could not be imported:\n%1").arg( text )
			);
		}

		QString status;
		if (importedCount > 0)
			status = QStringLiteral("Imported %1 file(s).").arg( importedCount );
		if (!failures.isEmpty())
		{
			if (!status.isEmpty())
				status += QLatin1Char(' ');
			status += QStringLiteral("%1 file(s) failed.").arg( failures.size() );
		}
		if (status.isEmpty())
			status = QStringLiteral("No files were imported.");
		setStatus( status );
	}

	void editSelected()
	{
		const std::optional< LocalLibrary::Record > record = selectedRecord();
		if (!record)
			return;

		QString title = record->title;
		QString author = record->author;
		QString description = record->description;

		for (;;)
		{
			QDialog editor( this );
			editor.setWindowTitle( QStringLiteral("Edit library entry") );
			editor.setWindowModality( Qt::WindowModal );

			auto * layout = new QVBoxLayout( &editor );
			auto * form = new QFormLayout();

			auto * titleEdit = new QLineEdit( title, &editor );
			titleEdit->setMaxLength( local_library_dialog_detail::MaxTitleLength );
			auto * authorEdit = new QLineEdit( author, &editor );
			authorEdit->setMaxLength( local_library_dialog_detail::MaxTitleLength );

			auto * descriptionEdit = new QPlainTextEdit( description, &editor );
			descriptionEdit->setTabChangesFocus( true );
			descriptionEdit->setMinimumHeight( 160 );

			form->addRow( QStringLiteral("Title:"), titleEdit );
			form->addRow( QStringLiteral("Author:"), authorEdit );
			form->addRow( QStringLiteral("Description:"), descriptionEdit );

			layout->addLayout( form );

			auto * buttons = new QDialogButtonBox(
				QDialogButtonBox::Save | QDialogButtonBox::Cancel, &editor
			);
			layout->addWidget( buttons );

			connect( buttons, &QDialogButtonBox::accepted, &editor, &QDialog::accept );
			connect( buttons, &QDialogButtonBox::rejected, &editor, &QDialog::reject );

			if (editor.exec() != QDialog::Accepted)
				return;

			title = titleEdit->text();
			author = authorEdit->text();
			description = descriptionEdit->toPlainText();

			if (description.size() > local_library_dialog_detail::MaxDescriptionLength)
			{
				local_library_dialog_detail::showPlainMessage(
					this, QMessageBox::Warning, QStringLiteral("Edit library entry"),
					QStringLiteral("The description is too long (maximum %1 characters).")
						.arg( local_library_dialog_detail::MaxDescriptionLength )
				);
				continue;
			}

			break;
		}

		// Only fields the user actually changed become personal; opening the editor and pressing Save must not
		// silently freeze the source metadata of unchanged fields.
		LocalLibrary::MetadataPatch patch;
		if (title != record->title)
			patch.title = title;
		if (author != record->author)
			patch.author = author;
		if (description != record->description)
			patch.description = description;

		if (!patch.title && !patch.author && !patch.description)
		{
			setStatus( QStringLiteral("No changes were made.") );
			return;
		}

		QString error;
		if (!library.updateMetadata( record->id, patch, &error ))
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Edit library entry"),
				QStringLiteral("Could not save the changes:\n%1").arg( error )
			);
			return;
		}

		populate( record->id );
		const QString displayName = title.isEmpty() ? QFileInfo( record->path ).fileName() : title;
		setStatus( QStringLiteral("Saved metadata for \"%1\".").arg( displayName ) );
	}

	void relinkSelected()
	{
		const std::optional< LocalLibrary::Record > record = selectedRecord();
		if (!record)
			return;
		if (!record->missing)
		{
			setStatus( QStringLiteral("Only a missing entry can be relinked.") );
			return;
		}

		QString startDir = QFileInfo( record->path ).absolutePath();
		if (startDir.isEmpty())
			startDir = lastDir;

		const QString path = QFileDialog::getOpenFileName(
			this,
			QStringLiteral("Relink \"%1\"").arg( local_library_dialog_detail::displayTitle( *record ) ),
			startDir,
			local_library_dialog_detail::loadableFileFilter()
		);
		if (path.isEmpty())
			return;

		if (!QFileInfo( path ).isFile())
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Relink entry"),
				QStringLiteral("The selected path is not a present file:\n%1").arg( path )
			);
			return;
		}

		QString error;
		if (!library.relink( record->id, path, &error ))
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Relink entry"),
				QStringLiteral("Could not relink the entry:\n%1").arg( error )
			);
			return;
		}

		lastDir = QFileInfo( path ).absolutePath();
		populate( record->id );
		const QString displayName = record->title.isEmpty() ? QFileInfo( path ).fileName() : record->title;
		setStatus( QStringLiteral("Relinked \"%1\"; the library record was kept.").arg( displayName ) );
	}

	void revealSelected()
	{
		const std::optional< LocalLibrary::Record > record = selectedRecord();
		if (!record)
			return;

		const QString directory = QFileInfo( record->path ).absolutePath();
		if (directory.isEmpty() || !QDir( directory ).exists())
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Reveal folder"),
				QStringLiteral("The containing folder does not exist:\n%1").arg( directory )
			);
			return;
		}

		// A local-file URL lets the desktop open the directory without this dialog needing a file manager API.
		if (!QDesktopServices::openUrl( QUrl::fromLocalFile( directory ) ))
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Reveal folder"),
				QStringLiteral("The desktop could not open the folder:\n%1").arg( directory )
			);
			return;
		}

		setStatus( QStringLiteral("Opened \"%1\".").arg( directory ) );
	}

	void refreshList()
	{
		const QString id = selectedId();
		library.refreshMissingStates();
		populate( id );
		setStatus( QStringLiteral("Refreshed the file states of the listed entries.") );
	}

	void addSelectedToPreset()
	{
		const std::optional< LocalLibrary::Record > record = selectedRecord();
		if (!record)
			return;

		if (!addToPreset)
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Information, QStringLiteral("Add to preset"),
				QStringLiteral("This window was opened without a preset callback.")
			);
			return;
		}

		const QFileInfo info( record->path );
		if (record->missing || !info.isFile())
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Add to preset"),
				QStringLiteral("The file is missing. Relink it before adding it to a preset:\n%1").arg( record->path )
			);
			updateActionState();
			return;
		}

		if (!local_library_dialog_detail::isEngineLoadableFile( info ))
		{
			local_library_dialog_detail::showPlainMessage(
				this, QMessageBox::Warning, QStringLiteral("Add to preset"),
				QStringLiteral("Only present engine-loadable files can be added directly. "
					"A generic ZIP/7z archive must be extracted first.")
			);
			return;
		}

		// The only place this dialog invokes the adapter.  The adapter validates the path again and owns the
		// preset mutation.
		addToPreset( record->path );
		setStatus( QStringLiteral("Added \"%1\" to the current preset.").arg( local_library_dialog_detail::displayTitle( *record ) ) );
	}

	// A completion that arrives after the dialog was closed must not touch the UI any more.  Bumping the
	// generation here is enough: the pending flag is cleared and the watcher itself is destroyed with the dialog.
	void done( int result ) override
	{
		invalidateArtworkRequest();
		invalidateScanRequest();
		QDialog::done( result );
	}

	void closeEvent( QCloseEvent * event ) override
	{
		invalidateArtworkRequest();
		invalidateScanRequest();
		QDialog::closeEvent( event );
	}

 private:

	LocalLibrary & library;
	std::function< void( const QString & ) > addToPreset;

	QLabel * bannerLabel = nullptr;
	QLabel * headingLabel = nullptr;
	QLabel * statusLabel = nullptr;
	QLabel * artworkPreviewLabel = nullptr;
	QTreeWidget * recordView = nullptr;

	QPushButton * importButton = nullptr;
	QPushButton * editButton = nullptr;
	QPushButton * relinkButton = nullptr;
	QPushButton * revealButton = nullptr;
	QPushButton * showArtworkButton = nullptr;
	QPushButton * scanMetadataButton = nullptr;
	QPushButton * refreshButton = nullptr;
	QPushButton * addButton = nullptr;
	QPushButton * closeButton = nullptr;

	QFutureWatcher< QImage > * artworkWatcher = nullptr;
	int artworkGeneration = 0;
	int artworkRequestGeneration = 0;
	bool artworkRequestPending = false;
	QString artworkRequestId;

	QFutureWatcher< LibraryMetadataScan::Result > * scanWatcher = nullptr;
	int scanGeneration = 0;
	int scanRequestGeneration = 0;
	bool scanRequestPending = false;
	QString scanRequestId;
	QString scanRequestPath;

	QString lastDir;

};


//======================================================================================================================
/** Opens the library browser at the given store.
  *
  * loadError is the error string returned by LocalLibrary::load() (empty on success); it is shown as a banner and,
  * together with library.isReadOnly(), disables the mutating buttons.  addToPreset is called only when the user
  * explicitly clicks "Add to preset" on a present engine-loadable file.
  */
inline void showLocalLibraryDialog(
	QWidget * parent,
	LocalLibrary & library,
	const QString & loadError,
	const std::function< void( const QString & ) > & addToPreset
){
	LocalLibraryDialog dialog( parent, library, loadError, addToPreset );
	dialog.exec();
}


//======================================================================================================================


#endif // LOCAL_LIBRARY_DIALOG_INCLUDED