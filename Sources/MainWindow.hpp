//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      Jan Broz (Youda008)
// Description: logic of the main window, including all its tabs
//======================================================================================================================

#ifndef MAIN_WINDOW_INCLUDED
#define MAIN_WINDOW_INCLUDED


#include "Dialogs/DialogCommon.hpp"

#include "DataModels/GenericListModel.hpp"
#include "Widgets/ExtendedListView.hpp"  // DnDType
#include "Widgets/ExtendedTreeView.hpp"  // SortKey
#include "Widgets/SearchPanel.hpp"
#include "Dialogs/DMBEditor.hpp"  // DMBEditor::Result
#include "Dialogs/ProcessOutputWindow.hpp"  // non-modal engine output window + ProcessOutcome
#include "UserData.hpp"
#include "UpdateChecker.hpp"
#include "Themes.hpp"  // SystemThemeWatcher
#include "GamepadInput.hpp"
class JsonDocumentCtx;
struct OptionsToLoad;

namespace GameSession { struct Status; }

#include <QMainWindow>
#include <QString>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QElapsedTimer>
#include <QTimer>
#include <QPointer>
class QTableWidget;
class QItemSelection;
class QComboBox;
class QLineEdit;
class QShortcut;
class QPlainTextEdit;
class QCheckBox;
class IdgamesTab;
class CacowardsTab;
class TopWadsTab;
class LocalLibrary;
class SavePreviewWidget;
class LibraryWorkspace;
class QStackedWidget;

#include <QKeySequence>
#include <memory>

namespace Ui
{
	class MainWindow;
}


//======================================================================================================================

class MainWindow : public QMainWindow, private DialogWithPaths {

	Q_OBJECT

	using ThisClass = MainWindow;
	using SuperClass = QMainWindow;

 public:

	explicit MainWindow();
	virtual ~MainWindow() override;

 private: // overridden methods

	virtual void showEvent( QShowEvent * event ) override;
	virtual void timerEvent( QTimerEvent * event ) override;
	virtual void closeEvent( QCloseEvent * event ) override;

 private slots:

	void onWindowShown();

	void onAboutActionTriggered();
	void onSetupActionTriggered();
	void onOptsStorageActionTriggered();
	void onLocalLibraryActionTriggered();
	void onExportToScriptTriggered();
	void onExportToShortcutTriggered();
	//void onImportFromScriptTriggered();

	void onEngineSelected( int index );
	void onConfigSelected( int index );
	void onPresetToggled( const QItemSelection & selected, const QItemSelection & deselected );
	void onIWADToggled( const QItemSelection & selected, const QItemSelection & deselected );
	void onMapPackToggled( const QItemSelection & selected, const QItemSelection & deselected );
	void onModDataChanged( int row, int count, const QVector<int> & roles );

	void onIWADDoubleClicked( const QModelIndex & index );
	void onMapPackDoubleClicked( const QModelIndex & index );
	void onModDoubleClicked( const QModelIndex & index );

	void onMapDirUpdated( const QString & path );
	void refreshMapDirList();

	void onEngineDirBtnClicked();
	void onCloneConfigBtnClicked();

	void presetAdd();
	void presetInsertSeparator();
	void presetDelete();
	void presetClone();
	void presetMoveUp();
	void presetMoveDown();
	void presetMoveToTop();
	void presetMoveToBottom();
	void onPresetDataChanged( int row, int count, const QVector<int> & roles );
	void onPresetsReordered();

	/// Appends a new empty "Dummy preset" if the preset list contains no usable preset.
	void ensureAtLeastOnePreset();

	/// Re-selects the first usable preset if none is currently selected.
	void ensurePresetSelected();

	void searchPanelToggled( bool expanded );
	void searchPresets( const QString & phrase, bool caseSensitive, bool useRegex );

	void onMapIconsToggled();
	void onSortActionTriggered( ExtendedViewCommon<ExtendedTreeView>::SortKey key, Qt::SortOrder order );
	void onMapHelpLabelHideTriggered();

	void modAdd();
	void modAddDir();
	void modAddArg();
	void modCreateNewDMB();
	void modAddExistingDMB();
	void modInsertSeparator();
	void modDelete();
	void modMoveUp();
	void modMoveDown();
	void modMoveToTop();
	void modMoveToBottom();
	void modUncheckAll();
	void onModsInserted( int row, int count );
	void onModsRemoved( int row, int count );
	void onModsDropped( int row, int count, DnDSources dndSource );
	void onMapsAfterModsToggled( bool checked );
	void onModIconsToggled();

	void onModeChosen_Default();
	void onModeChosen_LaunchMap();
	void onModeChosen_SavedGame();
	void onModeChosen_RecordDemo();
	void onModeChosen_ReplayDemo();
	void onModeChosen_ResumeDemo();
	void onMapChanged( const QString & mapName );
	void onSavedGameSelected( int index );
	void onMapChanged_demo( const QString & mapName );
	void onDemoFileChanged_record( const QString & fileName );
	void onDemoFileSelected_replay( int index );
	void onDemoFileSelected_resume( int index );
	void onDemoFileChanged_resume( const QString & fileName );

	void onSkillSelected( int skillIdx );
	void onSkillNumChanged( int skillNum );
	void onNoMonstersToggled( bool checked );
	void onFastMonstersToggled( bool checked );
	void onMonstersRespawnToggled( bool checked );
	void onPistolStartToggled( bool checked );
	void onAllowCheatsToggled( bool checked );
	void onGameOptsBtnClicked();
	void onCompatOptsBtnClicked();
	void onCompatModeSelected( int compatMode );

	void onMultiplayerToggled( bool checked );
	void onMultRoleSelected( int role );
	void onHostChanged( const QString & host );
	void onPortChanged( int port );
	void onNetModeSelected( int mode );
	void onGameModeSelected( int mode );
	void onPlayerCountChanged( int count );
	void onTeamDamageChanged( double damage );
	void onTimeLimitChanged( int limit );
	void onFragLimitChanged( int limit );
	void onPlayerNameChanged( const QString & name );
	void onPlayerColorResetTriggered();

	void onUsePresetNameForConfigsToggled( bool checked );
	void onUsePresetNameForSavesToggled( bool checked );
	void onUsePresetNameForDemosToggled( bool checked );
	void onUsePresetNameForScreenshotsToggled( bool checked );
	void onAltConfigDirChanged( const QString & dir );
	void onAltSaveDirChanged( const QString & dir );
	void onAltDemoDirChanged( const QString & dir );
	void onAltScreenshotDirChanged( const QString & dir );
	void selectAltConfigDir();
	void selectAltSaveDir();
	void selectAltDemoDir();
	void selectAltScreenshotDir();

	void onMonitorSelected( int index );
	void onResolutionXChanged( const QString & xStr );
	void onResolutionYChanged( const QString & yStr );
	void onShowFpsToggled( bool checked );

	void onNoSoundToggled( bool checked );
	void onNoSFXToggled( bool checked );
	void onNoMusicToggled( bool checked );

	void presetEnvVarAdd();
	void presetEnvVarDelete();
	void globalEnvVarAdd();
	void globalEnvVarDelete();

	void onPresetEnvVarDataChanged( int row, int column );
	void onGlobalEnvVarDataChanged( int row, int column );

	void onPresetCmdArgsChanged( const QString & text );
	void onGlobalCmdArgsChanged( const QString & text );
	void onCmdPrefixChanged( const QString & text );
	void onGamescopeToggled( bool checked );
	void onGamescopeArgsChanged( const QString & text );

	void onLaunchBtnClicked();
	void onAddToSteamBtnClicked();

	void nextMainTab();
	void prevMainTab();

 private: // methods

	void adjustUi();

	void setupPresetList();
	void setupIWADList();
	void setupMapPackList();
	void setupModList();

	void setupEnvVarLists();

	void applyCacowardsSettings();
	void applyIdgamesSettings();
	void applyTopWadsSettings();
	void applyDownloaderLogSettings();

	void loadMonitorInfo( QComboBox * box );

	void updateOptionsGrpBoxTitles( const StorageSettings & storageSettings );

	void initAppDataDir();
	void initLocalLibrary();
	static void moveOptionsFromOldDir( QDir oldOptionsDir, QDir newOptionsDir, QString optionsFileName );

	bool saveOptions( const QString & filePath );
	bool reloadOptions( const QString & filePath );
	std::unique_ptr< JsonDocumentCtx > readOptions( const QString & filePath );
	void loadAppearance( const JsonDocumentCtx & optionsDoc, bool loadGeometry );
	void loadTheRestOfOptions( const JsonDocumentCtx & optionsDoc );
	int askForEngineInfoRefresh();

	bool isCacheDirty() const;
	bool saveCache( const QString & filePath );
	bool loadCache( const QString & filePath );

	void restoreLoadedOptions( OptionsToLoad && opts );
	void restorePreset( Preset & preset );

	void restoreSelectedEngine( Preset & preset );
	void handleUnavailableEngine( Preset & preset, const QString & missingName, const QString & missingPath );
	void restoreSelectedConfig( Preset & preset );
	void restoreSelectedIWAD( Preset & preset );
	void restoreSelectedMapPacks( Preset & preset );
	void restoreSelectedMods( Preset & preset );

	void restoreAlternativePaths( const Preset & preset );

	void restoreLaunchAndMultOptions( LaunchOptions & launchOpts, const MultiplayerOptions & multOpts );
	void restoreGameplayOptions( const GameplayOptions & opts );
	void restoreCompatibilityOptions( const CompatibilityOptions & opts );
	void restoreVideoOptions( const VideoOptions & opts );
	void restoreAudioOptions( const AudioOptions & opts );
	void restoreGlobalOptions( const GlobalOptions & opts );

	void restoreEnvVars( const EnvVars & envVars, QTableWidget * table );

	void restoreAppearance( const AppearanceSettings & appearance, bool restoreGeometry );
	void restoreWindowGeometry( const WindowGeometry & geometry );

	void restoreUiState( const UIState & state );
	void restoreSearchPanel( SearchPanel * panel, const SearchState & state );

	/// Wraps the original central widget in a stack and adds the optional library workspace page.
	void setupWorkspaceViews();

	/// Switches between the original classic UI and the library workspace and remembers the choice.
	void setLibraryWorkspaceActive( bool active, bool persist = true );
	bool isLibraryWorkspaceActive() const { return libraryWorkspaceActive_; }

	/// Rebuilds the library snapshot from the preset model and keeps the selected preset highlighted.
	void refreshLibraryWorkspace();

	/// Coalesces preset-model changes into one library refresh after the current event returns.
	void scheduleLibraryWorkspaceRefresh();

	/// Selects a library source row through the same preset-view workflow the classic list uses.
	/** Returns false when the row is out of bounds, is a separator, or no longer matches the snapshot
	  * the library displayed. It never falls back to a different preset. */
	bool selectPresetForLibraryAction( int sourceRow );

	void onLibraryPlayRequested( int presetIndex );
	void onLibraryEditRequested( int presetIndex );

	/// Mirrors the classic launch guard into the library Play button.
	void syncLibraryLaunchState();

	void togglePathStyle( PathStyle style );

	void fillDerivedEngineInfo( DirectList< EngineInfo > & engines, bool refreshAllAutoEngineInfo );

	void runAboutDialog();
	void runSetupDialog();
	void runOptsStorageDialog();
	void runGameOptsDialog();
	void runCompatOptsDialog();
	void runPlayerColorDialog();

	/// Catalogues a successful downloader output (a loadable file or an extracted directory).
	void catalogueDownloadedPath( const QString & path, const QString & source, const QStringList & collections );

	/// Catalogues loadable files below an extracted directory with a bounded traversal.
	void catalogueExtractedDir( const QString & dirPath, const QString & source, const QStringList & collections );

	/// Catalogues a Cacowards archive published by CacowardsTab, preserving its source metadata.
	void catalogueCacowardsArchive( const QString & archivePath, int archiveId,
	                                const QString & title, const QString & author, bool verified );

	/// Reports a local-library problem in the shared downloader log and in the application log.
	void reportLibraryError( const QString & message );
	void appendToDownloaderLog( const QString & message );

	/// Revalidates a path handed over by the library dialog and appends it to the selected preset.
	/** Uses the same append path as modAdd().  It never replaces or reorders existing mods, and never changes
	  * the preset selection. */
	void addLocalFileToSelectedPreset( const QString & path );

	QString createNewDMB();
	QStringList addExistingDMB();
	DMBEditor::Result editDMB( QString filePath );

	void openCurrentEngineDataDir();
	void cloneCurrentEngineConfigFile();

	void exportPresetToScript();
	void exportPresetToShortcut();
	//void importPresetFromScript();

	void autoselectItems();

	void updateAlternativePath( QLineEdit * altPathLine );

	void updateListsFromDirs();
	void updateIWADsFromDir();
	void resetMapDirModelAndView();
	void updateConfigFilesFromDir();
	void updateSaveFilesFromDir();
	void updateSavePreview();
	void updateDemoFilesFromDir();
	void updateMapNamesFromSelectedFiles();
	void selectStartingMapFromSelectedFiles();
	void updateCompatModes();

	void moveEnvVarToKeepTableSorted( QTableWidget * table, EnvVars * envVars, int rowIdx );

	void togglePresetSubWidgets( const Preset * selectedPreset );
	void clearPresetSubWidgets();

	void toggleAndClearEngineDependentWidgets( const EngineInfo * selectedEngine );

	void toggleLaunchModeSubwidgets( LaunchMode mode );
	void toggleSkillSubwidgets( LaunchMode mode );
	void toggleOptionsSubwidgets( LaunchMode mode );

	struct LaunchCommandOptions
	{
		/// The currently selected engine.
		/** The command cannot be generated without one. */
		const EngineInfo & selectedEngine;

		/// Path style to be used for the engine executable.
		PathStyle exePathStyle;

		// Path style for the arguments is determined case by case.

		/// Working directory of the process that will run the command.
		/** This determines the relative path of the engine executable in the command. */
		const QString & runnersWorkingDir;

		/// Surround each path in the command with quotes.
		/** Required for displaying the command or saving it to a script file. */
		bool quotePaths;

		/// Verify that each path in the command is valid and leads to the correct entry type (file or directory).
		/** If invalid path is found, display a message box with an error description. */
		bool verifyPaths;
	};
	os::ShellCommand generateLaunchCommand( LaunchCommandOptions cmdOpts );

	void updateLaunchCommand();
	void executeLaunchCommand();
	bool makeSureDirExists( const QString & dirPath, QLineEdit * lineEdit = nullptr );
	int askForExtraPermissions( const EngineInfo & selectedEngine, const QStringList & permissions );

	// Detached game-session integration. The launcher starts this executable as a
	// hidden --run-game-session helper (see GameSession.hpp) and observes the
	// session through its status document instead of a shell log. The attribution
	// receipt written before the spawn (GameSessionReceipt.hpp) is the durable
	// input to completion accounting and startup reconciliation.
	void startDetachedGameSession( const QString & executable, const QStringList & arguments,
	                               const QString & workingDir, const EnvVars & envVars );
	void pollDetachedGameSession();
	void showDetachedSessionDiagnostic( const GameSession::Status & status );
	void onDetachedGameSessionTerminal( const GameSession::Status & status );
	void endDetachedGameSession();
	static bool isProcessAlive( qint64 pid );

	/// One launch's frozen play-attribution target, captured while the launch selection is current.
	/** The output window is non-modal, so the user can change the selection before the process
	  * finishes. Capturing both ids at launch keeps the credit tied to what was actually started. */
	struct PlayAttribution
	{
		QString sessionId;  ///< UUID of this launch, used as the idempotency receipt
		QString recordId;   ///< LocalLibrary record to credit, empty when nothing could be resolved
	};

	/// Persists the frozen attribution into a fresh session directory before the helper starts.
	bool writeDetachedAttributionSidecar( const QString & sessionDir, const PlayAttribution & attribution );

	/// Reads and validates the attribution receipt of a session directory.
	bool readDetachedAttributionSidecar( const QString & sessionDir, PlayAttribution & attribution ) const;

	/// True only for a real, private session directory directly under appDataDir.
	/** Rejects symlinks, other users' directories, non-0700 modes and paths outside the
	  * "game-session-" namespace, so cleanup can never touch an unrelated directory. */
	bool isSafeDetachedSessionDir( const QString & sessionDir ) const;

	/// Removes only the exact known artifacts of a validated session directory, then the empty directory.
	void cleanDetachedSessionArtifacts( const QString & sessionDir );

	/// Credits a terminal session at most once from its receipt, or deliberately drops a non-counted one.
	/** A failed library write keeps the receipt and terminal status in place for a later
	  * startup reconciliation instead of deleting an unpaid history entry. */
	void finalizeDetachedSession( const QString & sessionDir, const GameSession::Status & status );

	/// Bounded startup pass over terminal detached sessions left behind by an earlier launcher run.
	void reconcileDetachedSessions();

	// Non-modal engine output window. The dialog owns the child process, so MainWindow
	// tracks it only to guard shutdown and to release the launch guard on completion.
	void startEngineOutputWindow( const QString & executable, const QStringList & arguments,
	                              const QString & workingDir, const EnvVars & envVars );
	void releaseLaunchGuard();
	void onEngineProcessStarted();  ///< started hook for future playtime attribution

	/// Resolves the single library record that the current launch selection should credit.
	/** Returns an empty string unless exactly one distinct effective content file is used and is
	  * catalogued, or - when there are no map packs or mods at all - the IWAD is catalogued.
	  * Multiple distinct content files, a custom argument entry in the mod list, and any global or
	  * preset custom argument string all disable attribution: those are opaque and may inject or
	  * replace content files, so crediting a catalogued file would be a guess. */
	QString resolvePlayRecordId() const;

	/// Records a countable outcome exactly once, reporting any write failure through the library error path.
	void recordPlayedOutcome( const PlayAttribution & attribution, const ProcessOutcome & outcome );
	void onEngineProcessCompleted( const ProcessOutcome & outcome, const PlayAttribution & attribution );

 private: // MainWindow-specific utils

	template< typename Func >
	void addShortcut( const QKeySequence & keys, const Func & shortcutAction );

	QStringList getSelectedMapPacks() const;

	template< typename Entry, typename Functor > void expandDMB( const QString & filePath, const Functor & loopBody ) const;
	template< typename Functor > void forEachSelectedMapPackWithExpandedDMBs( const Functor & loopBody ) const;
	template< typename Functor > void forEachCheckedModItemWithExpandedDMBs( const Functor & loopBody ) const;
	template< typename Functor > void forEachSelectedFileWithExpandedDMBs( const Functor & loopBody ) const;

	static QString getEngineDefaultConfigDir( const EngineInfo * selectedEngine );
	static QString getEngineDefaultSaveDir( const EngineInfo * selectedEngine, const IWAD * selectedIWAD );
	static QString getEngineDefaultDemoDir( const EngineInfo * selectedEngine );
	static QString getEngineDefaultScreenshotDir( const EngineInfo * selectedEngine );
	       QString getActiveConfigDir( const EngineInfo * selectedEngine, const QString & altConfigDirLineText ) const;
	       QString getActiveSaveDir( const EngineInfo * selectedEngine, const IWAD * selectedIWAD, const QString & altSaveDirLineText ) const;
	       QString getActiveDemoDir( const EngineInfo * selectedEngine, const QString & altDemoDirLineText ) const;
	       QString getActiveScreenshotDir( const EngineInfo * selectedEngine, const QString & altScreenshotDirLineText ) const;

	template< typename Functor > void forEachDirToBeAccessed( const Functor & loopBody ) const;
	QStringList getDirsToBeAccessed() const;

	static bool canContainMapNames( const QString & filePath );
	static bool canContainMapNames( const Mod & mod );
	static bool canAnyOfTheFilesContainMapNames( const QStringList & filePaths );
	static bool canAnyOfTheModsContainMapNames( const QList< IndexValue< Mod > > & mods );
	static bool canAnyOfTheModsContainMapNames( const PtrList<Mod> & mods, int row, int count );
	QStringList getUniqueMapNamesFromSelectedFiles() const;
	int getStartingMapIndexFromSelectedFiles() const;

	LaunchOptions & activeLaunchOptions();
	MultiplayerOptions & activeMultiplayerOptions();
	GameplayOptions & activeGameplayOptions();
	CompatibilityOptions & activeCompatOptions();
	VideoOptions & activeVideoOptions();
	AudioOptions & activeAudioOptions();

	static bool shouldEnableEngineDirBtn( const EngineInfo * selectedEngine );
	static bool shouldEnableConfigCmbBox( const EngineInfo * selectedEngine );
	static bool shouldEnableConfigCloneBtn( const EngineInfo * selectedEngine );
	static bool shouldEnableSkillSelector( LaunchMode mode );
	static bool shouldEnablePistolStart( LaunchMode mode, const EngineInfo * selectedEngine );
	static bool shouldEnableAllowCheats( LaunchMode mode, const EngineInfo * selectedEngine );
	static bool shouldEnableGameOptsBtn( LaunchMode mode, const EngineInfo * selectedEngine );
	static bool shouldEnableCompatOptsBtn( LaunchMode mode, const EngineInfo * selectedEngine );
	static bool shouldEnableCompatModeCmbBox( LaunchMode mode, const EngineInfo * selectedEngine );
	static bool shouldEnableMultiplayerGrpBox( const StorageSettings & storage, const Preset * selectedPreset, const EngineInfo * selectedEngine );
	static bool shouldEnableNetModeCmbBox( bool multEnabled, int multRole, const EngineInfo * selectedEngine );
	static bool shouldEnablePlayerCount( bool multEnabled, int multRole, const EngineInfo * selectedEngine );
	static bool shouldEnablePlayerCustomization( bool multEnabled, const EngineInfo * selectedEngine );
	static bool shouldEnableAltConfigDir( const EngineInfo * selectedEngine, bool usePresetName );
	static bool shouldEnableAltSaveDir( const EngineInfo * selectedEngine, bool usePresetName );
	static bool shouldEnableAltDemoDir( const EngineInfo * selectedEngine, bool usePresetName );
	static bool shouldEnableAltScreenshotDir( const EngineInfo * selectedEngine, bool usePresetName );

	LaunchMode getLaunchModeFromUI() const;

	void scheduleSavingOptions( bool storedOptionsModified = true );

 private: // internal members

	Ui::MainWindow * ui = nullptr;
	SearchPanel * presetSearchPanel = nullptr;
	IdgamesTab * idgamesTab = nullptr;
	CacowardsTab * cacowardsTab = nullptr;
	TopWadsTab * topWadsTab = nullptr;
	QCheckBox * downloaderLogChk_ = nullptr;      ///< shows/hides the shared download-tab log
	QPlainTextEdit * downloaderLogView_ = nullptr; ///< the single shared download-tab log window

	SavePreviewWidget * savePreview_ = nullptr;   ///< optional metadata/thumbnail panel for the selected .zds save

	// Optional DoomLauncher-inspired workspace layered over the original central widget. The original
	// widget is only reparented into the stack, so all of its state and child widgets stay intact.
	QWidget * classicWorkspace_ = nullptr;      ///< original tabbed central widget, owned by workspaceStack_
	QStackedWidget * workspaceStack_ = nullptr;
	LibraryWorkspace * libraryWorkspace_ = nullptr;
	QAction * classicViewAction_ = nullptr;
	QAction * libraryViewAction_ = nullptr;
	QKeySequence launchBtnShortcut_;            ///< original launch shortcut, disabled while the library is active
	bool libraryWorkspaceActive_ = false;

	// Library snapshot bookkeeping. The model revision is bumped on every preset-model change, even while the
	// library is hidden, so that entering the library can tell whether its snapshot is still current.
	quint64 presetModelRevision_ = 0;
	quint64 librarySnapshotRevision_ = 0;
	bool libraryRefreshScheduled_ = false;      ///< whether a coalesced refresh is already queued

	std::unique_ptr< LocalLibrary > localLibrary_;  ///< persistent library of downloaded/imported local files

	QAction * hideLabelAction = nullptr;
	QAction * refreshMapDirAction = nullptr;

	QAction * addCmdArgAction = nullptr;
	QAction * createNewDMBAction = nullptr;
	QAction * addExistingDMBAction = nullptr;
	QAction * uncheckAllModsAction = nullptr;

	QAction * resetPlayerColorAction = nullptr;

	bool windowAlreadyShown = false;  ///< whether the main window already appeared at least once
	uint tickCount = 0;

	std::unique_ptr< JsonDocumentCtx > parsedOptionsDoc;  ///< result of first phase of options loading, kept for the second phase
	bool optionsNeedUpdate = false;  ///< indicates that the user has made a change and the options file needs to be updated
	bool optionsCorrupted = false;   ///< true if there was a critical error during parsing of the options file, such content should not be saved

	bool disableSelectionCallbacks = false;   ///< flag that temporarily disables callbacks like selectEngine(), selectConfig(), selectIWAD()
	bool disableEnvVarsCallbacks = false;     ///< flag that temporarily disables environment variable callbacks when the list is manually messed with
	bool restoringOptionsInProgress = false;  ///< flag used to temporarily prevent storing selected values to a preset or global launch options
	bool restoringPresetInProgress = false;   ///< flag used to temporarily prevent storing selected values to a preset or global launch options
	bool restoringPresetFilesInProgress = false;   ///< flag used to temporarily prevent updating widgets that depend on files to be loaded
	bool suppressPresetSelectionRescue_ = false;   ///< whether the preset selection must not be auto-restored right now (bulk modification in progress)

	QString selectedPresetBeforeSearch;   ///< which preset was selected before the search results were displayed

	CompatModeStyle lastCompLvlStyle = CompatModeStyle::None;  ///< compat mode style of the engine that was selected the last time

	QStringList compatOptsCmdArgs;  ///< string with command line args created from compatibility options, cached so that it doesn't need to be regenerated on every command line update

	bool launchInProgress_ = false;  ///< guards against re-launching while the previous engine is still starting

	QPointer< ProcessOutputWindow > outputWindow_;  ///< active non-modal engine output window, if any

	// Detached game-session state. The launcher owns the session directory (a fresh
	// private QTemporaryDir under appDataDir) and polls the helper's status document.
	// The attribution receipt written before the spawn is credited on the terminal
	// status and reconciled at startup if this process did not survive the session.
	QTimer detachedStatusTimer_;
	QElapsedTimer detachedSessionClock_;
	QString detachedSessionDir_;
	qint64 detachedHelperPid_ = 0;
	bool detachedCloseOnRunningDone_ = false;

	UpdateChecker updateChecker;
	GamepadInput gamepadInput;  ///< bridges a connected gamepad to the UI as key events

 #if IS_WINDOWS
	SystemThemeWatcher systemThemeWatcher;
 #endif

	// data cached for faster re-use

	QDir appDataDir;   ///< directory where this application can store its data
	QString optionsFilePath;  ///< path to file with user options
	QString cacheFilePath;    ///< path to file with various cached file info

	struct ConfigFile;

	Preset * selectedPreset = nullptr;       ///< which preset from the presetModel is currently selected in its view
	EngineInfo * selectedEngine = nullptr;   ///< which engine from the engineModel is currently selected in its view
	ConfigFile * selectedConfig = nullptr;   ///< which config from the configModel is currently selected in its view
	IWAD * selectedIWAD = nullptr;           ///< which IWAD from the iwadModel is currently selected in its view
	QStringList selectedMapPacks;            ///< file paths of the map packs that are currently selected in their view

	PathRebaser altConfigDirRebaser;       ///< path convertor set up to rebase relative paths for the alternative config dir field
	PathRebaser altSaveDirRebaser;         ///< path convertor set up to rebase relative paths for the alternative save dir field
	PathRebaser altDemoDirRebaser;         ///< path convertor set up to rebase relative paths for the alternative demo dir field
	PathRebaser altScreenshotDirRebaser;   ///< path convertor set up to rebase relative paths for the alternative screenshot dir field

	QString activeConfigDir;       ///< directory where this launcher will search for config files in the current launcher state, maintains the path style of the engine's data dir
	QString activeSaveDir;         ///< directory where this launcher and selected engine will search for save files in the current launcher state, maintains the path style of the engine's data dir
	QString activeDemoDir;         ///< directory where the launcher and engine will search for demo files in the current launcher state, maintains the path style of the engine's data dir
	QString activeScreenshotDir;   ///< directory where this launcher will search for screenshot files in the current launcher state, maintains the path style of the engine's data dir

 private: // user data

	// We use model-view design pattern for several widgets, because it allows us to organize the data in a way we need,
	// and have the widget (frontend) automatically mirror the underlying data (backend) without syncing them manually.
	//
	// You can read more about it here: https://doc.qt.io/qt-5/model-view-programming.html#model-subclassing-reference

	EngineSettings engineSettings;    ///< engine-related preferences (value returned by SetupDialog)
	ReadOnlyDirectListModel< EngineInfo > engineModel;    ///< user-ordered list of engines (managed by SetupDialog)

	struct ConfigFile : public AModelItem
	{
		QString fileName;
		ConfigFile() {}
		explicit ConfigFile( const QString & fileName ) : fileName( fileName ) {}
		explicit ConfigFile( const QFileInfo & file ) : fileName( file.fileName() ) {}
		const QString & getID() const { return fileName; }
	};
	ReadOnlyDirectListModel< ConfigFile > configModel;    ///< list of config files found in pre-defined directory

	struct SaveFile : public AModelItem
	{
		QString fileName;
		SaveFile() {}
		explicit SaveFile( const QString & fileName ) : fileName( fileName ) {}
		explicit SaveFile( const QFileInfo & file ) : fileName( file.fileName() ) {}
		const QString & getID() const { return fileName; }
	};
	ReadOnlyDirectListModel< SaveFile > saveModel;    ///< list of save files found in pre-defined directory

	struct DemoFile : public AModelItem
	{
		QString fileName;
		DemoFile() {}
		explicit DemoFile( const QString & fileName ) : fileName( fileName ) {}
		explicit DemoFile( const QFileInfo & file ) : fileName( file.fileName() ) {}
		const QString & getID() const { return fileName; }
	};
	ReadOnlyDirectListModel< DemoFile > demoModel;    ///< list of demo files found in pre-defined directory

	IwadSettings iwadSettings;    ///< IWAD-related preferences (value returned by SetupDialog)
	ReadOnlyDirectListModel< IWAD > iwadModel;    ///< user-ordered list of iwads (managed by SetupDialog)

	MapSettings mapSettings;    ///< map-related preferences (value returned by SetupDialog)
	QFileSystemModel mapModel;  ///< model representing a directory with map files

	ModSettings modSettings;    ///< mod-related preferences (value returned by SetupDialog)
	EditableDirectListModel< Mod > modModel;

	EditableFilteredListModel< Preset > presetModel;    ///< user-made presets, when one is selected from the list view, it applies its stored options to the other widgets

	LaunchOptions launchOpts;
	MultiplayerOptions multOpts;
	GameplayOptions gameOpts;
	CompatibilityOptions compatOpts;
	VideoOptions videoOpts;
	AudioOptions audioOpts;
	GlobalOptions globalOpts;

	LauncherSettings settings;
	AppearanceSettings appearance;
	UIState uiState;

};


#endif // MAIN_WINDOW_INCLUDED
