#include "LibraryWorkspace.hpp"

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QStackedWidget>
#include <QToolButton>

#include <cstdio>

static int failures = 0;

static void check( bool condition, const char * message )
{
	if (condition)
	{
		std::printf( "PASS: %s\n", message );
	}
	else
	{
		std::printf( "FAIL: %s\n", message );
		++failures;
	}
}

static LibraryWorkspace::Entry makeEntry( int index, const QString & name, const QString & engine,
                                          const QString & iwad, const QStringList & loadOrder = {} )
{
	LibraryWorkspace::Entry entry;
	entry.presetIndex = index;
	entry.name = name;
	entry.engine = engine;
	entry.iwad = iwad;
	entry.loadOrder = loadOrder;
	return entry;
}

int main( int argc, char ** argv )
{
	QApplication app( argc, argv );

	LibraryWorkspace workspace;
	workspace.resize( 880, 560 );

	auto * searchLine = workspace.findChild< QLineEdit * >( "searchLine" );
	auto * presetList = workspace.findChild< QListWidget * >( "presetList" );
	auto * titleLabel = workspace.findChild< QLabel * >( "titleLabel" );
	auto * playButton = workspace.findChild< QPushButton * >( "playButton" );
	auto * editButton = workspace.findChild< QPushButton * >( "editButton" );
	auto * prevButton = workspace.findChild< QToolButton * >( "prevButton" );
	auto * nextButton = workspace.findChild< QToolButton * >( "nextButton" );
	auto * browserStack = workspace.findChild< QStackedWidget * >( "browserStack" );
	auto * browserEmptyPage = workspace.findChild< QWidget * >( "browserEmptyPage" );
	auto * detailsStack = workspace.findChild< QStackedWidget * >( "detailsStack" );
	auto * detailsPage = workspace.findChild< QWidget * >( "detailsPage" );
	auto * detailsEmptyPage = workspace.findChild< QWidget * >( "detailsEmptyPage" );
	auto * loadOrderStack = workspace.findChild< QStackedWidget * >( "loadOrderStack" );
	auto * loadOrderListPage = workspace.findChild< QWidget * >( "loadOrderListPage" );
	auto * loadOrderEmptyPage = workspace.findChild< QWidget * >( "loadOrderEmptyPage" );
	auto * loadOrderList = workspace.findChild< QListWidget * >( "loadOrderList" );

	check( searchLine && presetList && titleLabel && playButton && editButton && prevButton && nextButton
	    && browserStack && browserEmptyPage && detailsStack && detailsPage && detailsEmptyPage
	    && loadOrderStack && loadOrderListPage && loadOrderEmptyPage && loadOrderList,
		"workspace contains all expected child widgets" );

	int playCount = 0;
	int editCount = 0;
	int lastPlay = -2;
	int lastEdit = -2;
	QObject::connect( &workspace, &LibraryWorkspace::playRequested,
		[&]( int index ) { ++playCount; lastPlay = index; } );
	QObject::connect( &workspace, &LibraryWorkspace::editRequested,
		[&]( int index ) { ++editCount; lastEdit = index; } );

	QList< LibraryWorkspace::Entry > entries;
	entries.append( makeEntry( 0, QStringLiteral("Alpha"), QStringLiteral("GZDoom"),
		QStringLiteral("doom2.wad"), { QStringLiteral("a.wad"), QStringLiteral("b.pk3") } ) );
	entries.append( makeEntry( 1, QStringLiteral("Alpha"), QStringLiteral("PrBoom+"),
		QStringLiteral("doom.wad"), { QStringLiteral("c.wad") } ) );
	entries.append( makeEntry( 2, QStringLiteral("Beta"), QStringLiteral("DSDA-Doom"),
		QStringLiteral("heretic.wad") ) );

	workspace.setEntries( entries, 1 );

	check( presetList->count() == 3, "all entries are visible initially" );
	check( presetList->currentRow() == 1, "supplied source row is selected" );
	check( titleLabel->text() == QStringLiteral("Alpha"), "details show selected preset name" );
	check( playButton->isEnabled(), "play is enabled with a visible selection" );
	check( editButton->isEnabled(), "edit is enabled with a visible selection" );
	check( playCount == 0 && editCount == 0, "setEntries does not emit an action" );
	check( detailsStack->currentWidget() == detailsPage, "details page is shown for a selection" );
	check( loadOrderStack->currentWidget() == loadOrderListPage, "load order list is shown for content files" );
	check( loadOrderList->count() == 1, "selected preset load order is displayed" );

	searchLine->setText( QStringLiteral("prboom") );
	check( presetList->count() == 1, "engine search matches one preset" );
	check( presetList->currentRow() == 0, "selected source row survives filtering" );
	check( playButton->isEnabled(), "play remains enabled when the selection is visible" );
	check( playCount == 0 && editCount == 0, "filtering does not emit an action" );

	searchLine->setText( QStringLiteral("doom2") );
	check( presetList->count() == 1, "IWAD search matches one preset" );
	check( presetList->currentRow() == -1, "selection is cleared when it is filtered out" );
	check( !playButton->isEnabled() && !editButton->isEnabled(), "actions are disabled without a visible selection" );
	check( detailsStack->currentWidget() == detailsEmptyPage, "details show the empty state without a selection" );
	check( playCount == 0 && editCount == 0, "hiding the selection does not emit an action" );

	searchLine->setText( QStringLiteral("does-not-exist") );
	check( presetList->count() == 0, "no-results search empties the list" );
	check( browserStack->currentWidget() == browserEmptyPage, "no-results state is shown" );
	check( !playButton->isEnabled() && !editButton->isEnabled(), "actions are disabled for no results" );

	searchLine->clear();
	check( presetList->count() == 3, "clearing search restores all entries" );
	check( presetList->currentRow() == 1, "clearing search restores the preferred selection" );
	check( playCount == 0 && editCount == 0, "search changes never emit actions" );

	presetList->setCurrentRow( 0 );
	check( playCount == 0 && editCount == 0, "changing selection does not emit an action" );
	check( titleLabel->text() == QStringLiteral("Alpha"), "details follow the current selection" );
	check( loadOrderList->count() == 2, "load order follows the current selection" );

	playButton->click();
	check( playCount == 1 && lastPlay == 0, "play emits the opaque source row of the selected preset" );

	editButton->click();
	check( editCount == 1 && lastEdit == 0, "edit emits the opaque source row of the selected preset" );

	workspace.setLaunchEnabled( false );
	check( !playButton->isEnabled(), "play is disabled while the launch guard is active" );
	check( editButton->isEnabled(), "edit stays enabled while the launch guard is active" );
	playButton->click();
	check( playCount == 1, "disabled play cannot emit an action" );
	workspace.setLaunchEnabled( true );
	check( playButton->isEnabled(), "play is re-enabled after the launch guard clears" );

	nextButton->click();
	check( presetList->currentRow() == 1, "explicit next button moves the selection" );
	check( playCount == 1 && editCount == 1, "explicit navigation does not emit an action" );
	nextButton->click();
	check( presetList->currentRow() == 2, "explicit next button reaches the last preset" );
	check( !nextButton->isEnabled(), "next is disabled at the end of the list" );
	prevButton->click();
	check( presetList->currentRow() == 1, "explicit previous button moves the selection back" );

	// Duplicate display names must still resolve to the correct opaque source row.
	presetList->setCurrentRow( 1 );
	playButton->click();
	check( lastPlay == 1, "duplicate names emit the source row of the actual selected item" );

	QList< LibraryWorkspace::Entry > untrusted;
	untrusted.append( makeEntry( 7, QStringLiteral("<b>Not bold</b>"), QStringLiteral("<i>engine</i>"),
		QStringLiteral("<script>alert(1)</script>"), { QStringLiteral("<img src=x>") } ) );
	workspace.setEntries( untrusted, 7 );
	check( presetList->item( 0 )->text() == QStringLiteral("<b>Not bold</b>"), "untrusted name is displayed literally in the list" );
	check( titleLabel->text() == QStringLiteral("<b>Not bold</b>"), "untrusted name is displayed literally in details" );
	check( titleLabel->textFormat() == Qt::PlainText, "details title is forced to plain text" );
	check( loadOrderList->item( 0 )->text() == QStringLiteral("<img src=x>"), "untrusted filename is displayed literally" );

	workspace.setEntries( {}, -1 );
	check( presetList->count() == 0, "empty snapshot shows no list entries" );
	check( browserStack->currentWidget() == browserEmptyPage, "empty snapshot shows the empty state" );
	check( !playButton->isEnabled() && !editButton->isEnabled(), "actions are disabled for an empty snapshot" );
	check( detailsStack->currentWidget() == detailsEmptyPage, "details show the empty state for an empty snapshot" );

	workspace.setEntries( entries, 0 );
	searchLine->setText( QStringLiteral("nothing") );
	check( presetList->count() == 0 && playCount == 2 && editCount == 1,
		"empty search result after refresh still emits nothing" );

	std::printf( "\n%s (%d failure(s))\n", failures == 0 ? "ALL CHECKS PASSED" : "CHECKS FAILED", failures );
	return failures == 0 ? 0 : 1;
}
