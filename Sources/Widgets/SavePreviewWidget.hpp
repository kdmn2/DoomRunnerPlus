//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: compact, asynchronous preview panel for a selected ZDoom-family .zds save
//======================================================================================================================
//
// This widget is intentionally header-only and deliberately has no Q_OBJECT, so it can be included directly by
// MainWindow.cpp without adding a new source file to DoomRunner.pro or running moc over it.  It only presents the
// optional info.json metadata and savepic.png thumbnail that Sources/Utils/ZDoomSavePreview.hpp already reads.
//
// The file read and the PNG decode happen on a QtConcurrent worker thread.  Only a QImage crosses the thread
// boundary; the GUI thread is the only place that creates a QPixmap.  A single-slot queue keeps at most one read in
// flight, and a monotonically increasing request id discards results that no longer match the current selection,
// save directory, engine or window lifetime.
//
// Nothing here is required for launching a save.  A missing, non-ZIP or unreadable save only changes the fallback
// text in this panel; the save combo box, the selected file name and the -loadgame argument are untouched.

#ifndef SAVE_PREVIEW_WIDGET_INCLUDED
#define SAVE_PREVIEW_WIDGET_INCLUDED


#include "Essential.hpp"

#include "Utils/ZDoomSavePreview.hpp"

#include <QWidget>
#include <QLabel>
#include <QFont>
#include <QImage>
#include <QImageReader>
#include <QBuffer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPixmap>
#include <QTimer>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QSize>
#include <QString>
#include <QStringList>

#include <QtConcurrent/QtConcurrentRun>


//======================================================================================================================
/** Compact metadata + thumbnail panel for the currently selected ZIP-based ZDoom save.
  *
  * Call setActive() with whether the "Load saved game" launch mode is current, and setSaveFile() with the absolute
  * path of the selected save.  A non-.zds path, an empty path or an inactive panel clears the presentation; it never
  * blocks or changes the selection.  All filesystem access is optional and asynchronous.
  */
class SavePreviewWidget : public QWidget
{

	using ThisClass = SavePreviewWidget;

 public:

	explicit SavePreviewWidget( QWidget * parent = nullptr )
		: QWidget( parent )
	{
		setObjectName( QStringLiteral("savePreviewWidget") );
		setSizePolicy( QSizePolicy::Preferred, QSizePolicy::Fixed );
		setMaximumHeight( maxPreviewHeight + 10 );

		auto * layout = new QHBoxLayout( this );
		layout->setContentsMargins( 0, 4, 0, 0 );
		layout->setSpacing( 8 );

		imageLabel_ = new QLabel( this );
		imageLabel_->setObjectName( QStringLiteral("savePreviewImage") );
		imageLabel_->setAlignment( Qt::AlignCenter );
		imageLabel_->setFrameShape( QFrame::StyledPanel );
		imageLabel_->setMinimumSize( 160, 120 );
		imageLabel_->setMaximumSize( maxPreviewWidth, maxPreviewHeight );
		imageLabel_->setSizePolicy( QSizePolicy::Fixed, QSizePolicy::Fixed );
		imageLabel_->setTextFormat( Qt::PlainText );
		imageLabel_->setWordWrap( true );
		layout->addWidget( imageLabel_, 0, Qt::AlignTop );

		auto * textLayout = new QVBoxLayout();
		textLayout->setContentsMargins( 0, 0, 0, 0 );
		textLayout->setSpacing( 2 );

		titleLabel_ = new QLabel( this );
		titleLabel_->setTextFormat( Qt::PlainText );
		titleLabel_->setWordWrap( true );
		titleLabel_->setTextInteractionFlags( Qt::TextSelectableByMouse );
		QFont titleFont = titleLabel_->font();
		titleFont.setBold( true );
		titleLabel_->setFont( titleFont );

		detailLabel_ = new QLabel( this );
		detailLabel_->setTextFormat( Qt::PlainText );
		detailLabel_->setWordWrap( true );
		detailLabel_->setTextInteractionFlags( Qt::TextSelectableByMouse );

		textLayout->addWidget( titleLabel_ );
		textLayout->addWidget( detailLabel_ );
		textLayout->addStretch( 1 );
		layout->addLayout( textLayout, 1 );

		hide();

		connect( &watcher_, &QFutureWatcher< Result >::finished, this, [ this ]() { onFutureFinished(); } );
	}

	~SavePreviewWidget() override = default;

	/// Shows or hides the panel for a launch mode without forgetting the last selected save path.
	void setActive( bool active )
	{
		if (active_ == active)
		{
			updateVisibility();
			return;
		}

		active_ = active;
		if (!active_)
		{
			cancelPendingPreview();
			hasContent_ = false;
			clearLabels();
			updateVisibility();
			return;
		}

		// Reactivation must re-check the suffix: a nonempty remembered path is not necessarily a ZDoom save.
		// Otherwise toggling the launch mode with an ordinary .sav selected would start a preview read and
		// surface the ".zds archive" error panel for a save that never had a preview.
		if (isZDoomSavePath( currentPath_ ))
		{
			showLoading( currentPath_ );
			requestPreview( currentPath_ );
		}
		else
		{
			hasContent_ = false;
			clearLabels();
		}
		updateVisibility();
	}

	/// Selects a save path; an empty or non-.zds path clears the panel and cancels any pending read.
	void setSaveFile( const QString & filePath )
	{
		if (filePath == currentPath_ && (hasContent_ || watcher_.isRunning() || pending_.valid))
		{
			updateVisibility();
			return;
		}

		currentPath_ = filePath;

		if (!isZDoomSavePath( filePath ))
		{
			cancelPendingPreview();
			hasContent_ = false;
			clearLabels();
			updateVisibility();
			return;
		}

		if (!active_)
		{
			cancelPendingPreview();
			hasContent_ = false;
			updateVisibility();
			return;
		}

		showLoading( filePath );
		requestPreview( filePath );
	}

	/// Clears the panel and forgets the current path.
	void clearPreview()
	{
		cancelPendingPreview();
		currentPath_.clear();
		hasContent_ = false;
		clearLabels();
		updateVisibility();
	}

	/// Invalidates any in-flight read (used when the window closes); the worker result is discarded on arrival.
	void cancelPendingPreview()
	{
		++requestCounter_;
		pending_ = Request();
	}

 private:

	struct Request
	{
		quint64 id = 0;
		QString path;
		bool valid = false;
	};

	struct Result
	{
		quint64 id = 0;
		QString path;
		doom::ZDoomSavePreview preview;
		QImage image;   ///< decoded and already scaled thumbnail, valid only in the GUI thread as a QPixmap
	};

	static constexpr int maxPreviewWidth = 256;
	static constexpr int maxPreviewHeight = 192;

	static bool isZDoomSavePath( const QString & filePath )
	{
		if (filePath.isEmpty())
			return false;
		return QFileInfo( filePath ).suffix().compare( QStringLiteral("zds"), Qt::CaseInsensitive ) == 0;
	}

	void requestPreview( const QString & filePath )
	{
		if (filePath.isEmpty())
			return;

		const quint64 id = ++requestCounter_;
		pending_.id = id;
		pending_.path = filePath;
		pending_.valid = true;

		if (!watcher_.isRunning())
			startPendingRequest();
	}

	void startPendingRequest()
	{
		if (!pending_.valid || watcher_.isRunning())
			return;

		const Request request = pending_;
		pending_ = Request();

		if (request.id != requestCounter_)
			return;

		watcher_.setFuture( QtConcurrent::run( [ request ]()
		{
			Result result;
			result.id = request.id;
			result.path = request.path;
			result.preview = doom::readZDoomSavePreview( request.path );

			if (result.preview.hasImage && !result.preview.png.isEmpty())
				decodeThumbnail( result );

			return result;
		} ) );
	}

	/// Worker-thread helper: force the PNG plugin and bound the decoded pixels before returning a QImage.
	static void decodeThumbnail( Result & result )
	{
		QBuffer buffer( &result.preview.png );
		if (!buffer.open( QIODevice::ReadOnly ))
			return;

		QImageReader reader( &buffer );
		reader.setFormat( QByteArrayLiteral("png") );
		reader.setDecideFormatFromContent( false );
		reader.setAutoTransform( true );

		QSize target( result.preview.pngWidth, result.preview.pngHeight );
		if (target.isEmpty())
			target = reader.size();
		if (target.width() <= 0 || target.height() <= 0)
			return;

		if (target.width() > maxPreviewWidth || target.height() > maxPreviewHeight)
			target.scale( maxPreviewWidth, maxPreviewHeight, Qt::KeepAspectRatio );
		reader.setScaledSize( target );

		QImage image = reader.read();
		if (image.isNull())
			return;

		// Keep the same pixel bounds that ZDoomSavePreview validated.  QImageReader normally honours
		// setScaledSize(), but a decoder that ignores it must not hand an unbounded image to the GUI.
		const qint64 pixels = qint64( image.width() ) * qint64( image.height() );
		if (image.width() > doom::save_preview_limits::MaxPngDimension
		 || image.height() > doom::save_preview_limits::MaxPngDimension
		 || pixels > qint64( doom::save_preview_limits::MaxPngPixels ))
			return;

		// Defensive second scale: this keeps the widget compact even if a plugin ignored setScaledSize().
		if (image.width() > maxPreviewWidth || image.height() > maxPreviewHeight)
			image = image.scaled( maxPreviewWidth, maxPreviewHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation );

		result.image = image;
	}

	void onFutureFinished()
	{
		const Result result = watcher_.result();

		if (result.id == requestCounter_ && result.path == currentPath_ && active_)
			applyResult( result );

		// A newer selection may have been queued while this read was running.  Defer the start so
		// setFuture() is called after QFutureWatcher has fully finished with the previous future.
		QTimer::singleShot( 0, this, [ this ]() { startPendingRequest(); } );
	}

	void applyResult( const Result & result )
	{
		const doom::ZDoomSavePreview & preview = result.preview;
		const QFileInfo fileInfo( result.path );

		QString title;
		QStringList details;

		if (preview.status == ReadStatus::Success)
		{
			title = preview.hasMetadata && !preview.metadata.title.isEmpty()
				? preview.metadata.title
				: fileInfo.completeBaseName();
			if (title.isEmpty())
				title = fileInfo.fileName();

			if (preview.hasMetadata)
			{
				if (!preview.metadata.map.isEmpty())
					details << QStringLiteral("Map: ") + preview.metadata.map;
				if (!preview.metadata.engine.isEmpty())
					details << QStringLiteral("Engine: ") + preview.metadata.engine;
				if (details.isEmpty())
					details << QStringLiteral("No map or engine metadata");
			}
			else
			{
				details << QStringLiteral("No save metadata");
			}

			if (!preview.hasImage)
				details << QStringLiteral("No preview image");
		}
		else
		{
			title = fileInfo.completeBaseName();
			if (title.isEmpty())
				title = fileInfo.fileName();
			details << statusMessage( preview.status );
		}

		hasContent_ = true;
		titleLabel_->setText( title );
		detailLabel_->setText( details.join( QStringLiteral("  |  ") ) );

		if (!result.image.isNull())
		{
			imageLabel_->setPixmap( QPixmap::fromImage( result.image ) );
			imageLabel_->setText( QString() );
		}
		else
		{
			imageLabel_->clear();
			imageLabel_->setText( preview.hasImage
				? QStringLiteral("Preview image could not be decoded")
				: QStringLiteral("No preview image") );
		}

		updateVisibility();
	}

	void showLoading( const QString & filePath )
	{
		hasContent_ = true;
		const QFileInfo fileInfo( filePath );
		const QString name = !fileInfo.completeBaseName().isEmpty()
			? fileInfo.completeBaseName()
			: fileInfo.fileName();
		titleLabel_->setText( name );
		detailLabel_->setText( QStringLiteral("Loading save preview...") );
		imageLabel_->clear();
		imageLabel_->setText( QStringLiteral("Loading...") );
		updateVisibility();
	}

	void clearLabels()
	{
		titleLabel_->clear();
		detailLabel_->clear();
		imageLabel_->clear();
	}

	void updateVisibility()
	{
		setVisible( active_ && hasContent_ );
	}

	static QString statusMessage( ReadStatus status )
	{
		switch (status)
		{
			case ReadStatus::NotFound:       return QStringLiteral("Save file was not found");
			case ReadStatus::CantOpen:       return QStringLiteral("Not a readable .zds archive");
			case ReadStatus::InvalidFormat:  return QStringLiteral("Invalid save archive");
			case ReadStatus::FailedToRead:   return QStringLiteral("The save preview could not be read");
			case ReadStatus::InfoNotPresent: return QStringLiteral("No preview information in this save");
			default:                         return QStringLiteral("Preview unavailable");
		}
	}


	QLabel * imageLabel_ = nullptr;
	QLabel * titleLabel_ = nullptr;
	QLabel * detailLabel_ = nullptr;

	QFutureWatcher< Result > watcher_;   ///< only one bounded read is in flight at a time
	Request pending_;                    ///< latest request waiting for the watcher (single-slot queue)
	quint64 requestCounter_ = 0;         ///< monotonically increasing id, used to reject stale results
	QString currentPath_;
	bool active_ = false;
	bool hasContent_ = false;

};


#endif // SAVE_PREVIEW_WIDGET_INCLUDED