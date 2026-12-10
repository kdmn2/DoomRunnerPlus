//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      (library workspace feature)
// Description: optional DoomLauncher-inspired workspace for browsing and launching presets
//======================================================================================================================

#include "LibraryWorkspace.hpp"
#include "ui_LibraryWorkspace.h"

#include <QAbstractItemView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>

//======================================================================================================================

namespace {

/// Replaces line-breaking control characters so a single list row stays a single row.
QString singleLine( const QString & text )
{
	QString result = text;
	result.replace( QLatin1Char('\r'), QLatin1Char(' ') );
	result.replace( QLatin1Char('\n'), QLatin1Char(' ') );
	result.replace( QLatin1Char('\t'), QLatin1Char(' ') );
	return result;
}

QString presetDisplayName( const QString & name )
{
	const QString line = singleLine( name );
	return line.isEmpty() ? QStringLiteral("(unnamed preset)") : line;
}

QString detailValue( const QString & value )
{
	return value.isEmpty() ? QStringLiteral("Not set") : value;
}

QStringList searchTokens( const QString & phrase )
{
	return phrase.simplified().split( QLatin1Char(' '), Qt::SkipEmptyParts );
}

bool entryMatches( const LibraryWorkspace::Entry & entry, const QStringList & tokens )
{
	for (const QString & token : tokens)
	{
		if ( !entry.name.contains( token, Qt::CaseInsensitive )
		  && !entry.engine.contains( token, Qt::CaseInsensitive )
		  && !entry.iwad.contains( token, Qt::CaseInsensitive ) )
		{
			return false;
		}
	}
	return true;
}

QString resultCountText( int visible, int total )
{
	if (total == 0)
		return QStringLiteral("No presets");

	if (visible == total)
		return QStringLiteral("%1 %2").arg( visible ).arg( visible == 1 ? "preset" : "presets" );

	return QStringLiteral("%1 of %2 presets").arg( visible ).arg( total );
}

} // namespace

//======================================================================================================================

LibraryWorkspace::LibraryWorkspace( QWidget * parent )
	: QWidget( parent ), ui( new Ui::LibraryWorkspace )
{
	ui->setupUi( this );

	ui->prevButton->setIcon( style()->standardIcon( QStyle::SP_ArrowUp ) );
	ui->nextButton->setIcon( style()->standardIcon( QStyle::SP_ArrowDown ) );

	// Preset names and content filenames are untrusted and must never be interpreted as rich text.
	ui->browserEmptyLabel->setTextFormat( Qt::PlainText );
	ui->detailsEmptyLabel->setTextFormat( Qt::PlainText );
	ui->titleLabel->setTextFormat( Qt::PlainText );
	ui->engineValueLabel->setTextFormat( Qt::PlainText );
	ui->iwadValueLabel->setTextFormat( Qt::PlainText );
	ui->loadOrderEmptyLabel->setTextFormat( Qt::PlainText );

	ui->playButton->setAutoDefault( false );
	ui->editButton->setAutoDefault( false );

	connect( ui->searchLine, &QLineEdit::textChanged, this, &ThisClass::onSearchTextChanged );
	connect( ui->presetList, &QListWidget::currentRowChanged, this, &ThisClass::onCurrentRowChanged );
	connect( ui->prevButton, &QToolButton::clicked, this, &ThisClass::selectPrevious );
	connect( ui->nextButton, &QToolButton::clicked, this, &ThisClass::selectNext );
	connect( ui->playButton, &QPushButton::clicked, this, &ThisClass::playSelected );
	connect( ui->editButton, &QPushButton::clicked, this, &ThisClass::editSelected );

	// Standard Tab navigation through the whole workspace, including the explicit navigation buttons.
	setTabOrder( ui->searchLine, ui->presetList );
	setTabOrder( ui->presetList, ui->prevButton );
	setTabOrder( ui->prevButton, ui->nextButton );
	setTabOrder( ui->nextButton, ui->playButton );
	setTabOrder( ui->playButton, ui->editButton );

	ui->splitter->setStretchFactor( 0, 2 );
	ui->splitter->setStretchFactor( 1, 3 );
	ui->splitter->setSizes( { 320, 560 } );

	rebuildVisibleList();
}

LibraryWorkspace::~LibraryWorkspace()
{
	delete ui;
}

void LibraryWorkspace::setEntries( const QList<Entry> & entries, int selectedPresetIndex )
{
	entries_ = entries;
	preferredPresetIndex_ = selectedPresetIndex;
	rebuildVisibleList();
}

void LibraryWorkspace::focusBrowser()
{
	if (ui->browserStack->currentWidget() == ui->browserListPage && ui->presetList->count() > 0)
	{
		ui->presetList->setFocus( Qt::OtherFocusReason );
	}
	else
	{
		ui->searchLine->setFocus( Qt::OtherFocusReason );
		ui->searchLine->selectAll();
	}
}

void LibraryWorkspace::setLaunchEnabled( bool enabled )
{
	launchEnabled_ = enabled;
	updateActionState();
}

void LibraryWorkspace::onSearchTextChanged( const QString & /*text*/ )
{
	rebuildVisibleList();
}

void LibraryWorkspace::onCurrentRowChanged( int row )
{
	if (row < 0)
	{
		preferredPresetIndex_ = -1;
	}
	else
	{
		const Entry * entry = currentEntry();
		preferredPresetIndex_ = entry ? entry->presetIndex : -1;
	}

	updateDetails();
	updateNavigation();
	updateActionState();
}

void LibraryWorkspace::selectPrevious()
{
	const int count = ui->presetList->count();
	if (count == 0)
		return;

	const int row = ui->presetList->currentRow();
	int target = row < 0 ? count - 1 : row - 1;
	if (target < 0)
		target = 0;

	ui->presetList->setCurrentRow( target );
	if (QListWidgetItem * item = ui->presetList->item( target ))
		ui->presetList->scrollToItem( item, QAbstractItemView::EnsureVisible );
}

void LibraryWorkspace::selectNext()
{
	const int count = ui->presetList->count();
	if (count == 0)
		return;

	const int row = ui->presetList->currentRow();
	int target = row < 0 ? 0 : row + 1;
	if (target >= count)
		target = count - 1;

	ui->presetList->setCurrentRow( target );
	if (QListWidgetItem * item = ui->presetList->item( target ))
		ui->presetList->scrollToItem( item, QAbstractItemView::EnsureVisible );
}

void LibraryWorkspace::playSelected()
{
	if (!launchEnabled_)
		return;

	if (const Entry * entry = currentEntry())
		emit playRequested( entry->presetIndex );
}

void LibraryWorkspace::editSelected()
{
	if (const Entry * entry = currentEntry())
		emit editRequested( entry->presetIndex );
}

const LibraryWorkspace::Entry * LibraryWorkspace::currentEntry() const
{
	const int row = ui->presetList->currentRow();
	if (row < 0 || row >= ui->presetList->count())
		return nullptr;

	const QListWidgetItem * item = ui->presetList->item( row );
	if (!item)
		return nullptr;

	const int sourceRow = item->data( Qt::UserRole ).toInt();
	if (sourceRow < 0 || sourceRow >= entries_.size())
		return nullptr;

	return &entries_[ sourceRow ];
}

void LibraryWorkspace::rebuildVisibleList()
{
	const QStringList tokens = searchTokens( ui->searchLine->text() );
	int selectedRow = -1;

	{
		const QSignalBlocker blocker( ui->presetList );

		ui->presetList->clear();

		for (int i = 0; i < entries_.size(); ++i)
		{
			const Entry & entry = entries_[ i ];
			if (!entryMatches( entry, tokens ))
				continue;

			auto * item = new QListWidgetItem( presetDisplayName( entry.name ), ui->presetList );
			item->setData( Qt::UserRole, i );

			if (preferredPresetIndex_ >= 0 && entry.presetIndex == preferredPresetIndex_ && selectedRow < 0)
				selectedRow = ui->presetList->count() - 1;
		}

		// Refreshing and filtering only update the view; they never emit playRequested() or editRequested().
		if (selectedRow >= 0)
		{
			ui->presetList->setCurrentRow( selectedRow );
			if (QListWidgetItem * item = ui->presetList->item( selectedRow ))
				ui->presetList->scrollToItem( item, QAbstractItemView::EnsureVisible );
		}
		else
		{
			ui->presetList->setCurrentRow( -1 );
		}
	}

	updateBrowserState();
	updateDetails();
	updateNavigation();
	updateActionState();
}

void LibraryWorkspace::updateBrowserState()
{
	const int visible = ui->presetList->count();
	const int total = entries_.size();

	if (visible == 0)
	{
		ui->browserStack->setCurrentWidget( ui->browserEmptyPage );

		if (total == 0)
		{
			ui->browserEmptyLabel->setText(
				QStringLiteral("No presets available.\nCreate a preset in the Classic workspace to see it here.")
			);
		}
		else
		{
			ui->browserEmptyLabel->setText(
				QStringLiteral("No presets match your search.\nTry a different name, engine or IWAD.")
			);
		}
	}
	else
	{
		ui->browserStack->setCurrentWidget( ui->browserListPage );
	}

	ui->resultCountLabel->setText( resultCountText( visible, total ) );
}

void LibraryWorkspace::updateDetails()
{
	const Entry * entry = currentEntry();

	if (!entry)
	{
		ui->detailsStack->setCurrentWidget( ui->detailsEmptyPage );

		if (entries_.isEmpty())
			ui->detailsEmptyLabel->setText( QStringLiteral("No presets available yet.") );
		else if (ui->presetList->count() == 0)
			ui->detailsEmptyLabel->setText( QStringLiteral("No matching preset.") );
		else
			ui->detailsEmptyLabel->setText(
				QStringLiteral("Select a preset to see its engine, IWAD and load order.")
			);

		return;
	}

	ui->detailsStack->setCurrentWidget( ui->detailsPage );

	ui->titleLabel->setText( presetDisplayName( entry->name ) );
	ui->engineValueLabel->setText( detailValue( entry->engine ) );
	ui->iwadValueLabel->setText( detailValue( entry->iwad ) );

	ui->loadOrderList->clear();
	for (const QString & filename : entry->loadOrder)
		ui->loadOrderList->addItem( filename.isEmpty() ? QStringLiteral("(empty filename)") : filename );

	if (entry->loadOrder.isEmpty())
		ui->loadOrderStack->setCurrentWidget( ui->loadOrderEmptyPage );
	else
		ui->loadOrderStack->setCurrentWidget( ui->loadOrderListPage );

	ui->loadOrderList->scrollToTop();
}

void LibraryWorkspace::updateNavigation()
{
	const int count = ui->presetList->count();
	const int row = ui->presetList->currentRow();

	ui->prevButton->setEnabled( count > 0 && row != 0 );
	ui->nextButton->setEnabled( count > 0 && row != count - 1 );
}

void LibraryWorkspace::updateActionState()
{
	const bool hasVisibleSelection = currentEntry() != nullptr;

	ui->playButton->setEnabled( hasVisibleSelection && launchEnabled_ );
	ui->editButton->setEnabled( hasVisibleSelection );
}
