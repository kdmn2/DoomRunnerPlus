//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      (library workspace feature)
// Description: optional DoomLauncher-inspired workspace for browsing and launching presets
//======================================================================================================================

#ifndef LIBRARY_WORKSPACE_INCLUDED
#define LIBRARY_WORKSPACE_INCLUDED

#include "Essential.hpp"

#include <QWidget>
#include <QList>
#include <QString>
#include <QStringList>

namespace Ui
{
	class LibraryWorkspace;
}

//======================================================================================================================
/// A compact, keyboard-navigable browser of playable presets with a read-only details panel.
/**
  * The workspace only displays a snapshot of presets supplied by the main window. Selecting an entry or changing the
  * search phrase changes the view, never the presets themselves. Launching and editing are explicit actions performed
  * through the action buttons; the widget emits a request carrying the opaque source row of the visible selection.
  */
class LibraryWorkspace : public QWidget {

	Q_OBJECT

	using ThisClass = LibraryWorkspace;

 public:

	/// One playable preset as shown in the workspace.
	struct Entry
	{
		int presetIndex = -1;   ///< opaque source row in the current snapshot (not a display name)
		QString name;
		QString engine;
		QString iwad;
		QStringList loadOrder;  ///< content files in the exact order they are passed to the engine
	};

	explicit LibraryWorkspace( QWidget * parent = nullptr );
	~LibraryWorkspace() override;

	/// Replaces the displayed snapshot and selects the entry with the supplied source row when it is visible.
	void setEntries( const QList<Entry> & entries, int selectedPresetIndex );

	/// Moves keyboard focus to the preset list, or to the search field when the list has no visible entries.
	void focusBrowser();

	/// Enables or disables launching. Editing remains available whenever a visible preset is selected.
	void setLaunchEnabled( bool enabled );

 signals:

	/// Emitted only when the user explicitly presses Play with a valid visible selection.
	void playRequested( int presetIndex );

	/// Emitted only when the user explicitly presses Edit with a valid visible selection.
	void editRequested( int presetIndex );

 private slots:

	void onSearchTextChanged( const QString & text );
	void onCurrentRowChanged( int row );
	void selectPrevious();
	void selectNext();
	void playSelected();
	void editSelected();

 private:

	const Entry * currentEntry() const;

	void rebuildVisibleList();
	void updateBrowserState();
	void updateDetails();
	void updateNavigation();
	void updateActionState();

	Ui::LibraryWorkspace * ui;

	QList<Entry> entries_;
	int preferredPresetIndex_ = -1;  ///< source row to restore when it is still visible
	bool launchEnabled_ = true;

};

//======================================================================================================================

#endif // LIBRARY_WORKSPACE_INCLUDED
