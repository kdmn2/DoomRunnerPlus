//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      Jan Broz (Youda008)
// Description: logic of the main window, including all its tabs
//======================================================================================================================

#include "MainWindow.hpp"
#include "ui_MainWindow.h"

#include "Dialogs/AboutDialog.hpp"
#include "Dialogs/SetupDialog.hpp"
#include "Dialogs/OptionsStorageDialog.hpp"
#include "Dialogs/WADDescViewer.hpp"
#include "Dialogs/DMBEditor.hpp"
#include "Dialogs/NewConfigDialog.hpp"
#include "Dialogs/GameOptsDialog.hpp"
#include "Dialogs/CompatOptsDialog.hpp"
#include "Dialogs/ProcessOutputWindow.hpp"
#include <QColorDialog>
#include <QGuiApplication>
#include <QScreen>

#include "AppVersion.hpp"  // window title
#include "OptionsSerializer.hpp"
#include "UpdateChecker.hpp"
#include "Themes.hpp"
#include "GamepadInput.hpp"
#include "GameSession.hpp"  // detached game-session helper and status document
#include "GameSessionReceipt.hpp"  // durable per-launch attribution receipt
#include "EngineTraits.hpp"
#include "DoomFiles.hpp"
#include "IdgamesTab.hpp"
#include "CacowardsTab.hpp"
#include "TopWadsTab.hpp"
#include "LocalLibrary.hpp"
#include "LocalLibraryDialog.hpp"
#include "Widgets/SavePreviewWidget.hpp"
#include "Widgets/LibraryWorkspace.hpp"

#include <QActionGroup>
#include <QMenu>
#include <QStackedWidget>
#include <QTabWidget>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QCheckBox>
#include <QDateTime>
#include <QUuid>
#include <QVBoxLayout>
#include <QHBoxLayout>

#include "Utils/LangUtils.hpp"
#include "Utils/ContainerUtils.hpp"
#include "Utils/StringUtils.hpp"
#include "Utils/FileSystemUtils.hpp"
#include "Utils/PathCheckUtils.hpp"
#include "Utils/OSUtils.hpp"
#include "Utils/ExeReader.hpp"
#include "Utils/WADReader.hpp"
#include "Utils/Pk3Reader.hpp"
#include "Utils/DoomModBundles.hpp"
#include "Utils/WidgetUtils.hpp"
#include "Utils/MiscUtils.hpp"  // areScreenCoordinatesValid, makeFileFilter, splitCommandLineArguments
#include "Utils/ErrorHandling.hpp"
#include "Utils/SteamUtils.hpp"

#include <QStringBuilder>
#include <QTextStream>  // exportPresetToScript, loadMonitorInfo
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStandardPaths>
#include <QMessageBox>
#include <QInputDialog>
#include <QShortcut>
#include <QAction>
#include <QTemporaryDir>
#include <QTimer>
#include <QProcess>  // startDetached

#ifdef Q_OS_UNIX
# include <cerrno>
# include <csignal>
# include <sys/stat.h>
# include <unistd.h>
#endif


//======================================================================================================================

static const char defaultOptionsFileName [] = "options.json";
static const char defaultCacheFileName [] = "file_info_cache.json";
static const char defaultCacowardsFileName [] = "cacowards.json";
static const char defaultTopWadsFileName [] = "top_wads.json";

enum EnvVarsColumn
{
	VarName = 0,
	VarValue = 1,
};

// Bounds for cataloguing the contents of an extracted download directory.  The scan only looks below the
// directory reported by the downloader, does not follow symlinks and stops after a fixed number of entries.
static constexpr int maxLibraryScanDepth = 6;
static constexpr int maxLibraryScanEntries = 200;

static bool isArchiveFileSuffix( const QString & suffix )
{
	const QString lower = suffix.toLower();
	return lower == "zip" || lower == "7z" || lower == "pk7";
}

static bool isLoadableModFile( const QFileInfo & file )
{
	const QString suffix = file.suffix().toLower();
	return doom::getModSuffixes().contains( suffix ) && !isArchiveFileSuffix( suffix );
}

static bool isPathInside( const QString & rootKey, const QString & pathKey )
{
	if (rootKey.isEmpty() || pathKey.isEmpty())
		return false;
	if (pathKey == rootKey)
		return true;

	const QString prefix = rootKey.endsWith( '/' ) ? rootKey : rootKey + '/';
	return pathKey.startsWith( prefix );
}

/// Appends loadable files below dirPath to out, without leaving the extracted output directory.
static void collectLoadableFilesBounded(
	const QString & dirPath, const QString & rootKey, int depth, int & remaining, QStringList & out
){
	if (remaining <= 0 || depth > maxLibraryScanDepth)
		return;

	const QDir dir( dirPath );
	const QFileInfoList entries = dir.entryInfoList(
		QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name
	);
	for (const QFileInfo & entry : entries)
	{
		if (remaining <= 0)
			return;

		--remaining;

		// NoSymLinks already filters these, but keep the explicit check so a platform with different
		// filter semantics cannot make the traversal leave the output directory.
		if (entry.isSymLink())
			continue;

		if (entry.isDir())
		{
			collectLoadableFilesBounded( entry.absoluteFilePath(), rootKey, depth + 1, remaining, out );
			continue;
		}
		if (!entry.isFile())
			continue;

		const QString key = LocalLibrary::pathKey( entry.absoluteFilePath() );
		if (!isPathInside( rootKey, key ))
			continue;
		if (isLoadableModFile( entry ))
			out.append( entry.absoluteFilePath() );
	}
}


//======================================================================================================================
// MainWindow-specific utils

template< typename Func >
void MainWindow::addShortcut( const QKeySequence & keys, const Func & shortcutAction )
{
	QShortcut * shortcut = new QShortcut( keys, this );
	connect( shortcut, &QShortcut::activated, this, shortcutAction );
}

// selected items

QStringList MainWindow::getSelectedMapPacks() const
{
	QStringList selectedMapPacks;

	// clicking on an item in QTreeView with QFileSystemModel selects all elements (columns) of a row,
	// but we only care about the first one
	const auto selectedRows = wdg::getSelectedRows( ui->mapDirView );

	// extract the file paths
	selectedMapPacks.reserve( selectedRows.size() );
	for (const QModelIndex & index : selectedRows)
	{
		QString modelPath = mapModel.filePath( index );
		modelPath = pathConvertor.convertPath( modelPath );
		selectedMapPacks.append( std::move( modelPath ) );
	}

	return selectedMapPacks;
}

// Executes the loopBody functor for every file path in that pack. Sub-packs are expanded recursively.
template< typename Entry, typename Functor >
void MainWindow::expandDMB( const QString & filePath, const Functor & loopBody ) const
{
	const std::optional< QStringList > entries = dmb::getEntries( filePath );
	if (!entries)
	{
		// This is called everytime the launch command is re-generated, so we don't want to pop up a message box here,
		// because that would be annoying. However by calling the loopBody on the un-expanded bundle file
		// we can let the PathChecker decide whether to show an error or not.
		// The detailed error message about what went wrong is logged to errors.txt.
		loopBody( Entry( filePath ) );
		return;
	}

	for (const QString & path : *entries)
	{
		if (fs::getFileSuffix( path ) == dmb::fileSuffix)
		{
			expandDMB< Entry >( path, loopBody );
		}
		else
		{
			loopBody( Entry( path ) );
		}
	}
}

// Iterates over a list of selected map files where each Doom Mod Bundle (.dmb) is fully expanded.
template< typename Functor >
void MainWindow::forEachSelectedMapPackWithExpandedDMBs( const Functor & loopBody ) const
{
	for (const QString & mapFilePath : selectedMapPacks)
	{
		if (fs::getFileSuffix( mapFilePath ) == dmb::fileSuffix)
		{
			expandDMB< QString >( mapFilePath, loopBody );
		}
		else
		{
			loopBody( mapFilePath );
		}
	}
}

// Iterates over a list of checked mod list items where each Doom Mod Bundle (.dmb) is fully expanded.
template< typename Functor >
void MainWindow::forEachCheckedModItemWithExpandedDMBs( const Functor & loopBody ) const
{
	for (const Mod & mod : modModel)
	{
		if (!mod.isSeparator && mod.checked)
		{
			if (fs::getFileSuffix( mod.path ) == dmb::fileSuffix)
			{
				expandDMB< Mod >( mod.path, loopBody );
			}
			else
			{
				loopBody( mod );
			}
		}
	}
}

// Iterates over all files selected to be loaded, including an IWAD, map packs and checked mod files.
template< typename Functor >
void MainWindow::forEachSelectedFileWithExpandedDMBs( const Functor & loopBody ) const
{
	if (selectedIWAD)
	{
		loopBody( selectedIWAD->path );
	}

	forEachSelectedMapPackWithExpandedDMBs( loopBody );

	forEachCheckedModItemWithExpandedDMBs( [ &loopBody ]( const Mod & mod )
	{
		if (!mod.isCmdArg)
		{
			loopBody( mod.path );
		}
	});
}

// paths of data dirs

// Returns config dir configured for the current engine, or empty string if engine is not selected.
// Used for searching config files.
QString MainWindow::getEngineDefaultConfigDir( const EngineInfo * selectedEngine )
{
	return selectedEngine ? selectedEngine->configDir : emptyString;
}

// Returns save dir configured for the current engine, or empty string if engine is not selected.
// Used for searching save files.
QString MainWindow::getEngineDefaultSaveDir( const EngineInfo * selectedEngine, const IWAD * selectedIWAD )
{
	if (selectedEngine)
	{
		if (selectedEngine->saveDirDependsOnIWAD() && selectedIWAD)
			return selectedEngine->getDefaultSaveDir( selectedIWAD->path );
		else
			return selectedEngine->getDefaultSaveDir();
	}
	return emptyString;
}

// Returns default demo dir for the current engine, or empty string if engine is not selected.
// Used for searching demo files.
QString MainWindow::getEngineDefaultDemoDir( const EngineInfo * selectedEngine )
{
	if (selectedEngine)
	{
		return selectedEngine->getDefaultDemoDir();
	}
	return emptyString;
}

// Returns screenshot dir typical for the current engine, or empty string if engine is not selected.
// Currently unused.
QString MainWindow::getEngineDefaultScreenshotDir( const EngineInfo * selectedEngine )
{
	return selectedEngine ? selectedEngine->getDefaultScreenshotDir() : emptyString;
}

// Returns what path style should be used in the final command when specifying custom data directory (e.g. -savedir)
static PathStyle getPreferableAltDirPathStyle( const PathRebaser & altDirRebaser, const QString & altDirLineText )
{
	PathStyle rebaserPathStyle = altDirRebaser.requiredPathStyle() ? *altDirRebaser.requiredPathStyle() : defaultPathStyle;
	PathStyle altDirPathStyle = fs::getPathStyle( altDirLineText );

	// absolute data dir + absolute dir override -> absolute command line argument   (the only reasonable option)
	// absolute data dir + relative dir override -> absolute command line argument   (relative wouldn't be intuitive)
	// relative data dir + absolute dir override -> absolute command line argument   (relative wouldn't be intuitive)
	// relative data dir + relative dir override -> relative command line argument   (the only reasonable option)
	return (rebaserPathStyle.isAbsolute() || altDirPathStyle.isAbsolute()) ? PathStyle::Absolute : PathStyle::Relative;
}

// Returns the directory where this launcher will search for config files in the current launcher state.
// The path style is determined by getPreferableAltDirPathStyle().
QString MainWindow::getActiveConfigDir( const EngineInfo * selectedEngine, const QString & altConfigDirLineText ) const
{
	if (!altConfigDirLineText.isEmpty())
	{
		// the path in altConfigDirLine is relative to the engine's config dir by convention, need to rebase it to the current working dir
		return altConfigDirRebaser.rebaseBackAndConvert(
			altConfigDirLineText, getPreferableAltDirPathStyle( altConfigDirRebaser, altConfigDirLineText )
		);
	}
	else
	{
		return getEngineDefaultConfigDir( selectedEngine );
	}
}

// Returns the directory where this launcher and selected engine will search for save files in the current launcher state.
// The path style is determined by getPreferableAltDirPathStyle().
QString MainWindow::getActiveSaveDir(
	const EngineInfo * selectedEngine, const IWAD * selectedIWAD, const QString & altSaveDirLineText
) const
{
	if (!altSaveDirLineText.isEmpty())
	{
		// the path in altSaveDirLine is relative to the engine's data dir by convention, need to rebase it to the current working dir
		return altSaveDirRebaser.rebaseBackAndConvert(
			altSaveDirLineText, getPreferableAltDirPathStyle( altSaveDirRebaser, altSaveDirLineText )
		);
	}
	else
	{
		return getEngineDefaultSaveDir( selectedEngine, selectedIWAD );
	}
}

// Returns the directory where this launcher and selected engine will search for demo files in the current launcher state.
// The path style is determined by getPreferableAltDirPathStyle().
QString MainWindow::getActiveDemoDir( const EngineInfo * selectedEngine, const QString & altDemoDirLineText ) const
{
	if (!altDemoDirLineText.isEmpty())
	{
		// the path in altDemoDirLine is relative to the engine's data dir by convention, need to rebase it to the current working dir
		return altDemoDirRebaser.rebaseBackAndConvert(
			altDemoDirLineText, getPreferableAltDirPathStyle( altDemoDirRebaser, altDemoDirLineText )
		);
	}
	else
	{
		return getEngineDefaultDemoDir( selectedEngine );
	}
}

// Returns the directory where the engine will save screenshots under the current launcher options.
// The path style is determined by getPreferableAltDirPathStyle().
QString MainWindow::getActiveScreenshotDir( const EngineInfo * selectedEngine, const QString & altScreenshotDirLineText ) const
{
	if (!altScreenshotDirLineText.isEmpty())
	{
		// the path in altScreenshotDirLine is relative to the engine's data dir by convention, need to rebase it to the current working dir
		return altScreenshotDirRebaser.rebaseBackAndConvert(
			altScreenshotDirLineText, getPreferableAltDirPathStyle( altScreenshotDirRebaser, altScreenshotDirLineText )
		);
	}
	else
	{
		return getEngineDefaultScreenshotDir( selectedEngine );
	}
}

// Iterates over all directories which the engine will need to access (either for reading or writing).
// Required for supporting sandbox environments like Snap or Flatpak
template< typename Functor >
void MainWindow::forEachDirToBeAccessed( const Functor & loopBody ) const
{
	if (!selectedEngine)
	{
		return;
	}

	// dir of IWAD
	if (selectedIWAD && !selectedIWAD->path.isEmpty())
	{
		loopBody( fs::getParentDir( selectedIWAD->path ) );
	}

	// dir of map files
	if (wdg::isSomethingSelected( ui->mapDirView ) && !mapSettings.dir.isEmpty())
	{
		loopBody( mapSettings.dir );  // all map files will always be inside the configured map dir
	}

	// dirs of mod files
	for (const Mod & mod : modModel)
	{
		if (!mod.isSeparator && mod.checked && !mod.path.isEmpty())
			loopBody( fs::getParentDir( mod.path ) );
	}

	// dir of engine data files
	const QString & dataDir = selectedEngine->dataDir;
	if (!dataDir.isEmpty())
	{
		loopBody( dataDir );
	}

	// dir of engine config files
	if (!activeConfigDir.isEmpty())
	{
		loopBody( activeConfigDir );
	}

	// dir of saves files (in all launch modes the save file either needs to be read or written to)
	if (!activeSaveDir.isEmpty())
	{
		loopBody( activeSaveDir );
	}

	// dir of demo files
	LaunchMode launchMode = getLaunchModeFromUI();
	if (launchMode == RecordDemo || launchMode == ReplayDemo || launchMode == ResumeDemo)
	{
		if (!activeDemoDir.isEmpty())
		{
			loopBody( activeDemoDir );
		}
	}

	// dir of screenshots
	// Add it in every case, because the user may want to save a screenshot anytime.
	if (!activeScreenshotDir.isEmpty())
	{
		loopBody( activeScreenshotDir );
	}
}

// Gets directories (unique absolute paths) which the engine will need to access (either for reading or writing).
QStringList MainWindow::getDirsToBeAccessed() const
{
	QSet< QString > normDirPaths;  // de-duplicate the paths

	forEachDirToBeAccessed( [&]( const QString & dir )
	{
		// don't add if any of the parent directories are already there
		bool parentDirAlreadyPresent = false;
		fs::forEachParentDir( dir, [&]( const QString & parentDir )
		{
			if (normDirPaths.contains( parentDir ))
			{
				parentDirAlreadyPresent = true;
			}
		});

		if (!parentDirAlreadyPresent)
		{
			// insert the paths in a normalized form to deduplicate equivalent paths written in a different way
			normDirPaths.insert( fs::getNormalizedPath( dir ) );
		}
	});

	return QStringList( normDirPaths.begin(), normDirPaths.end() );
}

// map names extraction

bool MainWindow::canContainMapNames( const QString & filePath )
{
	QFileInfo fileInfo( filePath );
	return !filePath.isEmpty() && fileInfo.isFile() && (doom::isWAD( fileInfo ) || doom::isZip( fileInfo ));
}

bool MainWindow::canContainMapNames( const Mod & mod )
{
	return !mod.isSeparator && !mod.isCmdArg && canContainMapNames( mod.path );
}

bool MainWindow::canAnyOfTheFilesContainMapNames( const QStringList & filePaths )
{
	return containsSuch( filePaths, []( const QString & filePath ) { return canContainMapNames( filePath ); } );
}

bool MainWindow::canAnyOfTheModsContainMapNames( const QList< IndexValue< Mod > > & mods )
{
	return containsSuch( mods, []( const auto & mod ) { return canContainMapNames( mod.value ); } );
}

bool MainWindow::canAnyOfTheModsContainMapNames( const PtrList<Mod> & mods, int row, int count )
{
	for (int idx = row; idx < row + count; idx++)
		if (canContainMapNames( mods[ idx ] ))
			return true;
	return false;
}

QStringList MainWindow::getUniqueMapNamesFromSelectedFiles() const
{
	QMap< QString, int > uniqueMapNames;  // we cannot use QSet because that one is unordered and we need to retain order

	forEachSelectedFileWithExpandedDMBs( [ &uniqueMapNames ]( const QString & filePath )
	{
		QFileInfo fileInfo( filePath );

		if (filePath.isEmpty() || !fileInfo.isFile())
			return;

		doom::MapInfo mapInfo;

		// TODO: support extracted dirs
		if (doom::isWAD( fileInfo ))
		{
			const doom::UncertainWadInfo & wadInfo = g_cachedWadInfo.getFileInfo( filePath );
			if (wadInfo.status != ReadStatus::Success)
				return;
			mapInfo = std::move( wadInfo.mapInfo );
		}
		else if (doom::isZip( fileInfo ))
		{
			const doom::UncertainPk3Info & pk3Info = g_cachedPk3Info.getFileInfo( filePath );
			if (pk3Info.status != ReadStatus::Success)
				return;
			mapInfo = std::move( pk3Info.mapInfo );
		}
		else
		{
			return;  // cannot read map names from this file type
		}

		for (const QString & mapName : as_const( mapInfo.mapNames ))
		{
			uniqueMapNames.insert( mapName.toUpper(), 0 );  // the 0 doesn't matter
		}
	});

	return uniqueMapNames.keys();
}

int MainWindow::getStartingMapIndexFromSelectedFiles() const
{
	int finalStartingMapIdx = -1;

	forEachSelectedFileWithExpandedDMBs( [ this, &finalStartingMapIdx ]( const QString & filePath )
	{
		QFileInfo fileInfo( filePath );

		if (filePath.isEmpty() || !fileInfo.isFile() || !doom::isWAD( fileInfo ))
			return;

		QString startingMap = doom::getStartingMap( filePath );

		if (!startingMap.isEmpty())
		{
			int startingMapIdx = ui->mapCmbBox->findText( startingMap );
			if (startingMapIdx >= 0)
			{
				// Overwrite the previous starting map if it already exists, use the last one available.
				// This corresponds with the fact that WADs loaded later overwrite the maps in the WADs loaded earlier.
				finalStartingMapIdx = startingMapIdx;
			}
		}
	});

	return finalStartingMapIdx;
}

// internal options storage

LaunchOptions & MainWindow::activeLaunchOptions()
{
	if (settings.launchOptsStorage == StoreToPreset && selectedPreset)
	{
		return selectedPreset->launchOpts;
	}

	// We always have to save somewhere, because generateLaunchCommand() might read stored values from it.
	// In case the optsStorage == DontStore, we will just skip serializing it to JSON.
	return launchOpts;
}

MultiplayerOptions & MainWindow::activeMultiplayerOptions()
{
	if (settings.launchOptsStorage == StoreToPreset && selectedPreset)
	{
		return selectedPreset->multOpts;
	}

	// We always have to save somewhere, because generateLaunchCommand() might read stored values from it.
	// In case the optsStorage == DontStore, we will just skip serializing it to JSON.
	return multOpts;
}

GameplayOptions & MainWindow::activeGameplayOptions()
{
	if (settings.gameOptsStorage == StoreToPreset && selectedPreset)
	{
		return selectedPreset->gameOpts;
	}

	// We always have to save somewhere, because generateLaunchCommand() might read stored values from it.
	// In case the optsStorage == DontStore, we will just skip serializing it to JSON.
	return gameOpts;
}

CompatibilityOptions & MainWindow::activeCompatOptions()
{
	if (settings.compatOptsStorage == StoreToPreset && selectedPreset)
	{
		return selectedPreset->compatOpts;
	}

	// We always have to save somewhere, because generateLaunchCommand() might read stored values from it.
	// In case the optsStorage == DontStore, we will just skip serializing it to JSON.
	return compatOpts;
}

VideoOptions & MainWindow::activeVideoOptions()
{
	if (settings.videoOptsStorage == StoreToPreset && selectedPreset)
	{
		return selectedPreset->videoOpts;
	}

	// We always have to save somewhere, because generateLaunchCommand() might read stored values from it.
	// In case the optsStorage == DontStore, we will just skip serializing it to JSON.
	return videoOpts;
}

AudioOptions & MainWindow::activeAudioOptions()
{
	if (settings.audioOptsStorage == StoreToPreset && selectedPreset)
	{
		return selectedPreset->audioOpts;
	}

	// We always have to save somewhere, because generateLaunchCommand() might read stored values from it.
	// In case the optsStorage == DontStore, we will just skip serializing it to JSON.
	return audioOpts;
}

/// Stores value to a preset if it's selected.
#define STORE_TO_CURRENT_PRESET( presetMember, value ) [&]()\
{\
	bool valueChanged = false; \
	if (selectedPreset) \
	{\
		valueChanged = (*selectedPreset)presetMember != (value); \
		(*selectedPreset)presetMember = (value); \
	}\
	return valueChanged; \
}()

/// Stores value to a preset if it's selected and if it's safe to do.
#define STORE_TO_CURRENT_PRESET_IF_SAFE( presetMember, value ) [&]()\
{\
	bool valueChanged = false; \
	/* Only store the value to the preset if we are not restoring from it, */ \
	/* otherwise we would overwrite a stored value we want to restore later. */ \
	if (!restoringPresetInProgress) \
	{\
		if (selectedPreset) \
		{\
			valueChanged = (*selectedPreset)presetMember != (value); \
			(*selectedPreset)presetMember = (value); \
		}\
	}\
	return valueChanged; \
}()

/// Stores value to a global storage if it's safe to do.
#define STORE_TO_GLOBAL_STORAGE_IF_SAFE( globalMember, value ) [&]()\
{\
	bool valueChanged = false; \
	/* Only store the value to the global options if we are not restoring from it, */ \
	/* otherwise we would overwrite a stored value we want to restore later. */ \
	if (!restoringOptionsInProgress) \
	{\
		valueChanged = (globalMember != (value)); \
		globalMember = (value); \
	}\
	return valueChanged; \
}()

/// Stores value to a dynamically selected storage if it's possible and if it's safe to do.
#define STORE_TO_DYNAMIC_STORAGE_IF_SAFE( storageSetting, activeStorage, structMember, value ) [&]()\
{\
	bool valueChanged = false; \
	/* Only store the value to the global options or preset if we are not restoring from the same location, */ \
	/* otherwise we would overwrite a stored value we want to restore later. */ \
	bool preventSaving = (storageSetting == StoreGlobally && restoringOptionsInProgress) \
	                  || (storageSetting == StoreToPreset && restoringPresetInProgress); \
	if (!preventSaving) \
	{\
		valueChanged = (activeStorage)structMember != (value); \
		(activeStorage)structMember = (value); \
	}\
	return valueChanged; \
}()

#define STORE_LAUNCH_OPTION( structMember, value ) \
	STORE_TO_DYNAMIC_STORAGE_IF_SAFE( settings.launchOptsStorage, activeLaunchOptions(), structMember, value )

#define STORE_MULT_OPTION( structMember, value ) \
	STORE_TO_DYNAMIC_STORAGE_IF_SAFE( settings.launchOptsStorage, activeMultiplayerOptions(), structMember, value )

#define STORE_GAMEPLAY_OPTION( structMember, value ) \
	STORE_TO_DYNAMIC_STORAGE_IF_SAFE( settings.gameOptsStorage, activeGameplayOptions(), structMember, value )

#define STORE_COMPAT_OPTION( structMember, value ) \
	STORE_TO_DYNAMIC_STORAGE_IF_SAFE( settings.compatOptsStorage, activeCompatOptions(), structMember, value )

#define STORE_ALT_PATH( structMember, value ) \
	STORE_TO_CURRENT_PRESET_IF_SAFE( .altPaths structMember, value )

#define STORE_VIDEO_OPTION( structMember, value ) \
	STORE_TO_DYNAMIC_STORAGE_IF_SAFE( settings.videoOptsStorage, activeVideoOptions(), structMember, value )

#define STORE_AUDIO_OPTION( structMember, value ) \
	STORE_TO_DYNAMIC_STORAGE_IF_SAFE( settings.audioOptsStorage, activeAudioOptions(), structMember, value )

#define STORE_PRESET_OPTION( structMember, value ) \
	STORE_TO_CURRENT_PRESET_IF_SAFE( structMember, value )

#define STORE_GLOBAL_OPTION( structMember, value ) \
	STORE_TO_GLOBAL_STORAGE_IF_SAFE( (globalOpts)structMember, value )

// conditions for enabling widgets

bool MainWindow::shouldEnableEngineDirBtn( const EngineInfo * selectedEngine )
{
	return selectedEngine && !selectedEngine->dataDir.isEmpty();
}

bool MainWindow::shouldEnableConfigCmbBox( const EngineInfo * selectedEngine )
{
	return selectedEngine != nullptr;
}

bool MainWindow::shouldEnableConfigCloneBtn( const EngineInfo * selectedEngine )
{
	return selectedEngine != nullptr;
}

static bool isDirectLaunch( LaunchMode mode )
{
	return mode == LaunchMap || mode == RecordDemo;
}

bool MainWindow::shouldEnableSkillSelector( LaunchMode mode )
{
	return isDirectLaunch( mode );
}

bool MainWindow::shouldEnablePistolStart( LaunchMode mode, const EngineInfo * selectedEngine )
{
	return (isDirectLaunch( mode ) || mode == Default)
	    && (selectedEngine && selectedEngine->pistolStartOption() != nullptr);
}

bool MainWindow::shouldEnableAllowCheats( LaunchMode mode, const EngineInfo * selectedEngine )
{
    return (isDirectLaunch( mode ) || mode == Default)
	    && (selectedEngine && !selectedEngine->allowCheatsArgs().isEmpty());
}

bool MainWindow::shouldEnableGameOptsBtn( LaunchMode mode, const EngineInfo * selectedEngine )
{
	return (isDirectLaunch( mode ) || mode == Default)
	    && (selectedEngine && selectedEngine->hasDetailedGameOptions());
}

bool MainWindow::shouldEnableCompatOptsBtn( LaunchMode mode, const EngineInfo * selectedEngine )
{
	return (isDirectLaunch( mode ) || mode == Default)
	    && (selectedEngine && selectedEngine->hasDetailedCompatOptions());
}

bool MainWindow::shouldEnableCompatModeCmbBox( LaunchMode mode, const EngineInfo * selectedEngine )
{
	return (isDirectLaunch( mode ) || mode == Default)
	    && (selectedEngine && selectedEngine->compatModeStyle() != CompatModeStyle::None);
}

bool MainWindow::shouldEnableMultiplayerGrpBox(
	const StorageSettings & storage, const Preset * selectedPreset, const EngineInfo * selectedEngine
){
	return (selectedPreset || storage.gameOptsStorage != StoreToPreset)
	    && (selectedEngine && selectedEngine->hasMultiplayer());
}

bool MainWindow::shouldEnableNetModeCmbBox( bool multEnabled, int multRole, const EngineInfo * selectedEngine )
{
	return multEnabled && multRole == Server && selectedEngine && selectedEngine->hasNetMode();
}

bool MainWindow::shouldEnablePlayerCount( bool multEnabled, int multRole, const EngineInfo * selectedEngine )
{
	return multEnabled && multRole == Server && selectedEngine && selectedEngine->multPlayerCountParam();
}

bool MainWindow::shouldEnablePlayerCustomization( bool multEnabled, const EngineInfo * selectedEngine )
{
	return multEnabled && selectedEngine && selectedEngine->hasPlayerCustomization();
}

bool MainWindow::shouldEnableAltConfigDir( const EngineInfo * selectedEngine, bool usePresetName )
{
	return !usePresetName && selectedEngine;
}

bool MainWindow::shouldEnableAltSaveDir( const EngineInfo * selectedEngine, bool usePresetName )
{
	return !usePresetName && selectedEngine && selectedEngine->saveDirParam();
}

bool MainWindow::shouldEnableAltDemoDir( const EngineInfo * selectedEngine, bool usePresetName )
{
	return !usePresetName && selectedEngine;
}

bool MainWindow::shouldEnableAltScreenshotDir( const EngineInfo * selectedEngine, bool usePresetName )
{
	return !usePresetName && selectedEngine && selectedEngine->screenshotDirParam();
}

// disabling and clearing widgets

[[maybe_unused]] static void toggleAndUncheck( QGroupBox * widget, bool enabled )
{
	widget->setEnabled( enabled );
	if (!enabled)
		widget->setChecked( false );
}

[[maybe_unused]] static void toggleAndUncheck( QCheckBox * widget, bool enabled )
{
	widget->setEnabled( enabled );
	if (!enabled)
		widget->setChecked( false );
}

[[maybe_unused]] static void toggleAndClear( QLineEdit * widget, bool enabled )
{
	widget->setEnabled( enabled );
	if (!enabled)
		widget->clear();
}

[[maybe_unused]] static void toggleAndDeselect( QComboBox * widget, bool enabled )
{
	widget->setEnabled( enabled );
	if (!enabled)
		wdg::unsetCurrentItem( widget );
}

[[maybe_unused]] static void toggleAndDeselect( QListView * view, bool enabled )
{
	view->setEnabled( enabled );
	if (!enabled)
		wdg::deselectAllAndUnsetCurrent( view );
}

[[maybe_unused]] static void toggleAndDeselect( QTreeView * view, bool enabled )
{
	view->setEnabled( enabled );
	if (!enabled)
		wdg::deselectAllAndUnsetCurrent( view );
}

// miscellaneous

LaunchMode MainWindow::getLaunchModeFromUI() const
{
	if (ui->launchMode_map->isChecked())
		return LaunchMode::LaunchMap;
	else if (ui->launchMode_savefile->isChecked())
		return LaunchMode::LoadSave;
	else if (ui->launchMode_recordDemo->isChecked())
		return LaunchMode::RecordDemo;
	else if (ui->launchMode_replayDemo->isChecked())
		return LaunchMode::ReplayDemo;
	else if (ui->launchMode_resumeDemo->isChecked())
		return LaunchMode::ResumeDemo;
	else
		return LaunchMode::Default;
}

// This needs to be called everytime the user make a change that needs to be saved into the options file.
void MainWindow::scheduleSavingOptions( bool storedOptionsModified )
{
	// update the options file at the nearest file-saving cycle
	optionsNeedUpdate = optionsNeedUpdate || storedOptionsModified;
}


//======================================================================================================================
// MainWindow

MainWindow::MainWindow()
:
	QMainWindow( nullptr ),
	DialogWithPaths(
		// All relative paths will internally be stored relative to the current working dir,
		// so that all file-system operations instantly work without the need to rebase the paths first.
		this, u"MainWindow", PathConvertor( defaultPathStyle, fs::currentDir ), {}
	),
	// rebase to current working dir (don't rebase at all) until engine is selected
	altConfigDirRebaser( fs::currentDir, fs::currentDir ),
	altSaveDirRebaser( fs::currentDir, fs::currentDir ),
	altDemoDirRebaser( fs::currentDir, fs::currentDir ),
	altScreenshotDirRebaser( fs::currentDir, fs::currentDir ),
	engineModel( u"engineModel",
		/*makeDisplayString*/ []( const Engine & engine ) { return engine.name; }
	),
	configModel( u"configModel",
		/*makeDisplayString*/ []( const ConfigFile & config ) { return config.fileName; }
	),
	saveModel( u"saveModel",
		/*makeDisplayString*/ []( const SaveFile & save ) { return save.fileName; }
	),
	demoModel( u"demoModel",
		/*makeDisplayString*/ []( const DemoFile & demo ) { return demo.fileName; }
	),
	iwadModel( u"iwadModel",
		/*makeDisplayString*/ []( const IWAD & iwad ) { return iwad.name; }
	),
	mapModel(),
	modModel( u"modModel",
		/*makeDisplayString*/ []( const Mod & mod ) { return mod.name; }
	),
	presetModel( u"presetModel",
		/*makeDisplayString*/ []( const Preset & preset ) { return preset.name; }
	)
{
	ui = new Ui::MainWindow;
	ui->setupUi( this );
	setupWorkspaceViews();
	presetSearchPanel = new SearchPanel( ui->searchShowBtn, ui->searchLine, ui->caseSensitiveChkBox, ui->regexChkBox );

	// title and icon initialization

	this->setWindowTitle( windowTitle() + ' ' + appVersion );

 #if !IS_WINDOWS
	// associate the app with its desktop entry on Linux (affects Wayland app id and window grouping)
	QGuiApplication::setDesktopFileName("DoomRunnerPlus");
 #endif

 #if !IS_WINDOWS
	// On Windows the application icon is already set using the Windows resource system, so loading this resource
	// is unnecessary. But on Linux, we have to do it. See https://doc.qt.io/qt-6/appicon.html
	this->setWindowIcon( QIcon(":/DoomRunner.ico") );
 #endif

	// setup default UI state

	// make sure the correct widgets are enabled/disabled according to the default storage settings, until the settings are loaded
	togglePresetSubWidgets( nullptr );

	// make the panel hidden by default, otherwise it would be visible until the options are loaded
	presetSearchPanel->collapse();

	// setup main menu actions

	connect( ui->initialSetupAction, &QAction::triggered, this, &ThisClass::onSetupActionTriggered );
	connect( ui->optionsStorageAction, &QAction::triggered, this, &ThisClass::onOptsStorageActionTriggered );
	connect( ui->exportPresetToScriptAction, &QAction::triggered, this, &ThisClass::onExportToScriptTriggered );
	connect( ui->exportPresetToShortcutAction, &QAction::triggered, this, &ThisClass::onExportToShortcutTriggered );
	//connect( ui->importPresetAction, &QAction::triggered, this, &ThisClass::onImportFromScriptTriggered );
	connect( ui->aboutAction, &QAction::triggered, this, &ThisClass::onAboutActionTriggered );
	connect( ui->exitAction, &QAction::triggered, this, &ThisClass::close );

	// Add the local-library browser to the existing main menu without touching the .ui file.
	QAction * localLibraryAction = new QAction( "Local library...", this );
	localLibraryAction->setToolTip( "Browse, import and manage downloaded or local WADs and mods" );
	connect( localLibraryAction, &QAction::triggered, this, &ThisClass::onLocalLibraryActionTriggered );
	ui->mainMenu->insertAction( ui->exportPresetToScriptAction, localLibraryAction );

	ui->exportPresetToShortcutAction->setEnabled( IS_WINDOWS );  // Windows-only feature

	// setup key shortcuts for switching focus

	// These shortcuts address widgets of the classic workspace, so they are inactive while the library is shown.
	addShortcut( { Qt::CTRL | Qt::Key_1 }, [ this ](){ if (!isLibraryWorkspaceActive()) ui->presetListView->setFocus(); } );
	addShortcut( { Qt::CTRL | Qt::Key_2 }, [ this ](){ if (!isLibraryWorkspaceActive()) ui->engineCmbBox->setFocus(); } );
	addShortcut( { Qt::CTRL | Qt::Key_3 }, [ this ](){ if (!isLibraryWorkspaceActive()) ui->iwadListView->setFocus(); } );
	addShortcut( { Qt::CTRL | Qt::Key_4 }, [ this ](){ if (!isLibraryWorkspaceActive()) ui->mapDirView->setFocus(); } );
	addShortcut( { Qt::CTRL | Qt::Key_5 }, [ this ](){ if (!isLibraryWorkspaceActive()) ui->configCmbBox->setFocus(); } );
	addShortcut( { Qt::CTRL | Qt::Key_6 }, [ this ](){ if (!isLibraryWorkspaceActive()) ui->modListView->setFocus(); } );

	// setup main list views

	setupPresetList();
	setupIWADList();
	setupMapPackList();
	setupModList();
	setupEnvVarLists();

	// setup the /idgames and Cacowards download tabs, grouped under a single "WAD Downloader" tab

	QTabWidget * downloaderTabs = new QTabWidget( this );

	idgamesTab = new IdgamesTab( this );
	applyIdgamesSettings();
	int idgamesTabIdx = downloaderTabs->addTab( idgamesTab, "IdGames" );
	downloaderTabs->setTabToolTip( idgamesTabIdx, "Browse and download WADs/ZIPs from the Doomworld /idgames archive" );
	// Downloads are not automatically added to the mod list - the user adds them to a preset manually.
	connect( idgamesTab, &IdgamesTab::targetDirChanged, this, [ this ]( const QString & dir )
	{
		modSettings.idgamesDownloadDir = dir;
		scheduleSavingOptions();
	});

	// setup the Cacowards tab

	cacowardsTab = new CacowardsTab( this );
	applyCacowardsSettings();
	int cacowardsTabIdx = downloaderTabs->addTab( cacowardsTab, "Cacowards" );
	downloaderTabs->setTabToolTip( cacowardsTabIdx, "Browse and download Cacowards-awarded WADs from /idgames" );
	// Cacowards downloads should NOT automatically add the file to the mod list.
	connect( cacowardsTab, &CacowardsTab::targetDirChanged, this, [ this ]( const QString & dir )
	{
		modSettings.cacowardsDownloadDir = dir;
		scheduleSavingOptions();
	});
	connect( cacowardsTab, &CacowardsTab::autosortChanged, this, [ this ]( bool enabled )
	{
		modSettings.cacowardsAutosort = enabled;
		scheduleSavingOptions();
	});
	connect( cacowardsTab, &CacowardsTab::unpackChanged, this, [ this ]( bool enabled )
	{
		modSettings.cacowardsUnpack = enabled;
		scheduleSavingOptions();
	});
	connect( cacowardsTab, &CacowardsTab::deleteAfterExtractChanged, this, [ this ]( bool enabled )
	{
		modSettings.cacowardsDeleteAfterExtract = enabled;
		scheduleSavingOptions();
	});
	connect( cacowardsTab, &CacowardsTab::expansionChanged, this, [ this ]()
	{
		modSettings.cacowardsExpandedNodes = cacowardsTab->expandedNodes();
		scheduleSavingOptions();
	});
	connect( cacowardsTab, &CacowardsTab::parallelDownloadChanged, this, [ this ]( bool enabled )
	{
		modSettings.cacowardsParallel = enabled;
		scheduleSavingOptions();
	});

	// setup the "top lists" download tab
	topWadsTab = new TopWadsTab( this );
	applyTopWadsSettings();
	int topWadsTabIdx = downloaderTabs->addTab( topWadsTab, "Top Lists" );
	downloaderTabs->setTabToolTip( topWadsTabIdx, "Browse and download WADs from Doomworld's top-list articles" );
	connect( topWadsTab, &TopWadsTab::targetDirChanged, this, [ this ]( const QString & dir )
	{
		modSettings.topWadsDownloadDir = dir;
		scheduleSavingOptions();
	});
	connect( topWadsTab, &TopWadsTab::expansionChanged, this, [ this ]()
	{
		modSettings.topWadsExpandedNodes = topWadsTab->expandedNodes();
		scheduleSavingOptions();
	});

	// single shared activity log for all download tabs
	downloaderLogChk_ = new QCheckBox( "Show log", this );
	downloaderLogChk_->setToolTip( "Show a log of searches, downloads and extraction events" );

	downloaderLogView_ = new QPlainTextEdit( this );
	downloaderLogView_->setReadOnly( true );
	downloaderLogView_->setPlaceholderText( "No activity logged yet." );
	downloaderLogView_->setMinimumHeight( 140 );
	downloaderLogView_->setVisible( modSettings.showActivityLog );

	QWidget * downloaderPage = new QWidget( ui->tabWidget );
	QVBoxLayout * downloaderLayout = new QVBoxLayout( downloaderPage );
	downloaderLayout->setContentsMargins( 0, 0, 0, 0 );
	downloaderLayout->addWidget( downloaderTabs, 1 );
	QHBoxLayout * downloaderLogRow = new QHBoxLayout;
	downloaderLogRow->addStretch( 1 );
	downloaderLogRow->addWidget( downloaderLogChk_ );
	downloaderLayout->addLayout( downloaderLogRow );
	downloaderLayout->addWidget( downloaderLogView_ );

	// route every download tab's log messages into the single shared log window
	const auto appendToLog = [ this ]( const QString & message )
	{
		downloaderLogView_->appendPlainText( QString( "[%1] %2" ).arg( QDateTime::currentDateTime().toString( "HH:mm:ss" ) ).arg( message ) );
		if (QScrollBar * bar = downloaderLogView_->verticalScrollBar())
			bar->setValue( bar->maximum() );
	};
	connect( idgamesTab, &IdgamesTab::activityLogged, this, appendToLog );
	connect( cacowardsTab, &CacowardsTab::activityLogged, this, appendToLog );
	connect( topWadsTab, &TopWadsTab::activityLogged, this, appendToLog );

	// Catalogue successful downloads in the persistent local library.  This only records files; it never
	// modifies a preset, because adding a file to a preset must remain an explicit user action.
	connect( idgamesTab, &IdgamesTab::downloadFinished, this, [ this ]( const QString & path )
	{
		catalogueDownloadedPath( path, QStringLiteral("idgames"), { QStringLiteral("IdGames") } );
	});
	connect( topWadsTab, &TopWadsTab::downloadFinished, this, [ this ]( const QString & path )
	{
		catalogueDownloadedPath( path, QStringLiteral("topwads"), { QStringLiteral("Top Lists") } );
	});
	// Successful unpacking reports only the extracted directory through downloadFinished(), so also
	// catalogue the original archive when it was retained.  Like the handlers above, this only
	// records the file and never touches a preset.
	connect( idgamesTab, &IdgamesTab::retainedArchiveReady, this, [ this ]( const QString & archivePath )
	{
		catalogueDownloadedPath( archivePath, QStringLiteral("idgames"), { QStringLiteral("IdGames") } );
	});
	connect( topWadsTab, &TopWadsTab::retainedArchiveReady, this, [ this ]( const QString & archivePath )
	{
		catalogueDownloadedPath( archivePath, QStringLiteral("topwads"), { QStringLiteral("Top Lists") } );
	});
	connect( cacowardsTab, &CacowardsTab::downloadFinished, this, [ this ]( const QString & path )
	{
		// The archive itself is catalogued by archivePublished() together with its metadata.
		// Only an extracted output directory is handled here, so the two signals cannot create duplicate records.
		if (QFileInfo( path ).isDir())
			catalogueExtractedDir( path, QStringLiteral("cacowards"), { QStringLiteral("Cacowards") } );
	});
	connect( cacowardsTab, &CacowardsTab::archivePublished, this,
		[ this ]( const QString & archivePath, int archiveId, const QString & title, const QString & author, bool verified )
	{
		catalogueCacowardsArchive( archivePath, archiveId, title, author, verified );
	});

	connect( downloaderLogChk_, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		downloaderLogView_->setVisible( checked );
		modSettings.showActivityLog = checked;
		scheduleSavingOptions( true );
	});

	// persist the IdGames column visibility when the user changes it
	connect( idgamesTab, &IdgamesTab::columnVisibilityChanged, this, [ this ]()
	{
		modSettings.hiddenIdgamesColumns = idgamesTab->hiddenColumns();
		scheduleSavingOptions( true );
	});

	// persist the IdGames download options
	connect( idgamesTab, &IdgamesTab::autosortChanged, this, [ this ]( bool v )
	{ modSettings.idgamesAutosort = v; scheduleSavingOptions( true ); });
	connect( idgamesTab, &IdgamesTab::unpackChanged, this, [ this ]( bool v )
	{ modSettings.idgamesUnpack = v; scheduleSavingOptions( true ); });
	connect( idgamesTab, &IdgamesTab::deleteAfterExtractChanged, this, [ this ]( bool v )
	{ modSettings.idgamesDeleteAfterExtract = v; scheduleSavingOptions( true ); });
	connect( idgamesTab, &IdgamesTab::parallelDownloadChanged, this, [ this ]( bool v )
	{ modSettings.idgamesParallel = v; scheduleSavingOptions( true ); });

	// group all download tabs under the top-level "WAD Downloader" tab
	int downloadTabIdx = ui->tabWidget->addTab( downloaderPage, "WAD Downloader" );
	ui->tabWidget->setTabToolTip( downloadTabIdx, "Browse and download WADs from the /idgames archive, the Cacowards and the top-list articles" );

	// setup combo-boxes

	// we use custom model for engines, because we want to display the same list differently in different window
	ui->engineCmbBox->setModel( &engineModel );
	connect( ui->engineCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onEngineSelected );
	connect( ui->engineDirBtn, &QToolButton::clicked, this, &ThisClass::onEngineDirBtnClicked );

	configModel.append({});  // always have an empty item, so that index doesn't have to switch between -1 and 0
	ui->configCmbBox->setModel( &configModel );
	connect( ui->configCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onConfigSelected );
	connect( ui->configCloneBtn, &QToolButton::clicked, this, &ThisClass::onCloneConfigBtnClicked );

	ui->saveFileCmbBox->setModel( &saveModel );
	connect( ui->saveFileCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onSavedGameSelected );

	// Optional preview of the selected .zds save.  It sits in its own row of the launch-mode grid so the
	// save combo box, its model and the generated -loadgame path are left exactly as they were.
	savePreview_ = new SavePreviewWidget( this );
	ui->gridLayout->addWidget( savePreview_, 6, 0, 1, 2 );
	savePreview_->hide();

	// we can re-use the same model for these two combo boxes
	ui->demoFileCmbBox_replay->setModel( &demoModel );
	connect( ui->demoFileCmbBox_replay, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onDemoFileSelected_replay );
	ui->demoFileCmbBox_resume->setModel( &demoModel );
	connect( ui->demoFileCmbBox_resume, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onDemoFileSelected_resume );

	connect( ui->mapCmbBox, &QComboBox::currentTextChanged, this, &ThisClass::onMapChanged );
	connect( ui->mapCmbBox_demo, &QComboBox::currentTextChanged, this, &ThisClass::onMapChanged_demo );

	connect( ui->demoFileLine_record, &QLineEdit::textChanged, this, &ThisClass::onDemoFileChanged_record );
	connect( ui->demoFileLine_resume, &QLineEdit::textChanged, this, &ThisClass::onDemoFileChanged_resume );

	ui->compatModeCmbBox->addItem("");  // always have this empty item there, so that we can restore index 0

	// setup alternative path validators

	setPathValidator( ui->altConfigDirLine );
	setPathValidator( ui->altSaveDirLine );
	setPathValidator( ui->altDemoDirLine );
	setPathValidator( ui->altScreenshotDirLine );

	// setup launch options callbacks

	// launch mode
	connect( ui->launchMode_default, &QRadioButton::clicked, this, &ThisClass::onModeChosen_Default );
	connect( ui->launchMode_map, &QRadioButton::clicked, this, &ThisClass::onModeChosen_LaunchMap );
	connect( ui->launchMode_savefile, &QRadioButton::clicked, this, &ThisClass::onModeChosen_SavedGame );
	connect( ui->launchMode_recordDemo, &QRadioButton::clicked, this, &ThisClass::onModeChosen_RecordDemo );
	connect( ui->launchMode_replayDemo, &QRadioButton::clicked, this, &ThisClass::onModeChosen_ReplayDemo );
	connect( ui->launchMode_resumeDemo, &QRadioButton::clicked, this, &ThisClass::onModeChosen_ResumeDemo );

	// mutiplayer
	connect( ui->multiplayerGrpBox, &QGroupBox::toggled, this, &ThisClass::onMultiplayerToggled );
	connect( ui->multRoleCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onMultRoleSelected );
	connect( ui->hostnameLine, &QLineEdit::textChanged, this, &ThisClass::onHostChanged );
	connect( ui->portSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, &ThisClass::onPortChanged );
	connect( ui->netModeCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onNetModeSelected );
	connect( ui->gameModeCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onGameModeSelected );
	connect( ui->playerCountSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, &ThisClass::onPlayerCountChanged );
	connect( ui->teamDmgSpinBox, QOverload<double>::of( &QDoubleSpinBox::valueChanged ), this, &ThisClass::onTeamDamageChanged );
	connect( ui->timeLimitSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, &ThisClass::onTimeLimitChanged );
	connect( ui->fragLimitSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, &ThisClass::onFragLimitChanged );
	connect( ui->playerNameLine, &QLineEdit::textChanged, this, &ThisClass::onPlayerNameChanged );
	connect( ui->playerColorBtn, &RightClickableButton::clicked, this, &ThisClass::runPlayerColorDialog );
	resetPlayerColorAction = ui->playerColorBtn->addMenuAction( "Reset", {} );
	connect( resetPlayerColorAction, &QAction::triggered, this, &ThisClass::onPlayerColorResetTriggered );

	// gameplay
	connect( ui->skillCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onSkillSelected );
	connect( ui->skillSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, &ThisClass::onSkillNumChanged );
	connect( ui->noMonstersChkBox, &QCheckBox::toggled, this, &ThisClass::onNoMonstersToggled );
	connect( ui->fastMonstersChkBox, &QCheckBox::toggled, this, &ThisClass::onFastMonstersToggled );
	connect( ui->monstersRespawnChkBox, &QCheckBox::toggled, this, &ThisClass::onMonstersRespawnToggled );
	connect( ui->pistolStartChkBox, &QCheckBox::toggled, this, &ThisClass::onPistolStartToggled );
	connect( ui->allowCheatsChkBox, &QCheckBox::toggled, this, &ThisClass::onAllowCheatsToggled );
	connect( ui->gameOptsBtn, &QPushButton::clicked, this, &ThisClass::onGameOptsBtnClicked );
	connect( ui->gameplayTimeLimitSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, [ this ]( int value )
	{
		STORE_GAMEPLAY_OPTION( .timeLimit, uint( value ) );
		updateLaunchCommand();
	});
	connect( ui->turboSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, [ this ]( int value )
	{
		STORE_GAMEPLAY_OPTION( .turbo, uint( value ) );
		updateLaunchCommand();
	});
	connect( ui->playerClassLine, &QLineEdit::textChanged, this, [ this ]( const QString & text )
	{
		STORE_GAMEPLAY_OPTION( .playerClass, text.trimmed() );
		updateLaunchCommand();
	});
	connect( ui->noAutoLoadChkBox, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		STORE_LAUNCH_OPTION( .noAutoLoad, checked );
		updateLaunchCommand();
	});
	connect( ui->noAutoExecChkBox, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		STORE_LAUNCH_OPTION( .noAutoExec, checked );
		updateLaunchCommand();
	});
	connect( ui->allowDuplicatesChkBox, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		STORE_LAUNCH_OPTION( .allowDuplicates, checked );
		updateLaunchCommand();
	});
	connect( ui->useGamepadChkBox, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		STORE_LAUNCH_OPTION( .useGamepad, checked );
		updateLaunchCommand();
	});
	connect( ui->compatOptsBtn, &QPushButton::clicked, this, &ThisClass::onCompatOptsBtnClicked );
	connect( ui->compatModeCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onCompatModeSelected );

	// alternative paths
	connect( ui->altConfigDirPresetChkBox, &QCheckBox::toggled, this, &ThisClass::onUsePresetNameForConfigsToggled );
	connect( ui->altSaveDirPresetChkBox, &QCheckBox::toggled, this, &ThisClass::onUsePresetNameForSavesToggled );
	connect( ui->altDemoDirPresetChkBox, &QCheckBox::toggled, this, &ThisClass::onUsePresetNameForDemosToggled );
	connect( ui->altScreenshotDirPresetChkBox, &QCheckBox::toggled, this, &ThisClass::onUsePresetNameForScreenshotsToggled );
	connect( ui->altConfigDirLine, &QLineEdit::textChanged, this, &ThisClass::onAltConfigDirChanged );
	connect( ui->altSaveDirLine, &QLineEdit::textChanged, this, &ThisClass::onAltSaveDirChanged );
	connect( ui->altDemoDirLine, &QLineEdit::textChanged, this, &ThisClass::onAltDemoDirChanged );
	connect( ui->altScreenshotDirLine, &QLineEdit::textChanged, this, &ThisClass::onAltScreenshotDirChanged );
	connect( ui->altConfigDirBtn, &QPushButton::clicked, this, &ThisClass::selectAltConfigDir );
	connect( ui->altSaveDirBtn, &QPushButton::clicked, this, &ThisClass::selectAltSaveDir );
	connect( ui->altDemoDirBtn, &QPushButton::clicked, this, &ThisClass::selectAltDemoDir );
	connect( ui->altScreenshotDirBtn, &QPushButton::clicked, this, &ThisClass::selectAltScreenshotDir );

	// video
	loadMonitorInfo( ui->monitorCmbBox );
	connect( ui->monitorCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, &ThisClass::onMonitorSelected );
	connect( ui->resolutionXLine, &QLineEdit::textChanged, this, &ThisClass::onResolutionXChanged );
	connect( ui->resolutionYLine, &QLineEdit::textChanged, this, &ThisClass::onResolutionYChanged );
	connect( ui->showFpsChkBox, &QCheckBox::toggled, this, &ThisClass::onShowFpsToggled );
	connect( ui->rendererCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, [ this ]( int idx )
	{
		STORE_VIDEO_OPTION( .rendererIdx, idx );
		updateLaunchCommand();
	});
	connect( ui->fullscreenChkBox, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		STORE_VIDEO_OPTION( .fullscreen, checked );
		updateLaunchCommand();
	});
	connect( ui->vsyncChkBox, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		STORE_VIDEO_OPTION( .vsync, checked );
		updateLaunchCommand();
	});
	connect( ui->widescreenChkBox, &QCheckBox::toggled, this, [ this ]( bool checked )
	{
		STORE_VIDEO_OPTION( .widescreen, checked );
		updateLaunchCommand();
	});
	connect( ui->maxFpsSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, [ this ]( int value )
	{
		STORE_VIDEO_OPTION( .maxFps, uint( value ) );
		updateLaunchCommand();
	});

	// audio
	connect( ui->noSoundChkBox, &QCheckBox::toggled, this, &ThisClass::onNoSoundToggled );
	connect( ui->noSfxChkBox, &QCheckBox::toggled, this, &ThisClass::onNoSFXToggled);
	connect( ui->noMusicChkBox, &QCheckBox::toggled, this, &ThisClass::onNoMusicToggled );
	connect( ui->sfxVolumeSpinBox, QOverload<double>::of( &QDoubleSpinBox::valueChanged ), this, [ this ]( double value )
	{
		STORE_AUDIO_OPTION( .sfxVolume, value );
		updateLaunchCommand();
	});
	connect( ui->musicVolumeSpinBox, QOverload<double>::of( &QDoubleSpinBox::valueChanged ), this, [ this ]( double value )
	{
		STORE_AUDIO_OPTION( .musicVolume, value );
		updateLaunchCommand();
	});
	connect( ui->sampleRateSpinBox, QOverload<int>::of( &QSpinBox::valueChanged ), this, [ this ]( int value )
	{
		STORE_AUDIO_OPTION( .sampleRate, uint( value ) );
		updateLaunchCommand();
	});
	connect( ui->outputBackendCmbBox, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, [ this ]( int idx )
	{
		const QString backend = idx <= 0 ? QString() : ui->outputBackendCmbBox->currentText();
		STORE_AUDIO_OPTION( .outputBackend, backend );
		updateLaunchCommand();
	});

	// setup the rest of widgets

	connect( ui->presetCmdArgsLine, &QLineEdit::textChanged, this, &ThisClass::onPresetCmdArgsChanged );
	connect( ui->globalCmdArgsLine, &QLineEdit::textChanged, this, &ThisClass::onGlobalCmdArgsChanged );
	connect( ui->cmdPrefixLine, &QLineEdit::textChanged, this, &ThisClass::onCmdPrefixChanged );
	connect( ui->gamescopeChkBox, &QCheckBox::toggled, this, &ThisClass::onGamescopeToggled );
	connect( ui->gamescopeArgsLine, &QLineEdit::textChanged, this, &ThisClass::onGamescopeArgsChanged );
	connect( ui->launchBtn, &QPushButton::clicked, this, &ThisClass::onLaunchBtnClicked );
	connect( ui->addToSteamBtn, &QPushButton::clicked, this, &ThisClass::onAddToSteamBtnClicked );
	ui->addToSteamBtn->setVisible( IS_LINUX );  // this feature only works on Linux

	connect( &detachedStatusTimer_, &QTimer::timeout, this, &ThisClass::pollDetachedGameSession );

	// gamepad shoulder buttons cycle the main tab bar
	connect( &gamepadInput, &GamepadInput::nextTab, this, &ThisClass::nextMainTab );
	connect( &gamepadInput, &GamepadInput::prevTab, this, &ThisClass::prevMainTab );

	gamepadInput.start();
}

void MainWindow::adjustUi()
{
	// align the tool buttons with the combo-boxes
	auto engineCmbBoxHeight = ui->engineCmbBox->height();
	ui->engineDirBtn->setMinimumSize({ engineCmbBoxHeight, engineCmbBoxHeight });
	auto configCmbBoxHeight = ui->configCmbBox->height();
	ui->configCloneBtn->setMinimumSize({ configCmbBoxHeight, configCmbBoxHeight });
}

void MainWindow::setupPresetList()
{
	// connect the view with the model
	ui->presetListView->setModel( &presetModel );

	// set selection rules
	ui->presetListView->setSelectionMode( QAbstractItemView::SingleSelection );

	// setup editing and separators
	ui->presetListView->toggleItemEditing( true );
	connect( &presetModel, &AListModel::itemDataChanged, this, &ThisClass::onPresetDataChanged );

	// set drag&drop behaviour
	ui->presetListView->setAllowedDnDSources( DnDSource::ThisWidget );
	connect( ui->presetListView, &ExtendedListView::dragAndDropFinished, this, &ThisClass::onPresetsReordered );

	// set reaction when an item is selected
	connect( ui->presetListView->selectionModel(), &QItemSelectionModel::selectionChanged, this, &ThisClass::onPresetToggled );

	// setup reaction to key shortcuts and right click
	ui->presetListView->enableContextMenu();
	ui->presetListView->addStandardMenuActions( ExtendedListView::MenuAction::AddAndDelete );
	ui->presetListView->addStandardMenuActions( ExtendedListView::MenuAction::Clone );
	ui->presetListView->addMenuSeparator();
	ui->presetListView->addStandardMenuActions( ExtendedListView::MenuAction::InsertSeparator );
	ui->presetListView->addMenuSeparator();
	ui->presetListView->addStandardMenuActions( ExtendedListView::MenuAction::Move );
	ui->presetListView->addMenuSeparator();
	ui->presetListView->addStandardMenuActions( ExtendedListView::MenuAction::Find );

	ui->presetListView->toggleListModifications( true );

	connect( ui->presetListView->addItemAction, &QAction::triggered, this, &ThisClass::presetAdd );
	connect( ui->presetListView->insertSeparatorAction, &QAction::triggered, this, &ThisClass::presetInsertSeparator );
	connect( ui->presetListView->deleteItemAction, &QAction::triggered, this, &ThisClass::presetDelete );
	connect( ui->presetListView->cloneItemAction, &QAction::triggered, this, &ThisClass::presetClone );
	connect( ui->presetListView->moveItemUpAction, &QAction::triggered, this, &ThisClass::presetMoveUp );
	connect( ui->presetListView->moveItemDownAction, &QAction::triggered, this, &ThisClass::presetMoveDown );
	connect( ui->presetListView->moveItemToTopAction, &QAction::triggered, this, &ThisClass::presetMoveToTop );
	connect( ui->presetListView->moveItemToBottomAction, &QAction::triggered, this, &ThisClass::presetMoveToBottom );

	// setup buttons
	connect( ui->presetBtnAdd, &QToolButton::clicked, this, &ThisClass::presetAdd );
	connect( ui->presetBtnDel, &QToolButton::clicked, this, &ThisClass::presetDelete );
	connect( ui->presetBtnClone, &QToolButton::clicked, this, &ThisClass::presetClone );
	connect( ui->presetBtnUp, &QToolButton::clicked, this, &ThisClass::presetMoveUp );
	connect( ui->presetBtnDown, &QToolButton::clicked, this, &ThisClass::presetMoveDown );

	// setup search
	connect( ui->presetListView->findItemAction, &QAction::triggered, presetSearchPanel, &SearchPanel::openSearch );
	connect( presetSearchPanel, &SearchPanel::expandedToggled, this, &ThisClass::searchPanelToggled );
	connect( presetSearchPanel, &SearchPanel::searchParamsChanged, this, &ThisClass::searchPresets );
}

void MainWindow::setupIWADList()
{
	// connect the view with the model
	ui->iwadListView->setModel( &iwadModel );

	// set selection rules
	ui->iwadListView->setSelectionMode( QAbstractItemView::SingleSelection );

	// set drag&drop behaviour
	ui->iwadListView->setDnDOutputTypes( DnDOutputType::FilePaths );

	// setup reaction to key shortcuts and right click
	ui->iwadListView->enableContextMenu();
	ui->iwadListView->addStandardMenuActions( ExtendedListView::MenuAction::OpenFile );
	ui->iwadListView->addStandardMenuActions( ExtendedListView::MenuAction::OpenFileLocation );
	ui->iwadListView->addMenuSeparator();
	ui->iwadListView->addStandardMenuActions( ExtendedListView::MenuAction::Copy );

	// set reaction when an item is clicked or double-clicked
	connect( ui->iwadListView->selectionModel(), &QItemSelectionModel::selectionChanged, this, &ThisClass::onIWADToggled );
	connect( ui->iwadListView, &QListView::doubleClicked, this, &ThisClass::onIWADDoubleClicked );
}

void MainWindow::setupMapPackList()
{
	// connect the view with the model
	ui->mapDirView->setModel( &mapModel );

	// set selection rules
	ui->mapDirView->setSelectionMode( QAbstractItemView::ExtendedSelection );

	// set item filters
	mapModel.setFilter( QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot );
	mapModel.setNameFilters( makeFileSystemModelFilter( doom::getModSuffixes() ) );
	mapModel.setNameFilterDisables( false );

	// make the list sorted by file name
	mapModel.sort( int( ExtendedTreeView::SortKey::Name ) );

	// remove the column names at the top
	ui->mapDirView->setHeaderHidden( true );

	// remove all other columns except the first one with name
	for (int i = 1; i < mapModel.columnCount(); ++i)
		ui->mapDirView->hideColumn(i);

	// make the view display a horizontal scrollbar rather than clipping the items
	ui->mapDirView->toggleAutomaticColumnResizing( true );

	// set drag&drop behaviour
	ui->mapDirView->setDragEnabled( true );
	ui->mapDirView->setDragDropMode( QAbstractItemView::DragOnly );

	// set reaction when an item is clicked or double-clicked
	connect( ui->mapDirView->selectionModel(), &QItemSelectionModel::selectionChanged, this, &ThisClass::onMapPackToggled );
	connect( ui->mapDirView, &QTreeView::doubleClicked, this, &ThisClass::onMapPackDoubleClicked );

	// setup reaction to key shortcuts and right click
	ui->mapDirView->enableContextMenu();
	ui->mapDirView->addStandardMenuActions( ExtendedListView::MenuAction::OpenFile );
	ui->mapDirView->addStandardMenuActions( ExtendedListView::MenuAction::OpenFileLocation );
	ui->mapDirView->addMenuSeparator();
	ui->mapDirView->addStandardMenuActions( ExtendedListView::MenuAction::Copy );
	refreshMapDirAction = ui->mapDirView->addCustomMenuAction( "Refresh", {} );
	ui->mapDirView->addMenuSeparator();
	ui->mapDirView->addStandardMenuActions( ExtendedListView::MenuAction::SortFilesBy );
	ui->mapDirView->addMenuSeparator();
	ui->mapDirView->addStandardMenuActions( ExtendedListView::MenuAction::ToggleIcons );

	connect( ui->mapDirView, &ExtendedTreeView::sortActionTriggered, this, &ThisClass::onSortActionTriggered );
	connect( refreshMapDirAction, &QAction::triggered, this, &ThisClass::refreshMapDirList );

	// setup icons (must be set called after enableContextMenu, because it requires toggleIconsAction)
	ui->mapDirView->toggleIcons( MapSettings{}.showIcons );  // we need to do this instead of model.toggleIcons() in order to update the action text
	connect( ui->mapDirView->toggleIconsAction, &QAction::triggered, this, &ThisClass::onMapIconsToggled );

	// allow hiding the the help label
	hideLabelAction = ui->mapDirHelpLabel->addMenuAction( "Hide this label", {} );
	connect( hideLabelAction, &QAction::triggered, this, &ThisClass::onMapHelpLabelHideTriggered );

	// QFileSystemModel updates its content asynchronously in a separate thread. For this reason,
	// when the model is set to display a certain directory, we cannot select items from the view right away,
	// but must wait until the list is populated.
	connect( &mapModel, &QFileSystemModel::directoryLoaded, this, &ThisClass::onMapDirUpdated );
}

void MainWindow::setupModList()
{
	// connect the view with the model
	ui->modListView->setModel( &modModel );

	// set selection rules
	ui->modListView->setSelectionMode( QAbstractItemView::ExtendedSelection );

	// setup item checkboxes
	ui->modListView->toggleCheckboxes( true );

	// setup editing and separators
	ui->modListView->toggleItemEditing( true );  // needed for the custom command line options

	// set drag&drop behaviour
	modModel.setPathConvertor( pathConvertor );  // the model needs our path convertor for converting paths dropped from a file explorer
	ui->modListView->setDnDOutputTypes( DnDOutputType::FilePaths );
	ui->modListView->setAllowedDnDSources( DnDSource::ThisWidget | DnDSource::OtherWidget | DnDSource::ExternalApp );
	connect( &modModel, &AListModel::itemsInserted, this, &ThisClass::onModsInserted );
	connect( &modModel, &AListModel::itemsRemoved, this, &ThisClass::onModsRemoved );
	connect( ui->modListView, &ExtendedListView::dragAndDropFinished, this, &ThisClass::onModsDropped );

	// set reaction when an item is checked or unchecked
	connect( &modModel, &AListModel::itemDataChanged, this, &ThisClass::onModDataChanged );
	connect( ui->modListView, &QListView::doubleClicked, this, &ThisClass::onModDoubleClicked );

	// setup reaction to key shortcuts and right click
	ui->modListView->enableContextMenu();
	ui->modListView->addStandardMenuActions( ExtendedListView::MenuAction::OpenFile );
	ui->modListView->addStandardMenuActions( ExtendedListView::MenuAction::OpenFileLocation );
	ui->modListView->addMenuSeparator();
	ui->modListView->addStandardMenuActions( ExtendedListView::MenuAction::AddAndDelete );
	ui->modListView->addStandardMenuActions( ExtendedListView::MenuAction::InsertSeparator );
	addCmdArgAction = ui->modListView->addCustomMenuAction( "Add command line argument", { Qt::CTRL | Qt::Key_Asterisk } );
	createNewDMBAction = ui->modListView->addCustomMenuAction( "Create new Mod Bundle", {} );
	addExistingDMBAction = ui->modListView->addCustomMenuAction( "Add existing Mod Bundle", {} );
	ui->modListView->addMenuSeparator();
	ui->modListView->addStandardMenuActions( ExtendedListView::MenuAction::CutCopyPaste );
	ui->modListView->addMenuSeparator();
	ui->modListView->addStandardMenuActions( ExtendedListView::MenuAction::Move );
	ui->modListView->addMenuSeparator();
	ui->modListView->addStandardMenuActions( ExtendedListView::MenuAction::ToggleIcons );

	ui->modListView->toggleListModifications( true );

	connect( ui->modListView->addItemAction, &QAction::triggered, this, &ThisClass::modAdd );
	connect( ui->modListView->insertSeparatorAction, &QAction::triggered, this, &ThisClass::modInsertSeparator );
	connect( ui->modListView->deleteItemAction, &QAction::triggered, this, &ThisClass::modDelete );
	connect( ui->modListView->moveItemUpAction, &QAction::triggered, this, &ThisClass::modMoveUp );
	connect( ui->modListView->moveItemDownAction, &QAction::triggered, this, &ThisClass::modMoveDown );
	connect( ui->modListView->moveItemToTopAction, &QAction::triggered, this, &ThisClass::modMoveToTop );
	connect( ui->modListView->moveItemToBottomAction, &QAction::triggered, this, &ThisClass::modMoveToBottom );
	connect( addCmdArgAction, &QAction::triggered, this, &ThisClass::modAddArg );
	connect( createNewDMBAction, &QAction::triggered, this, &ThisClass::modCreateNewDMB );
	connect( addExistingDMBAction, &QAction::triggered, this, &ThisClass::modAddExistingDMB );

	uncheckAllModsAction = ui->modListView->addCustomMenuAction( "Uncheck all mods", {} );
	connect( uncheckAllModsAction, &QAction::triggered, this, &ThisClass::modUncheckAll );

	// setup icons (must be set called after enableContextMenu, because it requires toggleIconsAction)
	ui->modListView->toggleIcons( ModSettings{}.showIcons );  // we need to do this instead of model.toggleIcons() in order to update the action text
	connect( ui->modListView->toggleIconsAction, &QAction::triggered, this, &ThisClass::onModIconsToggled );

	// setup buttons
	connect( ui->modBtnAdd, &QToolButton::clicked, this, &ThisClass::modAdd );
	connect( ui->modBtnAddDir, &QToolButton::clicked, this, &ThisClass::modAddDir );
	connect( ui->modBtnAddArg, &QToolButton::clicked, this, &ThisClass::modAddArg );
	connect( ui->modBtnDel, &QToolButton::clicked, this, &ThisClass::modDelete );
	connect( ui->modBtnUp, &QToolButton::clicked, this, &ThisClass::modMoveUp );
	connect( ui->modBtnDown, &QToolButton::clicked, this, &ThisClass::modMoveDown );
	connect( ui->modBtnUncheckAll, &QToolButton::clicked, this, &ThisClass::modUncheckAll );

	connect( ui->mapsAfterModsChkBox, &QCheckBox::toggled, this, &ThisClass::onMapsAfterModsToggled );
}

void MainWindow::setupEnvVarLists()
{
	// setup buttons
	connect( ui->presetEnvVarBtnAdd, &QToolButton::clicked, this, &ThisClass::presetEnvVarAdd );
	connect( ui->presetEnvVarBtnDel, &QToolButton::clicked, this, &ThisClass::presetEnvVarDelete );
	connect( ui->globalEnvVarBtnAdd, &QToolButton::clicked, this, &ThisClass::globalEnvVarAdd );
	connect( ui->globalEnvVarBtnDel, &QToolButton::clicked, this, &ThisClass::globalEnvVarDelete );

	// setup edit callbacks
	connect( ui->presetEnvVarTable, &QTableWidget::cellChanged, this, &ThisClass::onPresetEnvVarDataChanged );
	connect( ui->globalEnvVarTable, &QTableWidget::cellChanged, this, &ThisClass::onGlobalEnvVarDataChanged );
}

void MainWindow::applyCacowardsSettings()
{
	cacowardsTab->setTargetDir( !modSettings.cacowardsDownloadDir.isEmpty() ? modSettings.cacowardsDownloadDir : modSettings.idgamesDownloadDir );
	cacowardsTab->setAutosort( modSettings.cacowardsAutosort );
	cacowardsTab->setUnpack( modSettings.cacowardsUnpack );
	cacowardsTab->setDeleteAfterExtract( modSettings.cacowardsDeleteAfterExtract );
	cacowardsTab->setParallelDownload( modSettings.cacowardsParallel );
	cacowardsTab->setExpandedNodes( modSettings.cacowardsExpandedNodes );
	cacowardsTab->setMapSourceDir( mapSettings.dir );
}

void MainWindow::applyIdgamesSettings()
{
	idgamesTab->setTargetDir( !modSettings.idgamesDownloadDir.isEmpty() ? modSettings.idgamesDownloadDir : modSettings.lastUsedDir );
	idgamesTab->setMapSourceDir( mapSettings.dir );
	idgamesTab->setHiddenColumns( modSettings.hiddenIdgamesColumns );
	idgamesTab->setAutosort( modSettings.idgamesAutosort );
	idgamesTab->setUnpack( modSettings.idgamesUnpack );
	idgamesTab->setDeleteAfterExtract( modSettings.idgamesDeleteAfterExtract );
	idgamesTab->setParallelDownload( modSettings.idgamesParallel );
}

void MainWindow::applyTopWadsSettings()
{
	topWadsTab->setTargetDir( !modSettings.topWadsDownloadDir.isEmpty() ? modSettings.topWadsDownloadDir : modSettings.cacowardsDownloadDir );
	topWadsTab->setExpandedNodes( modSettings.topWadsExpandedNodes );
	topWadsTab->setMapSourceDir( mapSettings.dir );
}

void MainWindow::applyDownloaderLogSettings()
{
	downloaderLogChk_->setChecked( modSettings.showActivityLog );
	downloaderLogView_->setVisible( modSettings.showActivityLog );
}

void MainWindow::loadMonitorInfo( QComboBox * box )
{
	const auto monitors = os::listMonitors();
	for (const os::MonitorInfo & monitor : monitors)
	{
		QString monitorDescription;
		QTextStream descStream( &monitorDescription, QIODevice::WriteOnly );

		descStream << monitor.name << " - " << monitor.width << 'x' << monitor.height;
		if (monitor.isPrimary)
			descStream << " (primary)";

		descStream.flush();
		box->addItem( std::move(monitorDescription) );
	}
}

void MainWindow::updateOptionsGrpBoxTitles( const StorageSettings & storageSettings )
{
	static const char * const optsStorageStrings [] =
	{
		"not stored",
		"stored globally",
		"stored in preset"
	};

	auto updateGroupBoxTitle = []( QGroupBox * grpBox, OptionsStorage storage )
	{
		QString newStorageDesc = optsStorageStrings[ storage ] + QStringLiteral(" (configurable)");
		grpBox->setTitle( replaceStringBetween( grpBox->title(), '[', ']', newStorageDesc ) );
	};

	updateGroupBoxTitle( ui->launchModeGrpBox, storageSettings.launchOptsStorage );
	updateGroupBoxTitle( ui->multiplayerGrpBox, storageSettings.launchOptsStorage );
	updateGroupBoxTitle( ui->gameplayGrpBox, storageSettings.gameOptsStorage );
	updateGroupBoxTitle( ui->compatGrpBox, storageSettings.compatOptsStorage );
	updateGroupBoxTitle( ui->videoGrpBox, storageSettings.videoOptsStorage );
	updateGroupBoxTitle( ui->audioGrpBox, storageSettings.audioOptsStorage );
}

// Backward compatibility: Older versions stored options file in config dir.
// We need to look if the options file is in the old directory and if it is, move it to the new one.
void MainWindow::moveOptionsFromOldDir( QDir oldOptionsDir, QDir newOptionsDir, QString optionsFileName )
{
	if (newOptionsDir.exists( optionsFileName ))
	{
		return;  // always prefer the new one, if it already exists
	}

	if (oldOptionsDir.exists( optionsFileName ))
	{
		QString newOptionsFilePath = newOptionsDir.filePath( optionsFileName );

		::reportInformation( nullptr, "Migrating options file",
			"DoomRunner changed the location of "%optionsFileName%", where it stores your presets and other options. "
			%optionsFileName%" has been found in the old data directory \""%oldOptionsDir.path()%"\""
			" and will be automatically moved to the new data directory \""%newOptionsDir.path()%"\""
		);
		::logInfo() <<
			"NOTICE: Found "%optionsFileName%" in the old data directory \""%oldOptionsDir.path()%"\". "
			"Moving it to the new data directory \""%newOptionsDir.path()%"\"";

		oldOptionsDir.rename( optionsFileName, newOptionsFilePath );
	}
}

void MainWindow::initAppDataDir()
{
	// create a directory for application data, if it doesn't exist already
	appDataDir.setPath( os::getThisLauncherDataDir() );
	if (!appDataDir.exists())
	{
		appDataDir.mkpath(".");
	}

	// backward compatibility
 #define STANDARD_DIR( QtName ) QStandardPaths::writableLocation( QStandardPaths::QtName )
	moveOptionsFromOldDir( STANDARD_DIR( GenericDataLocation ),  appDataDir, defaultOptionsFileName );
	moveOptionsFromOldDir( STANDARD_DIR( AppConfigLocation ),    appDataDir, defaultOptionsFileName );
	moveOptionsFromOldDir( STANDARD_DIR( AppLocalDataLocation ), appDataDir, defaultOptionsFileName );
 #undef STANDARD_DIR

	optionsFilePath = appDataDir.filePath( defaultOptionsFileName );
	cacheFilePath = appDataDir.filePath( defaultCacheFileName );
	cacowardsTab->setDataFilePath( appDataDir.filePath( defaultCacowardsFileName ) );
	topWadsTab->setDataFilePath( appDataDir.filePath( defaultTopWadsFileName ) );

	initLocalLibrary();
}

void MainWindow::initLocalLibrary()
{
	localLibrary_ = std::make_unique< LocalLibrary >( appDataDir.filePath( LocalLibrary::defaultFileName() ) );

	QString error;
	if (!localLibrary_->load( &error ))
	{
		reportLibraryError( QStringLiteral("Could not load the local library: ") + error );
		return;
	}

	// A previous launcher run may have exited while a detached engine was still
	// running, or failed to write the receipt before closing. Credit any terminal
	// sessions it left behind; a running or malformed one is left untouched.
	reconcileDetachedSessions();
}

void MainWindow::appendToDownloaderLog( const QString & message )
{
	if (!downloaderLogView_)
		return;

	downloaderLogView_->appendPlainText(
		QString( "[%1] %2" ).arg( QDateTime::currentDateTime().toString( "HH:mm:ss" ), message )
	);
	if (QScrollBar * bar = downloaderLogView_->verticalScrollBar())
		bar->setValue( bar->maximum() );
}

void MainWindow::reportLibraryError( const QString & message )
{
	::logRuntimeError() << message;
	appendToDownloaderLog( QStringLiteral("Local library: ") + message );
}

void MainWindow::catalogueCacowardsArchive(
	const QString & archivePath, int archiveId, const QString & title, const QString & author, bool verified
){
	if (!localLibrary_ || archivePath.isEmpty())
		return;

	if (localLibrary_->isReadOnly())
	{
		reportLibraryError( QStringLiteral("The local library is read-only: ") + localLibrary_->errorString() );
		return;
	}

	LocalLibrary::ImportInfo import;
	import.path = archivePath;
	import.title = title;
	import.author = author;
	import.source = QStringLiteral("cacowards");
	import.collections = { QStringLiteral("Cacowards") };
	if (archiveId > 0)
		import.sourceId = QString::number( archiveId );

	QString error;
	if (localLibrary_->importDownload( import, &error ).isEmpty())
	{
		reportLibraryError(
			QStringLiteral("Could not add the Cacowards archive \"%1\" to the local library: %2")
				.arg( archivePath, error )
		);
		return;
	}

	appendToDownloaderLog(
		QStringLiteral("Local library: catalogued Cacowards archive \"%1\"%2.")
			.arg( archivePath, verified ? QStringLiteral(" (verified)") : QString() )
	);
}

void MainWindow::catalogueExtractedDir(
	const QString & dirPath, const QString & source, const QStringList & collections
){
	if (!localLibrary_ || dirPath.isEmpty())
		return;

	if (localLibrary_->isReadOnly())
	{
		reportLibraryError( QStringLiteral("The local library is read-only: ") + localLibrary_->errorString() );
		return;
	}

	const QString rootKey = LocalLibrary::pathKey( dirPath );
	if (rootKey.isEmpty())
	{
		reportLibraryError( QStringLiteral("Could not inspect extracted directory \"%1\".").arg( dirPath ) );
		return;
	}

	QStringList files;
	int remaining = maxLibraryScanEntries;
	collectLoadableFilesBounded( dirPath, rootKey, 0, remaining, files );

	QList< LocalLibrary::LocalImport > imports;
	imports.reserve( files.size() );
	for (const QString & filePath : files)
	{
		LocalLibrary::LocalImport import;
		import.path = filePath;
		import.title = QFileInfo( filePath ).completeBaseName();
		imports.append( import );
	}

	int importedCount = 0;
	QString error;
	if (!localLibrary_->importLocalPaths( imports, source, collections, &error ))
	{
		reportLibraryError(
			QStringLiteral("Could not add the extracted files from \"%1\" to the local library: %2")
				.arg( dirPath, error )
		);
	}
	else
	{
		importedCount = files.size();
	}

	if (remaining <= 0)
	{
		appendToDownloaderLog(
			QStringLiteral("Local library: stopped cataloguing \"%1\" after %2 entries; "
				"remaining files were not added.").arg( dirPath ).arg( maxLibraryScanEntries )
		);
	}

	if (importedCount > 0)
	{
		appendToDownloaderLog(
			QStringLiteral("Local library: catalogued %1 extracted file(s) from \"%2\".")
				.arg( importedCount ).arg( dirPath )
		);
	}
}

void MainWindow::catalogueDownloadedPath(
	const QString & path, const QString & source, const QStringList & collections
){
	if (!localLibrary_ || path.isEmpty())
		return;

	if (localLibrary_->isReadOnly())
	{
		reportLibraryError( QStringLiteral("The local library is read-only: ") + localLibrary_->errorString() );
		return;
	}

	const QFileInfo info( path );
	if (info.isDir())
	{
		catalogueExtractedDir( path, source, collections );
		return;
	}

	if (!info.isFile())
	{
		reportLibraryError( QStringLiteral("Downloaded output \"%1\" is not a file or directory.").arg( path ) );
		return;
	}

	LocalLibrary::ImportInfo import;
	import.path = path;
	import.title = info.completeBaseName();
	import.source = source;
	import.collections = collections;

	QString error;
	if (localLibrary_->importDownload( import, &error ).isEmpty())
	{
		reportLibraryError(
			QStringLiteral("Could not add downloaded file \"%1\" to the local library: %2").arg( path, error )
		);
		return;
	}

	appendToDownloaderLog( QStringLiteral("Local library: catalogued \"%1\".").arg( path ) );
}

// This is called when the window layout is initialized and widget sizes calculated,
// but before the window is physically shown (drawn for the first time).
// It is also called everytime the application is minimized to the task bar and then maximized again.
void MainWindow::showEvent( QShowEvent * event )
{
	if (windowAlreadyShown)
		return;
	windowAlreadyShown = true;

	initAppDataDir();

	// Options loading is now split into two phases.
	// The reason is that appearance settings and geometry need to be applied before the window is drawn
	// for the first time (so that the window does not appear white and then changes to dark or is moved/resized),
	// while the rest of the settings need to be loaded after the appearance settings are already visibly applied
	// (the window is already drawn with the loaded settings) so that the possible error message boxes are drawn
	// using the already changed appearance and over already changed main window.
	// That's why here, before the window appears for the first time, we read and parse the JSON file, extract
	// the appearance settings and geometry and apply it.
	// Then we let the window show with the modified settings, and only then load and apply the rest of the options,
	// and possibly open the initial setup dialog.

	if (fs::isValidFile( optionsFilePath ))
	{
		// read and parse the file
		parsedOptionsDoc = readOptions( optionsFilePath );

		// phase 1 - load app appearance and window geometry
		if (parsedOptionsDoc && parsedOptionsDoc->isValid())
		{
			loadAppearance( *parsedOptionsDoc, /*loadGeometry*/ true );
		}
	}

	// This must be called after the appearance settings are already loaded and applied,
	// because they might change application style, and that might change widget sizes.
	// Calling it in the onWindowShown() on the other hand, causes the window to briefly appear with the original layout
	// and then switch to the adjusted layout in the next frame.
	adjustUi();

	SuperClass::showEvent( event );

	// This will be called after the window is fully initialized and physically shown (drawn for the first time).
	QMetaObject::invokeMethod( this, &ThisClass::onWindowShown, Qt::ConnectionType::QueuedConnection );
}

// This is called after the window is fully initialized and physically shown (drawn for the first time).
void MainWindow::onWindowShown()
{
	// The potentially most expensive file-system operations like reading exe files are done here,
	// just to make sure the application doesn't hang before even showing anything.
	// It would be best to do this asynchronously, but there has not been any reported problems with is,
	// so it's probably fine.

	// cache needs to be loaded first, because loadOptions() already needs it
	if (fs::isValidFile( cacheFilePath ))
	{
		loadCache( cacheFilePath );
	}

	auto optionsDocDeleter = atScopeEndDo( [ this ](){ parsedOptionsDoc.reset(); } );  // delete when no longer needed

	if (fs::isValidFile( optionsFilePath ))
	{
		// phase 2 - load the rest of options
		if (parsedOptionsDoc && parsedOptionsDoc->isValid())
		{
			loadTheRestOfOptions( *parsedOptionsDoc );
		}
	}
	else  // this is a first run, perform an initial setup
	{
		runSetupDialog();
	}

	// integrate the loaded storage settings into the titles of options group-boxes
	updateOptionsGrpBoxTitles( settings );

	// if the presets are empty, add a default one so that users don't complain that they can't enter anything
	if (presetModel.isEmpty())
	{
		// This selects the new item, which invokes the callback, which enables the dependent widgets and calls restorePreset(...)
		wdg::appendItem( ui->presetListView, presetModel, { "Default" } );

		// automatically select those essential items (engine, IWAD, ...) that are alone in their list
		// This is done to make it as easy as possible for beginners who just downloaded GZDoom and Brutal Doom
		// and want to start it as easily as possible with no interest about all the other possibilities.
		autoselectItems();
	}

	// A preset must always be selected, otherwise the setting widgets would stay disabled.
	// Covers separator-only lists and any case where the load above left nothing selected.
	ensurePresetSelected();

	// Build the library snapshot once the restored presets and their selection are in place. Later model changes
	// are picked up by the connections in setupWorkspaceViews(), so this only needs to cover startup.
	refreshLibraryWorkspace();

	// make keyboard actions control the preset list by default, or the library browser when it was remembered
	if (libraryWorkspaceActive_)
		libraryWorkspace_->focusBrowser();
	else
		ui->presetListView->setFocus();

 #if IS_WINDOWS
	// Qt on Windows does not automatically follow OS preferences, so we have to monitor the OS settings for changes
	// and manually change our theme when it does.
	// Rather start this after loading options, because the MainWindow is blocked (is not updating) during the whole
	// options loading including any potential error messages, which if the theme is switched in the middle
	// might show in some kind of half-switched state.
	systemThemeWatcher.start();
 #endif

	if (settings.checkForUpdates)
	{
		updateChecker.checkForUpdates_async(
			/* result callback */[ this ]( UpdateChecker::Result result, QString /*errorDetail*/, QStringList versionInfo )
			{
				if (result == UpdateChecker::UpdateAvailable)
				{
					settings.checkForUpdates = showUpdateNotification( this, versionInfo, /*checkbox*/true );
				}
				// silently ignore the rest of the results, since nobody asked for anything
			}
		);
	}

	// setup an update timer
	startTimer( 1000 );
}

void MainWindow::timerEvent( QTimerEvent * event )  // called once per second
{
	SuperClass::timerEvent( event );

	tickCount++;

 #if IS_DEBUG_BUILD
	constexpr uint dirUpdateDelay = 8;
 #else
	constexpr uint dirUpdateDelay = 2;
 #endif

	if (tickCount % dirUpdateDelay == 0)
	{
		updateListsFromDirs();
	}

	if (tickCount % 10 == 0)
	{
		if (optionsNeedUpdate   // don't do unnecessary file writes when nothing has changed
		 && !optionsCorrupted)  // don't overwrite existing file with empty data, just because there was a syntax error
		{
			saveOptions( optionsFilePath );
			optionsNeedUpdate = false;
		}

		if (isCacheDirty())
		{
			saveCache( cacheFilePath );
		}
	}
}

void MainWindow::closeEvent( QCloseEvent * event )
{
	if (outputWindow_ && outputWindow_->isProcessActive())
	{
		// The non-modal output window owns a live child process. Destroying the window
		// would destroy the dialog and kill the engine, so never do that silently.
		const auto answer = QMessageBox::question(
			this, "Engine is still running",
			"The game engine is still running. Stop it before closing DoomRunner?",
			QMessageBox::Yes | QMessageBox::No,
			QMessageBox::No
		);
		if (answer != QMessageBox::Yes)
		{
			event->ignore();
			return;
		}

		// The engine may have finished (and the viewer may have been deleted) while the
		// modal prompt was open, so re-check before touching it.
		if (outputWindow_ && outputWindow_->isProcessActive())
		{
			outputWindow_->requestStop();
			event->ignore();
			return;
		}
		// It is no longer active; fall through and close normally.
	}

	// Reject any in-flight save-preview read instead of letting its result reach a widget that is going away.
	if (savePreview_)
		savePreview_->cancelPendingPreview();

	if (!optionsCorrupted)  // don't overwrite existing file with empty data, just because there was a syntax error
		saveOptions( optionsFilePath );

	if (isCacheDirty())
		saveCache( cacheFilePath );

 #if IS_WINDOWS
	systemThemeWatcher.stop(500);
 #endif

	SuperClass::closeEvent( event );
}

MainWindow::~MainWindow()
{
	if (savePreview_)
		savePreview_->cancelPendingPreview();
	delete ui;
}


//----------------------------------------------------------------------------------------------------------------------
// saving and loading user data

bool MainWindow::saveOptions( const QString & filePath )
{
	// This memeber is not updated regularly, because it is only needed for saving app state. Update it now.
	appearance.geometry = this->geometry();

	OptionsToSave opts =
	{
		// files
		engineModel.list(),
		iwadModel.list(),

		// options
		launchOpts,
		multOpts,
		gameOpts,
		compatOpts,
		videoOpts,
		audioOpts,
		globalOpts,

		// presets
		presetModel.fullList(),
		wdg::getSelectedItemIndex( ui->presetListView ),

		// global settings
		engineSettings,
		iwadSettings,
		mapSettings,
		modSettings,
		settings,

		appearance,
	    uiState,
	};

	QJsonDocument jsonDoc = serializeOptionsToJsonDoc( opts );

	return writeJsonToFile( jsonDoc, filePath, "options" );
}

std::unique_ptr< JsonDocumentCtx > MainWindow::readOptions( const QString & filePath )
{
	auto jsonDoc = readJsonFromFile( filePath, "options" );
	if (fs::isValidFile( filePath ) && (!jsonDoc || !jsonDoc->isValid()))  // file exists but couldn't be read or is not a valid JSON
	{
		optionsCorrupted = true;   // don't overwrite it, give user chance to fix it
	}
	return jsonDoc;
}

bool MainWindow::reloadOptions( const QString & filePath )
{
	auto jsonDoc = readOptions( filePath );
	if (!jsonDoc || !jsonDoc->isValid())
	{
		return false;
	}

	// Load appearance as last, so that possible loading errors are still displayed
	// using the current application style and colors to prevent unreadable error messages.

	loadTheRestOfOptions( *jsonDoc );

	loadAppearance( *jsonDoc, /*loadGeometry*/ false );

	return true;
}

void MainWindow::loadAppearance( const JsonDocumentCtx & optionsDoc, bool loadGeometry )
{
	AppearanceToLoad opts
	{
		appearance,
		uiState,
	};

	bool success = deserializeAppearanceFromJsonDoc( optionsDoc, opts, loadGeometry );
	if (!success)
	{
		return;
	}

	restoreAppearance( opts.appearance, loadGeometry );
	restoreUiState( opts.uiState );
}

void MainWindow::loadTheRestOfOptions( const JsonDocumentCtx & optionsDoc )
{
	// Some options can be read directly into the class members using references,
	// but the models can't, because the UI must be prepared for reseting its models first.
	OptionsToLoad opts
	{
		{},  // version

		// files - load into intermediate storage
		{},  // engines
		{},  // IWADs

		// options - load directly into this class members
		launchOpts,
		multOpts,
		gameOpts,
		compatOpts,
		videoOpts,
		audioOpts,
		globalOpts,

		// presets - read into intermediate storage
		{},  // presets
		{},  // selected preset

		// global settings - load directly into this class members
		engineSettings,
		iwadSettings,
		mapSettings,
		modSettings,
		settings,
	};

	bool success = deserializeOptionsFromJsonDoc( optionsDoc, opts );
	if (!success)
	{
		return;
	}

	restoreLoadedOptions( std::move(opts) );
}

int MainWindow::askForEngineInfoRefresh()
{
	QMessageBox messageBox( QMessageBox::Question, "Refresh engine properties",
		"In the previous version there were bugs in the auto-detection of the engine properties (config dir, data dir, family). "
		"Do you wish to automatically refresh these properties for all your engines?",
		QMessageBox::Yes | QMessageBox::No,
		this
	);

	messageBox.button( QMessageBox::Yes )->setText("Yes, auto-detect everything again");
	messageBox.button( QMessageBox::No )->setText("No, keep my own settings");

	int answer = messageBox.exec();

	return answer;
}

bool MainWindow::isCacheDirty() const
{
	return g_cachedExeInfo.isDirty()
	//	|| g_cachedWadInfo.isDirty()
	    || g_cachedPk3Info.isDirty()
	;
}

bool MainWindow::saveCache( const QString & filePath )
{
	QJsonObject jsRoot;
	jsRoot["exe_info"] = g_cachedExeInfo.serialize();
	//jsRoot["wad_info"] = g_cachedWadInfo.serialize();  // not needed, WAD parsing is probably faster than JSON parsing
	jsRoot["pk3_info"] = g_cachedPk3Info.serialize();

	QJsonDocument jsonDoc( jsRoot );
	return writeJsonToFile( jsonDoc, filePath, "file-info cache" );
}

bool MainWindow::loadCache( const QString & filePath )
{
	auto jsonDoc = readJsonFromFile( filePath, "file-info cache", IgnoreEmpty );
	if (!jsonDoc || !jsonDoc->isValid())
	{
		return false;
	}

	jsonDoc->enableErrorPopUps();

	JsonObjectCtx jsRoot = jsonDoc->getRootObject();
	if (!jsRoot.isValid())
	{
		return false;
	}

	if (JsonObjectCtx jsExeCache = jsRoot.getObject( "exe_info", AllowMissing ))
		g_cachedExeInfo.deserialize( jsExeCache );
	//if (JsonObjectCtx jsWadCache = jsRoot.getObject( "wad_info", AllowMissing ))
	//	doom::g_cachedWadInfo.deserialize( jsWadCache );  // not needed, WAD parsing is probably faster than JSON parsing
	if (JsonObjectCtx jsPk3Cache = jsRoot.getObject( "pk3_info", AllowMissing ))
		g_cachedPk3Info.deserialize( jsPk3Cache );

	return true;
}


//----------------------------------------------------------------------------------------------------------------------
// restoring stored options into the UI

void MainWindow::restoreLoadedOptions( OptionsToLoad && opts )
{
	// Restoring any stored options is tricky.
	// Every change of a selection, like  cmbBox->setCurrentIndex( stored.idx )  or  selectItemByIdx( stored.idx )
	// causes the corresponding callbacks to be called which in turn might cause some other stored value to be changed.
	// For example  ui->engineCmbBox->setCurrentIndex( idx )  calls  selectEngine( idx )  which might indirectly call
	// selectConfig( idx )  which will overwrite the stored selected config and we will then restore a wrong one.
	// The least complicated workaround seems to be simply setting a flag indicating that we are in the middle of
	// restoring saved options, and then prevent storing values when this flag is set.
	restoringOptionsInProgress = true;

	// preset must be deselected first, so that the cleared selections don't save in the selected preset
	wdg::deselectAllAndUnsetCurrent( ui->presetListView );

	// engines
	{
		ui->engineCmbBox->setCurrentIndex( -1 );  // if something is selected, this invokes the callback, which updates the dependent widgets

		disableSelectionCallbacks = true;  // prevent updating engine-dependent widgets back and forth

		// The previous versions auto-detected some engine info incorrectly and now it's persistently stored
		// inside the user's options. Ask him, if he wants to to re-detect all the previously auto-detected info.
		// Ask only once - remember the answer so it doesn't pop up on every launch.
		bool refreshAllAutoEngineInfo = false;
		if (!opts.globalOpts.engineRefreshAsked && opts.version < Version{1,9})
		{
			refreshAllAutoEngineInfo = askForEngineInfoRefresh() == QMessageBox::Yes;
			opts.globalOpts.engineRefreshAsked = true;
			scheduleSavingOptions( true );
		}

		engineModel.startCompleteUpdate();
		engineModel.assignList( std::move(opts.engines) );
		// The OptionsSerializer only saves and loads the engine info specified by the user,
		// the auto-detected properties must be loaded here.
		fillDerivedEngineInfo( engineModel, refreshAllAutoEngineInfo );
		engineModel.finishCompleteUpdate();       // if the list is not empty, this changes the engine index from -1 to 0,
		ui->engineCmbBox->setCurrentIndex( -1 );  // but we need it to stay -1

		disableSelectionCallbacks = false;

		// mark the default engine, if chosen
		int defaultIdx = findSuch( engineModel, [&]( const Engine & e ){ return e.getID() == engineSettings.defaultEngine; } );
		if (defaultIdx >= 0)
		{
			markItemAsDefault( engineModel[ defaultIdx ] );
		}
		else if (!engineSettings.defaultEngine.isEmpty())
		{
			reportUserError( "Default engine no longer exists",
				"Engine that was marked as default ("%engineSettings.defaultEngine%") was removed from engine list. "
				"Please select another one."
			);
		}
	}

	// IWADs
	{
		wdg::deselectAllAndUnsetCurrent( ui->iwadListView );  // if something is selected, this invokes the callback, which updates the dependent widgets

		if (iwadSettings.updateFromDir)
		{
			updateIWADsFromDir();  // populates the list from iwadSettings.dir
		}
		else
		{
			iwadModel.startCompleteUpdate();
			iwadModel.assignList( std::move(opts.iwads) );
			iwadModel.finishCompleteUpdate();
		}

		// mark the default IWAD, if chosen
		int defaultIdx = findSuch( iwadModel, [&]( const IWAD & i ){ return i.getID() == iwadSettings.defaultIWAD; } );
		if (defaultIdx >= 0)
		{
			markItemAsDefault( iwadModel[ defaultIdx ] );
		}
		else if (!iwadSettings.defaultIWAD.isEmpty())
		{
			reportUserError( "Default IWAD no longer exists",
				"IWAD that was marked as default ("%iwadSettings.defaultIWAD%") no longer exists. Please select another one." );
		}
	}

	// maps
	{
		wdg::deselectAllAndUnsetCurrent( ui->mapDirView );

		resetMapDirModelAndView();  // populates the list from mapSettings.dir (asynchronously)

		ui->mapDirView->toggleIcons( mapSettings.showIcons );
		mapModel.sort( mapSettings.sortColumn, mapSettings.sortOrder );
	}

	// mods
	{
		wdg::deselectAllAndUnsetCurrent( ui->modListView );

		modModel.startCompleteUpdate();
		modModel.clear();
		// mods will be restored to the UI, when a preset is selected
		modModel.finishCompleteUpdate();

		DialogWithPaths::lastUsedDir = modSettings.lastUsedDir;

		ui->modListView->toggleIcons( modSettings.showIcons );
	}

	// presets
	{
		wdg::deselectAllAndUnsetCurrent( ui->presetListView );  // this invokes the callback, which disables the dependent widgets

		presetModel.startCompleteUpdate();
		presetModel.assignList( std::move(opts.presets) );
		presetModel.finishCompleteUpdate();
	}

	// make sure all paths loaded from JSON are stored in correct format
	togglePathStyle( settings.pathStyle );

	// make sure the correct widgets are enabled/disabled according to the loaded storage settings, until a preset is selected
	togglePresetSubWidgets( nullptr );

	// load the last selected preset
	if (!opts.selectedPreset.isEmpty())
	{
		int selectedPresetIdx = findSuch( presetModel, [&]( const Preset & preset )
		                                               { return preset.name == opts.selectedPreset; } );
		if (selectedPresetIdx >= 0)
		{
			// This invokes the callback, which enables the dependent widgets and calls restorePreset(...)
			wdg::selectSetCurrentAndScrollTo( ui->presetListView, selectedPresetIdx );
		}
		else
		{
			reportUserError( "Preset no longer exists",
				"Preset that was selected last time ("%opts.selectedPreset%") no longer exists. Did you mess up with the options.json?" );
		}
	}

	// this must be done after the lists are already updated because we want to select existing items in combo boxes,
	//               and after preset loading because the preset will select engine and IWAD which will fill some combo boxes
	if (settings.launchOptsStorage == StoreGlobally)
		restoreLaunchAndMultOptions( launchOpts, multOpts );  // this clears items that are invalid

	if (settings.gameOptsStorage == StoreGlobally)
		restoreGameplayOptions( gameOpts );

	if (settings.compatOptsStorage == StoreGlobally)
		restoreCompatibilityOptions( compatOpts );

	if (settings.videoOptsStorage == StoreGlobally)
		restoreVideoOptions( videoOpts );

	if (settings.audioOptsStorage == StoreGlobally)
		restoreAudioOptions( audioOpts );

	restoreGlobalOptions( globalOpts );

	// Cacowards / IdGames tab settings are loaded from options *after* the tabs were created, so they must be re-applied here.
	applyCacowardsSettings();
	applyIdgamesSettings();
	applyTopWadsSettings();
	applyDownloaderLogSettings();

	restoringOptionsInProgress = false;

	// A preset must always exist and be selected, otherwise the settings widgets stay disabled.
	ensureAtLeastOnePreset();
	ensurePresetSelected();

	updateLaunchCommand();
}

void MainWindow::restorePreset( Preset & preset )
{
	// Restoring any stored options is tricky.
	// Every change of a selection, like  cmbBox->setCurrentIndex( stored.idx )  or  selectItemByIdx( stored.idx )
	// causes the corresponding callbacks to be called which in turn might cause some other stored value to be changed.
	// For example  ui->engineCmbBox->setCurrentIndex( idx )  calls  selectEngine( idx )  which might indirectly call
	// selectConfig( idx )  which will overwrite the stored selected config and we will then restore a wrong one.
	// The least complicated workaround seems to be simply setting a flag indicating that we are in the middle of
	// restoring saved options, and then prevent storing values when this flag is set.

	restoringPresetInProgress = true;

	// Don't update widgets that depend on files to load on every single change,
	// We will rather do it manually when all files to load are restored.
	restoringPresetFilesInProgress = true;

	restoreSelectedEngine( preset );

	restoreSelectedIWAD( preset );

	// Beware that when calling this from restoreLoadedOptions, the mapModel might not have been populated yet,
	// because it's done asynchronously in a separate thread. In that case this needs to be called again
	// in a callback connected to QFileSystem event, when the mapModel is finally populated.
	restoreSelectedMapPacks( preset );

	restoreSelectedMods( preset );

	restoringPresetFilesInProgress = false;

	// generate map names after all files to load are already restored but before restoring launch options
	updateMapNamesFromSelectedFiles();
	selectStartingMapFromSelectedFiles();

	// This must be restored before restoring any of the data files (configs, saves, demos, ...)
	// because these alt paths override the engine default data paths,
	// and restoring the data files expect the data paths to be in their final state.
	restoreAlternativePaths( preset );

	restoreSelectedConfig( preset );

	ui->mapsAfterModsChkBox->setChecked( preset.loadMapsAfterMods );

	if (settings.launchOptsStorage == StoreToPreset)
		restoreLaunchAndMultOptions( preset.launchOpts, preset.multOpts );  // this clears items that are invalid

	if (settings.gameOptsStorage == StoreToPreset)
		restoreGameplayOptions( preset.gameOpts );

	if (settings.compatOptsStorage == StoreToPreset)
		restoreCompatibilityOptions( preset.compatOpts );

	if (settings.videoOptsStorage == StoreToPreset)
		restoreVideoOptions( preset.videoOpts );

	if (settings.audioOptsStorage == StoreToPreset)
		restoreAudioOptions( preset.audioOpts );

	// restore additional command line arguments
	ui->presetCmdArgsLine->setText( preset.cmdArgs );

	// restore per-preset launcher tweaks
	// On a Steam Deck the engine is always launched via gamescope, so the toggle is forced on (and disabled).
	ui->gamescopeChkBox->setChecked( os::isSteamDeck() || preset.useGamescope );
	ui->gamescopeArgsLine->setText( preset.gamescopeArgs );

	restoreEnvVars( preset.envVars, ui->presetEnvVarTable );

	restoringPresetInProgress = false;

	updateLaunchCommand();
}

void MainWindow::restoreSelectedEngine( Preset & preset )
{
	int origIdx = ui->engineCmbBox->currentIndex();
	disableSelectionCallbacks = true;  // prevent unnecessary widget updates, they will be done in the end in a single step

	ui->engineCmbBox->setCurrentIndex( -1 );

	if (!preset.selectedEngine.isEmpty())  // the engine combo box might have been empty when creating this preset
	{
		int engineIdx = findSuch( engineModel, [&]( const Engine & engine )
		                                       { return engine.getID() == preset.selectedEngine; } );
		if (engineIdx >= 0)
		{
			ui->engineCmbBox->setCurrentIndex( engineIdx );

			QString selectedEnginePath = engineModel[ engineIdx ].executablePath;
			if (!fs::isValidFile( selectedEnginePath ))
			{
				// the engine is still in the list, but its executable is no longer reachable at the saved path
				ui->engineCmbBox->setCurrentIndex( -1 );
				preset.selectedEngine.clear();
				preset.compatOpts.compatMode = -1;  // compat mode is engine-specific so the previous mode is no longer valid
				highlightListItemAsInvalid( engineModel[ engineIdx ] );
				handleUnavailableEngine( preset, engineModel[ engineIdx ].name, selectedEnginePath );
			}
		}
		else
		{
			// the engine this preset references is no longer present in the engine list
			ui->engineCmbBox->setCurrentIndex( -1 );
			preset.selectedEngine.clear();
			preset.compatOpts.compatMode = -1;  // compat mode is engine-specific so the previous mode is no longer valid
			handleUnavailableEngine( preset, {}, {} );
		}
	}

	disableSelectionCallbacks = false;
	int newIdx = ui->engineCmbBox->currentIndex();

	// manually notify our class about the change, so that the preset and dependent widgets get updated
	// This is needed before configs, saves and demos are restored, so that the entries are ready to be selected from.
	if (newIdx != origIdx)
	{
		onEngineSelected( newIdx );
	}
}

// Called when the engine that a preset references is either missing from the engine list,
// or its executable path is no longer reachable. Offers the user to pick a replacement
// engine, or takes them to the Initial Setup dialog if there is nothing to pick from.
void MainWindow::handleUnavailableEngine( Preset & preset, const QString & missingName, const QString & missingPath )
{
	const QString engineDesc =
		(!missingName.isEmpty() || !missingPath.isEmpty())
			? QString( "The engine \"%1\" [%2] that this preset uses is no longer available." )
				.arg( missingName.isEmpty() ? QStringLiteral("<unnamed>") : missingName )
				.arg( missingPath )
			: QString( "The engine that this preset uses is no longer present in your engine list." );

	// collect the engines the user can choose from (ignore separators)
	QStringList engineLabels;
	QList< int > engineIndices;
	for (int i = 0; i < engineModel.size(); ++i)
	{
		const EngineInfo & engine = engineModel[ i ];
		if (engine.isSeparator)
			continue;
		engineLabels << QString( "%1  [%2]" ).arg( engine.name.isEmpty() ? QStringLiteral("<unnamed>") : engine.name ).arg( engine.executablePath );
		engineIndices << i;
	}

	// nothing to choose from -> take the user straight to the Initial Setup dialog
	if (engineLabels.isEmpty())
	{
		QMessageBox::information( this, "No engines configured",
			engineDesc + "\n\nNo engines are configured. You'll be taken to the Initial Setup dialog so you can add one." );
		runSetupDialog();
		return;  // the preset is left engine-less; the user can assign one from the engine selector
	}

	QMessageBox msgBox( QMessageBox::Question, "Engine no longer exists",
		engineDesc + "\n\nDo you want to select a different engine now?",
		QMessageBox::Yes | QMessageBox::No, this );
	msgBox.button( QMessageBox::Yes )->setText( "Select another engine" );
	msgBox.button( QMessageBox::No )->setText( "Don't use any engine" );
	if (msgBox.exec() != QMessageBox::Yes)
		return;

	bool ok = false;
	const QString chosen = QInputDialog::getItem( this, "Select another engine",
		"Which engine should this preset use?", engineLabels, 0, /*editable*/ false, &ok );
	if (!ok || chosen.isEmpty())
		return;

	const int chosenIdx = engineLabels.indexOf( chosen );
	if (chosenIdx < 0)
		return;

	preset.selectedEngine = engineModel[ engineIndices[ chosenIdx ] ].getID();
	ui->engineCmbBox->setCurrentIndex( engineIndices[ chosenIdx ] );
}

void MainWindow::restoreSelectedConfig( Preset & preset )
{
	int origIdx = ui->configCmbBox->currentIndex();
	disableSelectionCallbacks = true;  // prevent unnecessary widget updates, they will be done in the end in a single step

	ui->configCmbBox->setCurrentIndex( -1 );

	if (!configModel.isEmpty())  // the engine might have not been selected yet so the configs have not been loaded
	{
		int configIdx = findSuch( configModel, [&]( const ConfigFile & config )
		                                          { return config.fileName == preset.selectedConfig; } );
		if (configIdx >= 0)
		{
			ui->configCmbBox->setCurrentIndex( configIdx );

			// No sense to verify if this config file exists, the configModel has just been updated during
			// onEngineSelected(...), so there are only existing entries.
		}
		else
		{
			reportUserError( "Config no longer exists",
				"Config file selected for this preset ("%preset.selectedConfig%") no longer exists. "
				"Please select another one."
			);
			preset.selectedConfig.clear();
		}
	}

	disableSelectionCallbacks = false;
	int newIdx = ui->configCmbBox->currentIndex();

	// manually notify our class about the change, so that the preset and dependent widgets get updated
	if (newIdx != origIdx)
	{
		onConfigSelected( newIdx );
	}
}

void MainWindow::restoreSelectedIWAD( Preset & preset )
{
	int origIwadIdx = wdg::getSelectedItemIndex( ui->iwadListView );
	disableSelectionCallbacks = true;  // prevent unnecessary widget updates, they will be done in the end in a single step

	wdg::deselectAllAndUnsetCurrent( ui->iwadListView );

	if (!preset.selectedIWAD.isEmpty())  // the IWAD may have not been selected when creating this preset
	{
		int iwadIdx = findSuch( iwadModel, [&]( const IWAD & iwad ) { return iwad.path == preset.selectedIWAD; } );
		if (iwadIdx >= 0)
		{
			wdg::selectSetCurrentAndScrollTo( ui->iwadListView, iwadIdx );

			if (!fs::isValidFile( preset.selectedIWAD ))
			{
				reportUserError( "IWAD no longer exists",
					"IWAD selected for this preset ("%preset.selectedIWAD%") no longer exists. "
					"Please select another one."
				);
				highlightListItemAsInvalid( iwadModel[ iwadIdx ] );
			}
		}
		else
		{
			reportUserError( "IWAD no longer exists",
				"IWAD selected for this preset ("%preset.selectedIWAD%") no longer exists. "
				"Please select another one."
			);
			preset.selectedIWAD.clear();
		}
	}

	disableSelectionCallbacks = false;
	int newIwadIdx = wdg::getSelectedItemIndex( ui->iwadListView );

	// manually notify our class about the change, so that the preset and dependent widgets get updated
	// This is needed before launch options are restored, so that the map names are ready to be selected.
	if (newIwadIdx != origIwadIdx)
	{
		onIWADToggled( QItemSelection(), QItemSelection()/*TODO*/ );
	}
}

void MainWindow::restoreSelectedMapPacks( Preset & preset )
{
	auto origSelection = ui->mapDirView->selectionModel()->selection();
	disableSelectionCallbacks = true;  // prevent unnecessary widget updates, they will be done in the end in a single step

	QDir mapRootDir = mapModel.rootDirectory();

	wdg::deselectAllAndUnsetCurrent( ui->mapDirView );

	const QStringList mapPacksCopy = preset.selectedMapPacks;
	preset.selectedMapPacks.clear();  // clear the list in the preset and let it repopulate only with valid items
	preset.selectedMapPacks.reserve( mapPacksCopy.size() );
	for (const QString & path : mapPacksCopy)
	{
		QModelIndex mapIdx = mapModel.index( path );
		if (mapIdx.isValid() && fs::isInsideDir( mapRootDir, path ))
		{
			if (fs::isValidEntry( path ))
			{
				preset.selectedMapPacks.append( path );  // put back only items that are valid
				wdg::selectSetCurrentAndScrollTo( ui->mapDirView, mapIdx );
			}
			else
			{
				reportUserError( "Map pack no longer exists",
					"Map pack selected for this preset ("%path%") no longer exists."
				);
			}
		}
		else
		{
			reportUserError( "Map pack no longer exists",
				"Map pack selected for this preset ("%path%") couldn't be found in the map directory ("%mapRootDir.path()%")."
			);
		}
	}

	disableSelectionCallbacks = false;
	auto newSelection = ui->mapDirView->selectionModel()->selection();

	// manually notify our class about the change, so that the preset and dependent widgets get updated
	if (newSelection != origSelection)
	{
		onMapPackToggled( newSelection, QItemSelection()/*TODO*/ );
	}
}

void MainWindow::restoreSelectedMods( Preset & preset )
{
	wdg::deselectAllAndUnsetCurrent( ui->modListView );  // this actually doesn't call a toggle callback, because the list is checkbox-based

	modModel.startCompleteUpdate();
	clearButKeepAllocated( modModel );
	modModel.reserve( preset.mods.size() );
	for (Mod & mod : preset.mods)
	{
		modModel.append( mod );
		if ((!mod.isSeparator && !mod.isCmdArg) && !fs::isValidEntry( mod.path ))
		{
			// Let's just highlight it now, we will show warning when the user tries to launch it.
			//reportUserError( "Mod no longer exists",
			//	"A mod file \""%mod.path%"\" from this preset no longer exists. Please update it." );
			highlightListItemAsInvalid( modModel.last() );
		}
	}
	modModel.finishCompleteUpdate();
}

void MainWindow::restoreAlternativePaths( const Preset & preset )
{
	QString altPathFromPresetName = fs::sanitizePath_strict( preset.name );

	if (globalOpts.usePresetNameAsConfigDir)
		ui->altConfigDirLine->setText( altPathFromPresetName );
	else
		ui->altConfigDirLine->setText( preset.altPaths.configDir );

	if (globalOpts.usePresetNameAsSaveDir)
		ui->altSaveDirLine->setText( altPathFromPresetName );
	else
		ui->altSaveDirLine->setText( preset.altPaths.saveDir );

	if (globalOpts.usePresetNameAsDemoDir)
		ui->altDemoDirLine->setText( altPathFromPresetName );
	else
		ui->altDemoDirLine->setText( preset.altPaths.demoDir );

	if (globalOpts.usePresetNameAsScreenshotDir)
		ui->altScreenshotDirLine->setText( altPathFromPresetName );
	else
		ui->altScreenshotDirLine->setText( preset.altPaths.screenshotDir );
}

void MainWindow::restoreLaunchAndMultOptions( LaunchOptions & launchOpts, const MultiplayerOptions & multOpts )
{
	// launch mode
	switch (launchOpts.mode)
	{
	 case LaunchMode::LaunchMap:
		ui->launchMode_map->click();
		break;
	 case LaunchMode::LoadSave:
		ui->launchMode_savefile->click();
		break;
	 case LaunchMode::RecordDemo:
		ui->launchMode_recordDemo->click();
		break;
	 case LaunchMode::ReplayDemo:
		ui->launchMode_replayDemo->click();
		break;
	 case LaunchMode::ResumeDemo:
		ui->launchMode_resumeDemo->click();
		break;
	 default:
		ui->launchMode_default->click();
		break;
	}

	// details of launch mode
	ui->mapCmbBox->setCurrentIndex( ui->mapCmbBox->findText( launchOpts.mapName ) );
	if (!launchOpts.saveFile.isEmpty())
	{
		int saveFileIdx = findSuch( saveModel, [&]( const SaveFile & save )
		                                       { return save.fileName == launchOpts.saveFile; } );
		ui->saveFileCmbBox->setCurrentIndex( saveFileIdx );

		if (saveFileIdx < 0)
		{
			reportUserError( "Save file no longer exists",
				"Save file \""%launchOpts.saveFile%"\" no longer exists. Please select another one."
			);
			launchOpts.saveFile.clear();  // if previous index was -1, callback is not called, so we clear the invalid item manually
		}
	}
	ui->mapCmbBox_demo->setCurrentIndex( ui->mapCmbBox_demo->findText( launchOpts.mapName_demo ) );
	ui->demoFileLine_record->setText( launchOpts.demoFile_record );
	ui->demoFileLine_resume->setText( launchOpts.demoFile_resumeTo );
	if (!launchOpts.demoFile_replay.isEmpty())
	{
		int demoFileIdx = findSuch( demoModel, [&]( const DemoFile & demo )
		                                       { return demo.fileName == launchOpts.demoFile_replay; } );
		ui->demoFileCmbBox_replay->setCurrentIndex( demoFileIdx );

		if (demoFileIdx < 0)
		{
			reportUserError( "Demo file no longer exists",
				"Demo file \""%launchOpts.demoFile_replay%"\" no longer exists. Please select another one."
			);
			launchOpts.demoFile_replay.clear();  // if previous index was -1, callback is not called, so we clear the invalid item manually
		}
	}
	if (!launchOpts.demoFile_resumeFrom.isEmpty())
	{
		int demoFileIdx = findSuch( demoModel, [&]( const DemoFile & demo )
		                                       { return demo.fileName == launchOpts.demoFile_resumeFrom; } );
		ui->demoFileCmbBox_resume->setCurrentIndex( demoFileIdx );

		if (demoFileIdx < 0)
		{
			reportUserError( "Demo file no longer exists",
				"Demo file \""%launchOpts.demoFile_resumeFrom%"\" no longer exists. Please select another one."
			);
			launchOpts.demoFile_resumeFrom.clear();  // if previous index was -1, callback is not called, so we clear the invalid item manually
		}
	}

	// multiplayer
	ui->multiplayerGrpBox->setChecked( multOpts.isMultiplayer );
	ui->multRoleCmbBox->setCurrentIndex( int( multOpts.multRole ) );
	ui->hostnameLine->setText( multOpts.hostName );
	ui->portSpinBox->setValue( multOpts.port );
	ui->netModeCmbBox->setCurrentIndex( int( multOpts.netMode ) );
	ui->gameModeCmbBox->setCurrentIndex( int( multOpts.gameMode ) );
	ui->playerCountSpinBox->setValue( int( multOpts.playerCount ) );
	ui->teamDmgSpinBox->setValue( multOpts.teamDamage );
	ui->timeLimitSpinBox->setValue( int( multOpts.timeLimit ) );
	ui->fragLimitSpinBox->setValue( int( multOpts.fragLimit ) );
	ui->playerNameLine->setText( multOpts.playerName );
	if (multOpts.playerColor.isValid())
		wdg::setButtonColor( ui->playerColorBtn, multOpts.playerColor );

	// loading toggles
	ui->noAutoLoadChkBox->setChecked( launchOpts.noAutoLoad );
	ui->noAutoExecChkBox->setChecked( launchOpts.noAutoExec );
	ui->allowDuplicatesChkBox->setChecked( launchOpts.allowDuplicates );
	ui->useGamepadChkBox->setChecked( launchOpts.useGamepad );
}

void MainWindow::restoreGameplayOptions( const GameplayOptions & opts )
{
	ui->skillCmbBox->setCurrentIndex( opts.skillIdx - 1 );
	if (opts.skillIdx < Skill::Custom)
		ui->skillSpinBox->setValue( opts.skillIdx );
	else
		ui->skillSpinBox->setValue( opts.skillNum );

	ui->noMonstersChkBox->setChecked( opts.noMonsters );
	ui->fastMonstersChkBox->setChecked( opts.fastMonsters );
	ui->monstersRespawnChkBox->setChecked( opts.monstersRespawn );
	ui->pistolStartChkBox->setChecked( opts.pistolStart );
	ui->allowCheatsChkBox->setChecked( opts.allowCheats );
	ui->gameplayTimeLimitSpinBox->setValue( int( opts.timeLimit ) );
	ui->turboSpinBox->setValue( int( opts.turbo ) );
	ui->playerClassLine->setText( opts.playerClass );
}

void MainWindow::restoreCompatibilityOptions( const CompatibilityOptions & opts )
{
	int compatModeIdx = opts.compatMode + 1;  // first item is reserved for indicating no selection
	if (compatModeIdx < 0 || compatModeIdx >= ui->compatModeCmbBox->count())
	{
		// engine might have been removed, or its family was changed by the user
		logLogicError() << "Stored compat mode ("<<opts.compatMode<<") is out of bounds of the current combo-box content";
		return;
	}
	ui->compatModeCmbBox->setCurrentIndex( compatModeIdx );

	compatOptsCmdArgs = CompatOptsDialog::getCmdArgsFromOptions( opts );
}

void MainWindow::restoreVideoOptions( const VideoOptions & opts )
{
	if (opts.monitorIdx < ui->monitorCmbBox->count())
		ui->monitorCmbBox->setCurrentIndex( opts.monitorIdx );
	if (opts.resolutionX > 0)
		ui->resolutionXLine->setText( QString::number( opts.resolutionX ) );
	if (opts.resolutionY > 0)
		ui->resolutionYLine->setText( QString::number( opts.resolutionY ) );
	ui->showFpsChkBox->setChecked( opts.showFPS );
	ui->rendererCmbBox->setCurrentIndex( qBound( 0, opts.rendererIdx, ui->rendererCmbBox->count() - 1 ) );
	ui->fullscreenChkBox->setChecked( opts.fullscreen );
	ui->vsyncChkBox->setChecked( opts.vsync );
	ui->widescreenChkBox->setChecked( opts.widescreen );
	ui->maxFpsSpinBox->setValue( int( opts.maxFps ) );
}

void MainWindow::restoreAudioOptions( const AudioOptions & opts )
{
	ui->noSoundChkBox->setChecked( opts.noSound );
	ui->noSfxChkBox->setChecked( opts.noSFX );
	ui->noMusicChkBox->setChecked( opts.noMusic );
	ui->sfxVolumeSpinBox->setValue( opts.sfxVolume );
	ui->musicVolumeSpinBox->setValue( opts.musicVolume );
	ui->sampleRateSpinBox->setValue( int( opts.sampleRate ) );
	ui->outputBackendCmbBox->setCurrentIndex( ui->outputBackendCmbBox->findText( opts.outputBackend ) < 0 ? 0 : ui->outputBackendCmbBox->findText( opts.outputBackend ) );
}

void MainWindow::restoreGlobalOptions( const GlobalOptions & opts )
{
	ui->altConfigDirPresetChkBox->setChecked( opts.usePresetNameAsConfigDir );
	ui->altSaveDirPresetChkBox->setChecked( opts.usePresetNameAsSaveDir );
	ui->altDemoDirPresetChkBox->setChecked( opts.usePresetNameAsDemoDir );
	ui->altScreenshotDirPresetChkBox->setChecked( opts.usePresetNameAsScreenshotDir );

	ui->globalCmdArgsLine->setText( opts.cmdArgs );
	ui->cmdPrefixLine->setText( opts.cmdPrefix );

	restoreEnvVars( opts.envVars, ui->globalEnvVarTable );
}

void MainWindow::restoreEnvVars( const EnvVars & envVars, QTableWidget * table )
{
	disableEnvVarsCallbacks = true;

	for (const auto & envVar : envVars)
	{
		int newRowIdx = table->rowCount();
		table->insertRow( newRowIdx );
		table->setItem( newRowIdx, EnvVarsColumn::VarName, new QTableWidgetItem( envVar.name ) );
		table->setItem( newRowIdx, EnvVarsColumn::VarValue, new QTableWidgetItem( envVar.value ) );
	}

	disableEnvVarsCallbacks = false;
}

void MainWindow::restoreAppearance( const AppearanceSettings & appearance, bool restoreGeometry )
{
	// set style first, on Windows it may be overriden by color scheme
	if (!appearance.appStyle.isNull())
		themes::setAppStyle( appearance.appStyle );

	if (IS_WINDOWS || appearance.colorScheme != ColorScheme::SystemDefault)
		themes::setAppColorScheme( appearance.colorScheme );

	if (appearance.uiScale != 1.0)
		themes::applyUiScale( appearance.uiScale );

	if (restoreGeometry)
	{
		restoreWindowGeometry( appearance.geometry );
	}
}

void MainWindow::restoreWindowGeometry( const WindowGeometry & geometry )
{
	auto newGeometry = this->geometry();  // start with the current geometry and update it with the values we have

	if (geometry.x != INT_MIN && geometry.y != INT_MIN)  // our internal marker that the coordinates have not been read properly
	{
		if (areScreenCoordinatesValid( geometry.x, geometry.y ))  // move the window only if the coordinates make sense
		{
			newGeometry.moveTo( geometry.x, geometry.y );
		}
		else
		{
			logInfo() << "Invalid coordinates detected ("<<geometry.x<<","<<geometry.y<<"), leaving window at the default position";
		}
	}

	if (geometry.width > 0 && geometry.height > 0)
	{
		newGeometry.setSize({ geometry.width, geometry.height });
	}

	// Make sure the window fits the current screen, so that a geometry saved on a larger
	// monitor does not leave part of the window off-screen (common on small screens like the Steam Deck).
	if (const QScreen * screen = QGuiApplication::screenAt( newGeometry.center() ))
	{
		const QRect avail = screen->availableGeometry();
		newGeometry.setWidth(  qMin( newGeometry.width(),  avail.width() ) );
		newGeometry.setHeight( qMin( newGeometry.height(), avail.height() ) );
		if (newGeometry.right()  > avail.right())
			newGeometry.moveLeft( avail.right() - newGeometry.width() + 1 );
		if (newGeometry.bottom() > avail.bottom())
			newGeometry.moveTop( avail.bottom() - newGeometry.height() + 1 );
	}

	this->setGeometry( newGeometry );
}

void MainWindow::setupWorkspaceViews()
{
	classicWorkspace_ = takeCentralWidget();
	if (!classicWorkspace_)
		return;

	workspaceStack_ = new QStackedWidget( this );
	libraryWorkspace_ = new LibraryWorkspace( workspaceStack_ );

	workspaceStack_->addWidget( classicWorkspace_ );
	workspaceStack_->addWidget( libraryWorkspace_ );
	setCentralWidget( workspaceStack_ );
	workspaceStack_->setCurrentWidget( classicWorkspace_ );

	// Remember the shortcut that belongs to the classic launch button. It is removed while the library is
	// active, so F10 cannot launch whatever preset the hidden classic page still has selected.
	launchBtnShortcut_ = ui->launchBtn->shortcut();

	QMenu * viewMenu = new QMenu( "View", this );
	ui->mainMenu->insertMenu( ui->aboutAction, viewMenu );

	QActionGroup * viewGroup = new QActionGroup( this );
	viewGroup->setExclusive( true );

	classicViewAction_ = viewMenu->addAction( "Classic" );
	classicViewAction_->setCheckable( true );
	classicViewAction_->setToolTip( "Show the original preset editor" );
	viewGroup->addAction( classicViewAction_ );

	libraryViewAction_ = viewMenu->addAction( "Library" );
	libraryViewAction_->setCheckable( true );
	libraryViewAction_->setToolTip( "Show the DoomLauncher-inspired preset browser" );
	viewGroup->addAction( libraryViewAction_ );

	connect( classicViewAction_, &QAction::triggered, this, [ this ](){ setLibraryWorkspaceActive( false ); } );
	connect( libraryViewAction_, &QAction::triggered, this, [ this ](){ setLibraryWorkspaceActive( true ); } );

	// The workspace only emits these for an explicit Play/Edit press with a valid visible selection.
	connect( libraryWorkspace_, &LibraryWorkspace::playRequested, this, &ThisClass::onLibraryPlayRequested );
	connect( libraryWorkspace_, &LibraryWorkspace::editRequested, this, &ThisClass::onLibraryEditRequested );

	// Keep the library snapshot in sync with every kind of change the preset model can report. The refresh is
	// coalesced, so a bulk edit (which emits many signals) still results in only one rebuild per event loop turn.
	auto scheduleRefresh = [ this ](){ scheduleLibraryWorkspaceRefresh(); };
	connect( &presetModel, &QAbstractItemModel::dataChanged,  this, scheduleRefresh );
	connect( &presetModel, &QAbstractItemModel::rowsInserted, this, scheduleRefresh );
	connect( &presetModel, &QAbstractItemModel::rowsRemoved,  this, scheduleRefresh );
	connect( &presetModel, &QAbstractItemModel::rowsMoved,    this, scheduleRefresh );
	connect( &presetModel, &QAbstractItemModel::modelReset,   this, scheduleRefresh );
	connect( &presetModel, &QAbstractItemModel::layoutChanged, this, scheduleRefresh );

	classicViewAction_->setChecked( true );
}

void MainWindow::setLibraryWorkspaceActive( bool active, bool persist )
{
	if (!workspaceStack_ || !libraryWorkspace_)
		return;

	libraryWorkspaceActive_ = active;
	QWidget * page = active ? static_cast< QWidget * >( libraryWorkspace_ ) : classicWorkspace_;
	workspaceStack_->setCurrentWidget( page );
	classicViewAction_->setChecked( !active );
	libraryViewAction_->setChecked( active );
	ui->launchBtn->setShortcut( active ? QKeySequence() : launchBtnShortcut_ );
	uiState.showLibraryWorkspace = active;

	if (active)
	{
		// The classic selection can change without any model signal, so rebuild the snapshot on every entry.
		refreshLibraryWorkspace();
		syncLibraryLaunchState();
		libraryWorkspace_->focusBrowser();
	}

	if (persist)
		scheduleSavingOptions();
}

void MainWindow::refreshLibraryWorkspace()
{
	if (!libraryWorkspace_)
		return;

	librarySnapshotRevision_ = presetModelRevision_;

	const auto & presets = presetModel.fullList();

	QList< LibraryWorkspace::Entry > entries;
	entries.reserve( int( presets.size() ) );
	int selectedSourceRow = -1;

	for (qsize_t i = 0; i < presets.size(); ++i)
	{
		const Preset & preset = presets[ i ];

		if (preset.isSeparator)
			continue;

		if (&preset == selectedPreset)
			selectedSourceRow = int( i );

		// Show the engine's display name when it is still in the engine list, otherwise the saved identifier.
		QString engineName = preset.selectedEngine;
		if (!preset.selectedEngine.isEmpty())
		{
			int engineIdx = findSuch( engineModel, [ & ]( const Engine & engine )
			                                         { return engine.getID() == preset.selectedEngine; } );
			if (engineIdx >= 0)
				engineName = engineModel[ engineIdx ].name;
		}

		// Map packs and checked mods in the order the engine receives them. Command arguments are not files
		// and separators are not content, so both are omitted. File names are shown, not internal paths.
		QStringList mapFiles;
		mapFiles.reserve( preset.selectedMapPacks.size() );
		for (const QString & mapPath : preset.selectedMapPacks)
		{
			const QString fileName = QFileInfo( mapPath ).fileName();
			if (!fileName.isEmpty())
				mapFiles.append( fileName );
		}

		QStringList modFiles;
		modFiles.reserve( preset.mods.size() );
		for (const Mod & mod : preset.mods)
		{
			if (mod.isSeparator || !mod.checked || mod.isCmdArg)
				continue;
			QString fileName = mod.name;
			if (fileName.isEmpty())
				fileName = QFileInfo( mod.path ).fileName();
			if (!fileName.isEmpty())
				modFiles.append( fileName );
		}

		const QStringList loadOrder = preset.loadMapsAfterMods ? modFiles + mapFiles : mapFiles + modFiles;

		entries.append( LibraryWorkspace::Entry{
			int( i ), preset.name, engineName, preset.selectedIWAD, loadOrder
		} );
	}

	libraryWorkspace_->setEntries( entries, selectedSourceRow );
}

void MainWindow::scheduleLibraryWorkspaceRefresh()
{
	++presetModelRevision_;

	// While the library is hidden there is nothing to repaint; entering it rebuilds the snapshot from scratch.
	if (!libraryWorkspaceActive_)
		return;

	if (libraryRefreshScheduled_)
		return;

	libraryRefreshScheduled_ = true;
	QTimer::singleShot( 0, this, [ this ]()
	{
		libraryRefreshScheduled_ = false;
		if (libraryWorkspaceActive_ && librarySnapshotRevision_ != presetModelRevision_)
			refreshLibraryWorkspace();
	} );
}

bool MainWindow::selectPresetForLibraryAction( int sourceRow )
{
	if (!libraryWorkspace_ || !libraryWorkspaceActive_)
		return false;

	// The library row is opaque and only valid for the snapshot it was built from. If the model has
	// changed since, the row may now point at a different preset, so refuse instead of guessing.
	if (librarySnapshotRevision_ != presetModelRevision_)
		return false;

	const auto & fullList = presetModel.fullList();
	if (sourceRow < 0 || qsize_t( sourceRow ) >= fullList.size())
		return false;

	const Preset & target = fullList[ sourceRow ];
	if (target.isSeparator)
		return false;

	const Preset * targetPtr = &target;

	// Map the source row to the classic view's (possibly filtered) projection by address. Names may
	// repeat, so identity is the only safe key.
	auto findFilteredRow = [ this, targetPtr ]() -> int
	{
		const auto & filtered = presetModel.filteredList();
		for (int i = 0; i < int( filtered.size() ); ++i)
		{
			if (filtered[ i ] == targetPtr)
				return i;
		}
		return -1;
	};

	int filteredRow = findFilteredRow();

	// The classic search can hide the target. Clearing the search is only done for this explicit action,
	// through the same UI path the user would take, and the exact target is re-resolved afterwards.
	if (filteredRow < 0 && presetSearchPanel && !presetSearchPanel->searchPhrase().isEmpty())
	{
		presetSearchPanel->setSearchPhrase( QString() );  // emits synchronously and restores the projection
		filteredRow = findFilteredRow();
	}

	if (filteredRow < 0)
		return false;

	const QModelIndex targetIndex = presetModel.index( filteredRow, 0 );
	if (!targetIndex.isValid())
		return false;

	QItemSelectionModel * selectionModel = ui->presetListView->selectionModel();
	if (!selectionModel)
		return false;

	// Replace the whole selection in a single command. The generic select helper only adds to the current
	// selection, so a different preset that was already selected in the classic list stayed selected too
	// and the editor then reported "Multiple items selected". ClearAndSelect swaps the selection atomically,
	// so no empty selection is ever observed by onPresetToggled().
	const int origHorizontalPos = ui->presetListView->horizontalScrollBar()->value();
	selectionModel->setCurrentIndex(
		targetIndex,
		QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows );

	// Selecting through the classic list runs onPresetToggled(), which restores the preset into the widgets.
	ui->presetListView->scrollTo( targetIndex, QAbstractItemView::PositionAtCenter );
	ui->presetListView->horizontalScrollBar()->setValue( origHorizontalPos );

	// Verify the precise target after the synchronous selection signals; never fall back to another preset.
	if (selectedPreset != targetPtr)
		return false;

	// The classic editor requires exactly one selected preset; anything else would trip its multi-select guard.
	const QList< int > selectedRows = wdg::getSelectedItemIndexes( ui->presetListView );
	return selectedRows.size() == 1 && selectedRows.first() == filteredRow;
}

void MainWindow::onLibraryPlayRequested( int presetIndex )
{
	if (!libraryWorkspaceActive_ || launchInProgress_)
		return;

	if (!selectPresetForLibraryAction( presetIndex ))
	{
		reportUserError( "Cannot play preset",
			"The selected preset is no longer available in the form the library displayed. "
			"Refresh the library and try again." );
		return;
	}

	// Stay in the library; executeLaunchCommand() performs its own guard and all normal launch checks.
	executeLaunchCommand();
}

void MainWindow::onLibraryEditRequested( int presetIndex )
{
	if (!libraryWorkspaceActive_)
		return;

	if (!selectPresetForLibraryAction( presetIndex ))
	{
		reportUserError( "Cannot edit preset",
			"The selected preset is no longer available in the form the library displayed. "
			"Refresh the library and try again." );
		return;
	}

	// Return to the classic editor, on the Files tab, with the preset list focused and the target selected.
	setLibraryWorkspaceActive( false );
	ui->tabWidget->setCurrentIndex( 0 );
	ui->presetListView->setFocus( Qt::OtherFocusReason );
}

void MainWindow::syncLibraryLaunchState()
{
	if (libraryWorkspace_)
		libraryWorkspace_->setLaunchEnabled( !launchInProgress_ );
}

void MainWindow::restoreUiState( const UIState & state )
{
	restoreSearchPanel( presetSearchPanel, state.presetSearch );

	if (state.hideMapHelpLabel)
		ui->mapDirHelpLabel->setHidden( true );

	setLibraryWorkspaceActive( state.showLibraryWorkspace, /*persist*/ false );
}

void MainWindow::restoreSearchPanel( SearchPanel * panel, const SearchState & state )
{
	panel->setExpanded( state.panelExpanded );
	//panel->setSearchPhrase( state.phrase );
	panel->toggleCaseSensitive( state.caseSensitive );
	panel->toggleUseRegex( state.useRegex );
}


//----------------------------------------------------------------------------------------------------------------------
// dialogs

void MainWindow::runAboutDialog()
{
	AboutDialog dialog( this, settings.checkForUpdates );

	dialog.exec();

	scheduleSavingOptions( settings.checkForUpdates != dialog.checkForUpdates );
	settings.checkForUpdates = dialog.checkForUpdates;
}

void MainWindow::runSetupDialog()
{
	// The dialog gets a copy of all the required data and when it's confirmed, we copy them back.
	// This allows the user to cancel all the changes he made without having to manually revert them.
	// Secondly, this removes all the problems with data synchronization like dangling pointers
	// or that previously selected items in the view no longer exist.
	// And thirdly, we no longer have to split the data itself from the logic of displaying them.

	SetupDialog dialog(
		this,
		pathConvertor,
		engineSettings,
		engineModel.list(),
		iwadSettings,
		iwadModel.list(),
		mapSettings,
		modSettings,
		settings,
		appearance
	);

	int code = dialog.exec();

	// update the data only if user clicked Ok
	if (code == QDialog::Accepted)
	{
		// write down the previously selected items
		auto currentEngine = wdg::getCurrentItemID( ui->engineCmbBox, engineModel );
		auto currentIWAD = wdg::getCurrentItemID( ui->iwadListView, iwadModel );
		auto selectedIWAD = wdg::getSelectedItemID( ui->iwadListView, iwadModel );

		// prevent unnecessary updates when an engine or IWAD is deselected and then the same one selected again.
		disableSelectionCallbacks = true;

		// deselect the items
		wdg::unsetCurrentItem( ui->engineCmbBox );
		wdg::deselectAllAndUnsetCurrent( ui->iwadListView );

		// make sure all data and indexes are invalidated and no longer used
		engineModel.startCompleteUpdate();
		iwadModel.startCompleteUpdate();

		// update our data from the dialog
		engineSettings = std::move( dialog.engineSettings );
		engineModel.assignList( std::move( dialog.engineModel.list() ) );  // SetupDialog guarantees the EngineInfo is fully initialized
		iwadSettings = std::move( dialog.iwadSettings );
		iwadModel.assignList( std::move( dialog.iwadModel.list() ) );
		mapSettings = std::move( dialog.mapSettings );
		modSettings = std::move( dialog.modSettings );
		settings = std::move( dialog.settings );
		appearance = std::move( dialog.appearance );
		themes::applyUiScale( appearance.uiScale );  // make sure the whole main window is rescaled
		// The Initial Setup dialog is modal and can cover the main window (e.g. fullscreen
		// on the Steam Deck), so its font change reaches the blocked main window late.
		// Re-apply after the dialog is fully closed, while the main window is visible.
		QTimer::singleShot( 0, this, [ this ] { themes::applyUiScale( appearance.uiScale ); } );

		// update all stored paths
		togglePathStyle( settings.pathStyle );
		currentEngine = pathConvertor.convertPath( currentEngine );
		currentIWAD = pathConvertor.convertPath( currentIWAD );
		selectedIWAD = pathConvertor.convertPath( selectedIWAD );

		// notify the widgets to re-draw their content
		engineModel.finishCompleteUpdate();
		iwadModel.finishCompleteUpdate();
		resetMapDirModelAndView();
		cacowardsTab->setMapSourceDir( mapSettings.dir );
		idgamesTab->setMapSourceDir( mapSettings.dir );
		topWadsTab->setMapSourceDir( mapSettings.dir );

		// select back the previously selected items
		wdg::setCurrentItemByID( ui->engineCmbBox, engineModel, currentEngine );
		wdg::setCurrentItemByID( ui->iwadListView, iwadModel, currentIWAD );
		wdg::selectItemByID( ui->iwadListView, iwadModel, selectedIWAD );

		disableSelectionCallbacks = false;

		// Regardless whether the index of the selected items actually changed or whether they still exist,
		// we have to call these callbacks, because their content (e.g. config dir) might have changed,
		// and we need to update all the widgets dependent on that content.
		onEngineSelected( wdg::getCurrentItemIndex( ui->engineCmbBox ) );
		onIWADToggled( QItemSelection(), QItemSelection()/*TODO*/ );

		scheduleSavingOptions();
		updateLaunchCommand();
	}
}

void MainWindow::runOptsStorageDialog()
{
	// The dialog gets a copy of all the required data and when it's confirmed, we copy them back.
	// This allows the user to cancel all the changes he made without having to manually revert them.

	OptionsStorageDialog dialog( this, settings );

	int code = dialog.exec();

	// update the data only if user clicked Ok
	if (code == QDialog::Accepted)
	{
		settings.assign( dialog.storageSettings );

		scheduleSavingOptions();

		updateOptionsGrpBoxTitles( settings );

		ui->launchModeGrpBox->setEnabled( selectedPreset || settings.launchOptsStorage != StoreToPreset );
		ui->gameplayGrpBox->setEnabled( selectedPreset || settings.gameOptsStorage != StoreToPreset );
		ui->compatGrpBox->setEnabled( selectedPreset || settings.compatOptsStorage != StoreToPreset );
		ui->multiplayerGrpBox->setEnabled( shouldEnableMultiplayerGrpBox( settings, selectedPreset, selectedEngine ) );
		ui->videoGrpBox->setEnabled( selectedPreset || settings.videoOptsStorage != StoreToPreset );
		ui->audioGrpBox->setEnabled( selectedPreset || settings.audioOptsStorage != StoreToPreset );
	}
}

void MainWindow::runGameOptsDialog()
{
	GameplayOptions & activeGameOpts = activeGameplayOptions();

	GameOptsDialog dialog( this, activeGameOpts );

	int code = dialog.exec();

	// update the data only if user clicked Ok
	if (code == QDialog::Accepted)
	{
		activeGameOpts.assign( dialog.gameplayDetails );
		scheduleSavingOptions();
		updateLaunchCommand();
	}
}

void MainWindow::runCompatOptsDialog()
{
	CompatibilityOptions & activeCompatOpts = activeCompatOptions();

	CompatOptsDialog dialog( this, activeCompatOpts );

	int code = dialog.exec();

	// update the data only if user clicked Ok
	if (code == QDialog::Accepted)
	{
		activeCompatOpts.assign( dialog.compatDetails );
		// cache the command line args string, so that it doesn't need to be regenerated on every command line update
		compatOptsCmdArgs = CompatOptsDialog::getCmdArgsFromOptions( dialog.compatDetails );
		scheduleSavingOptions();
		updateLaunchCommand();
	}
}

void MainWindow::runPlayerColorDialog()
{
	MultiplayerOptions & activeMultOpts = activeMultiplayerOptions();

	QColorDialog dialog( activeMultOpts.playerColor, this );

	int code = dialog.exec();

	// update the data only if user clicked Ok
	if (code == QDialog::Accepted && dialog.selectedColor() != activeMultOpts.playerColor)
	{
		activeMultOpts.playerColor = dialog.selectedColor();
		wdg::setButtonColor( ui->playerColorBtn, activeMultOpts.playerColor );
		scheduleSavingOptions();
		updateLaunchCommand();
	}
}

QString MainWindow::createNewDMB()
{
	DMBEditor editor(
		ui->modListView, pathConvertor, modSettings.lastUsedDir, modSettings.showIcons, settings.wrapLinesInTxtViewer,
		{}
	);

	int code = editor.exec();

	if (code != QDialog::Accepted || editor.savedFilePath.isEmpty())  // dialog cancelled or saving the file failed
	{
		return {};
	}

	modSettings.lastUsedDir = lastUsedDir = editor.takeLastUsedDir();
	settings.wrapLinesInTxtViewer = editor.wrapLinesInTxtViewer;

	return editor.savedFilePath;
}

QStringList MainWindow::addExistingDMB()
{
	QStringList filePaths = DialogWithPaths::selectFiles( this, "Mod Bundle", {},
		makeFileDialogFilter( "Doom Mod Bundles", { dmb::fileSuffix } )
		+ "All files (*)"
	);

	if (filePaths.isEmpty())  // user probably clicked cancel
	{
		return {};
	}

	modSettings.lastUsedDir = DialogWithPaths::lastUsedDir;

	return filePaths;
}

DMBEditor::Result MainWindow::editDMB( QString filePath )
{
	DMBEditor editor(
		ui->modListView, pathConvertor, modSettings.lastUsedDir, modSettings.showIcons, settings.wrapLinesInTxtViewer,
		std::move(filePath)
	);

	int code = editor.exec();

	if (code != QDialog::Accepted)
	{
		return { DMBEditor::Outcome::Cancelled, {} };
	}

	modSettings.lastUsedDir = lastUsedDir = editor.takeLastUsedDir();
	settings.wrapLinesInTxtViewer = editor.wrapLinesInTxtViewer;

	return { editor.outcome, std::move( editor.savedFilePath ) };
}

void MainWindow::openCurrentEngineDataDir()
{
	if (!selectedEngine)
	{
		reportUserError( "No engine selected", "You haven't selected any engine." );
		return;
	}

	os::openDirectoryWindow( selectedEngine->dataDir );  // errors are handled inside
}

void MainWindow::cloneCurrentEngineConfigFile()
{
	QDir configDir( activeConfigDir ); configDir.makeAbsolute();
	QFileInfo oldConfig;

	if (selectedConfig)
	{
		// use the selected config file as the original
		oldConfig.setFile( configDir.filePath( selectedConfig->fileName ) );
	}
	else if (selectedEngine)
	{
		// use the engine's default config file as the original
		QDir defaultConfigDir( selectedEngine->configDir ); defaultConfigDir.makeAbsolute();
		oldConfig.setFile( defaultConfigDir.filePath( selectedEngine->defaultConfigFileName() ) );
	}
	else
	{
		reportLogicError( {}, "No config or engine selected", "This button should be disabled without config and engine." );
	}

	if (!oldConfig.exists())  // it can't be a directory, because the combox is only filled with files
	{
		reportUserError( "Invalid config selected", "This config file no longer exists, please select another one." );
		return;
	}

	NewConfigDialog dialog( this, oldConfig );

	int code = dialog.exec();

	// perform the action only if user clicked Ok
	if (code != QDialog::Accepted)
	{
		return;
	}

	QString oldConfigPath = oldConfig.filePath();
	QString newConfigPath = configDir.filePath( fs::ensureFileSuffix( dialog.newConfigName, oldConfig.suffix() ) );
	if (!configDir.exists() && !configDir.mkdir("."))
	{
		reportRuntimeError( "Error creating directory", "Couldn't create directory \""%configDir.path()%"\". Check permissions." );
		return;
	}
	if (!QFile::copy( oldConfigPath, newConfigPath ))
	{
		reportRuntimeError( "Error copying file", "Couldn't create file \""%newConfigPath%"\". Check permissions." );
		return;
	}

	// regenerate config list so that we can select it
	updateConfigFilesFromDir();

	// select the new file automatically for convenience
	QString newConfigName = fs::getFileNameFromPath( newConfigPath );
	int newConfigIdx = findSuch( configModel, [&]( const ConfigFile & cfg ) { return cfg.fileName == newConfigName; } );
	if (newConfigIdx >= 0)
	{
		ui->configCmbBox->setCurrentIndex( newConfigIdx );
	}
}


//----------------------------------------------------------------------------------------------------------------------
// menu actions

void MainWindow::onAboutActionTriggered()
{
	runAboutDialog();
}

void MainWindow::onSetupActionTriggered()
{
	runSetupDialog();
}

void MainWindow::onOptsStorageActionTriggered()
{
	runOptsStorageDialog();
}

void MainWindow::onLocalLibraryActionTriggered()
{
	if (!localLibrary_)
	{
		reportUserError( "Local library is not available",
			"The local library has not been initialized yet. Try again after the main window has fully loaded." );
		return;
	}

	// A failed load leaves the store read-only and remembers why.  The dialog shows this error and keeps the
	// non-mutating actions available so the user can inspect or reveal existing records.
	const QString loadError = localLibrary_->isLoaded() ? QString() : localLibrary_->errorString();

	showLocalLibraryDialog( this, *localLibrary_, loadError,
		[ this ]( const QString & path ){ addLocalFileToSelectedPreset( path ); }
	);
}

void MainWindow::onExportToScriptTriggered()
{
	exportPresetToScript();
}

void MainWindow::onExportToShortcutTriggered()
{
	exportPresetToShortcut();
}

/*
void MainWindow::onImportFromScriptTriggered()
{
	importPresetFromScript();
}
*/


//----------------------------------------------------------------------------------------------------------------------
// item selection

/// Automatically selects essential items (like engine or IWAD) marked as default, or those that are alone in their list.
void MainWindow::autoselectItems()
{
	if (ui->engineCmbBox->currentIndex() < 0)
	{
		if (engineModel.size() == 1)
		{
			// automatically select engine that is alone in the list
			// This is done to make it as easy as possible for beginners who just downloaded GZDoom and Brutal Doom
			// and want to start it as easily as possible with no interest about all the other possibilities.
			ui->engineCmbBox->setCurrentIndex( 0 );
		}
		else
		{
			// select engine marked as default
			int defaultIdx = findSuch( engineModel, [&]( const Engine & e ){ return e.getID() == engineSettings.defaultEngine; } );
			if (defaultIdx >= 0)
				ui->engineCmbBox->setCurrentIndex( defaultIdx );
		}
	}

	if (!wdg::isSomethingSelected( ui->iwadListView ))
	{
		if (iwadModel.size() == 1)
		{
			wdg::selectAndSetCurrentByIndex( ui->iwadListView, 0 );
		}
		else
		{
			// select IWAD marked as default
			int defaultIdx = findSuch( iwadModel, [&]( const IWAD & i ){ return i.getID() == iwadSettings.defaultIWAD; } );
			if (defaultIdx >= 0)
				wdg::selectAndSetCurrentByIndex( ui->iwadListView, defaultIdx );
		}
	}
}

void MainWindow::onPresetToggled( const QItemSelection & /*selected*/, const QItemSelection & /*deselected*/ )
{
	selectedPreset = wdg::getSelectedItem( ui->presetListView, presetModel );

	// Optimization: Ignore these calls when the presets are being moved around (for example reordered by the user),
	//               the presets would get loaded and unloaded back and forth.
	if (ui->presetListView->isDragAndDropInProgress())
		return;

	if (selectedPreset && !selectedPreset->isSeparator)
	{
		togglePresetSubWidgets( selectedPreset );  // enable all widgets that contain preset settings
		restorePreset( *selectedPreset );  // load the content of the selected preset into the other widgets
	}
	else  // the preset was deselected using CTRL (or a separator got selected)
	{
		// We never want the launcher to end up with no preset selected, otherwise the settings widgets
		// become disabled and the user is stuck. Re-select the first usable preset to rescue the state.
		// (Skip this while the list is being bulk-modified or options restored - the caller fixes it up then.)
		if (!suppressPresetSelectionRescue_ && !restoringOptionsInProgress)
		{
			ensurePresetSelected();
			// the re-selection fires onPresetToggled again, which will enable the widgets and restore the preset
		}
		else
		{
			togglePresetSubWidgets( nullptr );  // disable the widgets so that user can't enter data that would not be saved anywhere
			clearPresetSubWidgets();  // clear the other widgets that display the content of the preset
		}
	}
}

void MainWindow::ensureAtLeastOnePreset()
{
	// Separators don't count as usable presets.
	bool hasUsablePreset = false;
	for (int i = 0; i < presetModel.size(); ++i)
	{
		if (!presetModel[ i ].isSeparator)
		{
			hasUsablePreset = true;
			break;
		}
	}

	if (hasUsablePreset)
		return;

	// recreate the last preset, so that the user always has something to work with
	Preset dummy( "Dummy preset" );

	// appending internally deselects and re-selects the list, which would run our selection rescue again
	const bool wasSuppressed = suppressPresetSelectionRescue_;
	suppressPresetSelectionRescue_ = true;
	wdg::appendItem( ui->presetListView, presetModel, dummy );  // appends and selects it (already selected by the append)
	suppressPresetSelectionRescue_ = wasSuppressed;

	scheduleSavingOptions( true );
}

void MainWindow::ensurePresetSelected()
{
	if (selectedPreset && !selectedPreset->isSeparator)
		return;

	for (int i = 0; i < presetModel.size(); ++i)
	{
		if (!presetModel[ i ].isSeparator)
		{
			// selecting fires onPresetToggled again, which enables the widgets and restores the preset;
			// suppress our rescue while the view re-selects so it doesn't recurse
			const bool wasSuppressed = suppressPresetSelectionRescue_;
			suppressPresetSelectionRescue_ = true;
			wdg::selectSetCurrentAndScrollTo( ui->presetListView, i );
			suppressPresetSelectionRescue_ = wasSuppressed;
			return;
		}
	}

	// no usable preset exists - create one
	ensureAtLeastOnePreset();
}

// Enables UI elements whose state is stored in a preset,
// or disables them and clears their current content
void MainWindow::togglePresetSubWidgets( const Preset * selectedPreset )
{
	// We don't need to disable every widget individually, disabling their parent group box disables them all.

	// Files tab

	ui->engineGrpBox->setEnabled( selectedPreset != nullptr );
	ui->configGrpBox->setEnabled( selectedPreset != nullptr );
	ui->iwadGrpBox->setEnabled( selectedPreset != nullptr );
	ui->mapGrpBox->setEnabled( selectedPreset != nullptr );
	ui->modGrpBox->setEnabled( selectedPreset != nullptr );

	ui->presetCmdArgsLine->setEnabled( selectedPreset != nullptr );
	// gamescope is always used on a Steam Deck, so there's nothing to toggle there
	ui->gamescopeChkBox->setEnabled( selectedPreset != nullptr && !os::isSteamDeck() );
	ui->gamescopeArgsLine->setEnabled( selectedPreset != nullptr );

	// Launch Options tab

	ui->launchModeGrpBox->setEnabled( selectedPreset || settings.launchOptsStorage != StoreToPreset );
	ui->gameplayGrpBox->setEnabled( selectedPreset || settings.gameOptsStorage != StoreToPreset );
	ui->compatGrpBox->setEnabled( selectedPreset || settings.compatOptsStorage != StoreToPreset );
	ui->multiplayerGrpBox->setEnabled( shouldEnableMultiplayerGrpBox( settings, selectedPreset, selectedEngine ) );

	// Alt Paths tab

	ui->altPathsGrpBox->setEnabled( selectedPreset != nullptr );

	// Video/Audio tab

	ui->videoGrpBox->setEnabled( selectedPreset || settings.videoOptsStorage != StoreToPreset );
	ui->audioGrpBox->setEnabled( selectedPreset || settings.audioOptsStorage != StoreToPreset );

	// Environment tab

	ui->presetEnvVarsGrpBox->setEnabled( selectedPreset != nullptr );
}

void MainWindow::clearPresetSubWidgets()
{
	// Files tab

	ui->engineCmbBox->setCurrentIndex( -1 );
	// configs, map names, saves and demos will be cleared and deselected automatically

	wdg::deselectAllAndUnsetCurrent( ui->iwadListView );
	wdg::deselectAllAndUnsetCurrent( ui->mapDirView );
	wdg::deselectAllAndUnsetCurrent( ui->modListView );
	modModel.startCompleteUpdate();
	modModel.clear();
	modModel.finishCompleteUpdate();

	ui->presetCmdArgsLine->clear();
	ui->gamescopeChkBox->setChecked( false );
	ui->gamescopeArgsLine->clear();

	// Launch Options tab

	if (settings.launchOptsStorage == StoreToPreset)
	{
		ui->launchMode_default->click();
		ui->noAutoLoadChkBox->setChecked( false );
		ui->noAutoExecChkBox->setChecked( false );
		ui->allowDuplicatesChkBox->setChecked( false );
		ui->useGamepadChkBox->setChecked( false );
	}

	if (settings.gameOptsStorage == StoreToPreset)
	{
		ui->noMonstersChkBox->setChecked( false );
		ui->fastMonstersChkBox->setChecked( false );
		ui->monstersRespawnChkBox->setChecked( false );
		ui->pistolStartChkBox->setChecked( false );
		ui->allowCheatsChkBox->setChecked( false );
		ui->gameplayTimeLimitSpinBox->setValue( 0 );
		ui->turboSpinBox->setValue( 0 );
		ui->playerClassLine->clear();
	}

	if (settings.compatOptsStorage == StoreToPreset)
	{
		ui->compatModeCmbBox->setCurrentIndex( 0 );  // there is always an empty item on index 0
	}

	if (settings.launchOptsStorage == StoreToPreset)
	{
		ui->multiplayerGrpBox->setChecked( false );
	}

	// Alt Paths tab

	ui->altConfigDirLine->clear();
	ui->altSaveDirLine->clear();
	ui->altDemoDirLine->clear();
	ui->altScreenshotDirLine->clear();

	// Video/Audio tab

	if (settings.videoOptsStorage == StoreToPreset)
	{
		ui->monitorCmbBox->setCurrentIndex( 0 );
		ui->resolutionXLine->clear();
		ui->resolutionYLine->clear();
		ui->showFpsChkBox->setChecked( false );
		ui->rendererCmbBox->setCurrentIndex( 0 );
		ui->fullscreenChkBox->setChecked( false );
		ui->vsyncChkBox->setChecked( false );
		ui->widescreenChkBox->setChecked( false );
		ui->maxFpsSpinBox->setValue( 0 );
	}

	if (settings.audioOptsStorage == StoreToPreset)
	{
		ui->noSoundChkBox->setChecked( false );
		ui->noSfxChkBox->setChecked( false );
		ui->noMusicChkBox->setChecked( false );
		ui->sfxVolumeSpinBox->setValue( 1.0 );
		ui->musicVolumeSpinBox->setValue( 1.0 );
		ui->sampleRateSpinBox->setValue( 0 );
		ui->outputBackendCmbBox->setCurrentIndex( 0 );
	}

	// Environment tab

	ui->presetEnvVarTable->clearContents();  // clear() also clears the column names
}

void MainWindow::onEngineSelected( int index )
{
	selectedEngine = wdg::getItemByRowIndex( engineModel, index );

	if (disableSelectionCallbacks)
		return;

	const QString & engineID = selectedEngine ? selectedEngine->getID() : emptyString;

	bool storageModified = STORE_TO_CURRENT_PRESET_IF_SAFE( .selectedEngine, engineID );

	// engine has changed -> from now on rebase engine config/data paths to the new dirs, if empty it will rebase to the current dir
	QString engineDefaultDataDir = selectedEngine ? selectedEngine->dataDir : emptyString;
	// setup rebasers for alternative data dirs, but keep the path style of the configured dirs
	// use the same parent dir for all alt dirs, so that everything related to a preset is together in a single dir
	altConfigDirRebaser.setTargetDirAndPathStyle( engineDefaultDataDir );
	altSaveDirRebaser.setTargetDirAndPathStyle( engineDefaultDataDir );
	altDemoDirRebaser.setTargetDirAndPathStyle( engineDefaultDataDir );
	altScreenshotDirRebaser.setTargetDirAndPathStyle( engineDefaultDataDir );

	// update active config/data dirs
	activeConfigDir = getActiveConfigDir( selectedEngine, ui->altConfigDirLine->text() );
	activeSaveDir = getActiveSaveDir( selectedEngine, selectedIWAD, ui->altSaveDirLine->text() );
	activeDemoDir = getActiveDemoDir( selectedEngine, ui->altDemoDirLine->text() );
	activeScreenshotDir = getActiveScreenshotDir( selectedEngine, ui->altScreenshotDirLine->text() );

	// only allow editing, if the engine supports specifying map by its name
	bool supportsCustomMapNames = selectedEngine ? selectedEngine->supportsCustomMapNames() : false;
	ui->mapCmbBox->setEditable( supportsCustomMapNames );
	ui->mapCmbBox_demo->setEditable( supportsCustomMapNames );

	// update related UI elements
	toggleAndClearEngineDependentWidgets( selectedEngine );

	// reload lists from the new engine data paths
	updateConfigFilesFromDir();
	updateSaveFilesFromDir();
	updateDemoFilesFromDir();
	// engine capabilities determine what map names and compatibility modes we can offer
	updateMapNamesFromSelectedFiles();
	updateCompatModes();

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::toggleAndClearEngineDependentWidgets( const EngineInfo * engine )
{
	ui->engineDirBtn->setEnabled( true );  // always enabled, it opens the Initial Setup dialog
	toggleAndDeselect( ui->configCmbBox, shouldEnableConfigCmbBox( engine ) );
	ui->configCloneBtn->setEnabled( shouldEnableConfigCloneBtn( engine ) );

	LaunchMode mode = getLaunchModeFromUI();
	bool multEnabled = ui->multiplayerGrpBox->isChecked();
	int multRole = ui->multRoleCmbBox->currentIndex();

	ui->pistolStartChkBox->setEnabled( shouldEnablePistolStart( mode, engine ) );
	ui->allowCheatsChkBox->setEnabled( shouldEnableAllowCheats( mode, engine ) );
	ui->gameOptsBtn->setEnabled( shouldEnableGameOptsBtn( mode, engine ) );
	ui->compatOptsBtn->setEnabled( shouldEnableCompatOptsBtn( mode, engine ) );
	bool enableCompatModeSelector = shouldEnableCompatModeCmbBox( mode, engine );
	ui->compatModeLabel->setEnabled( enableCompatModeSelector );
	ui->compatModeCmbBox->setEnabled( enableCompatModeSelector );
	toggleAndUncheck( ui->multiplayerGrpBox, shouldEnableMultiplayerGrpBox( settings, selectedPreset, engine ) );

	bool enableNetMode = shouldEnableNetModeCmbBox( multEnabled, multRole, engine );
	ui->netModeLabel->setEnabled( enableNetMode );
	ui->netModeCmbBox->setEnabled( enableNetMode );
	bool enablePlayerCount = shouldEnablePlayerCount( multEnabled, multRole, engine );
	ui->playerCountLabel->setEnabled( enablePlayerCount );
	ui->playerCountSpinBox->setEnabled( enablePlayerCount );
	bool enablePlayerCustomization = shouldEnablePlayerCustomization( multEnabled, engine );
	ui->playerNameLabel->setEnabled( enablePlayerCustomization );
	ui->playerNameLine->setEnabled( enablePlayerCustomization );
	ui->playerColorLabel->setEnabled( enablePlayerCustomization );
	ui->playerColorBtn->setEnabled( enablePlayerCustomization );

	bool enableAltConfigDir = shouldEnableAltConfigDir( engine, ui->altConfigDirPresetChkBox->isChecked() );
	ui->altConfigDirLine->setEnabled( enableAltConfigDir );
	ui->altConfigDirBtn->setEnabled( enableAltConfigDir );
	bool enableAltSaveDir = shouldEnableAltSaveDir( engine, ui->altSaveDirPresetChkBox->isChecked() );
	ui->altSaveDirLine->setEnabled( enableAltSaveDir );
	ui->altSaveDirBtn->setEnabled( enableAltSaveDir );
	bool enableAltDemoDir = shouldEnableAltDemoDir( engine, ui->altDemoDirPresetChkBox->isChecked() );
	ui->altDemoDirLine->setEnabled( enableAltDemoDir );
	ui->altDemoDirBtn->setEnabled( enableAltDemoDir );
	bool enableAltScreenshotDir = shouldEnableAltScreenshotDir( engine, ui->altScreenshotDirPresetChkBox->isChecked() );
	ui->altScreenshotDirLine->setEnabled( enableAltScreenshotDir );
	ui->altScreenshotDirBtn->setEnabled( enableAltScreenshotDir );

	// "Show FPS" and monitor selection are passed as ZDoom-style "+cvar" arguments and are not supported
	// by PrBoom-based and other non-ZDoom ports (they would reject the argument and fail to start).
	ui->monitorCmbBox->setEnabled( engine && engine->supportsMonitorSelection() );
	ui->showFpsChkBox->setEnabled( engine && engine->supportsShowFps() );

	// These video/audio and renderer settings are also passed as ZDoom "+cvar"/renderer arguments
	// that PrBoom/MBF-based ports (woof, nugget-doom, eternity, ...) don't understand.
	bool zdoomStyleVidSnd = engine && engine->supportsZDoomStyleSettings();
	ui->fullscreenChkBox->setEnabled( zdoomStyleVidSnd );
	ui->vsyncChkBox->setEnabled( zdoomStyleVidSnd );
	ui->widescreenChkBox->setEnabled( zdoomStyleVidSnd );
	ui->maxFpsSpinBox->setEnabled( zdoomStyleVidSnd );
	ui->rendererCmbBox->setEnabled( zdoomStyleVidSnd );
	ui->sfxVolumeSpinBox->setEnabled( zdoomStyleVidSnd );
	ui->musicVolumeSpinBox->setEnabled( zdoomStyleVidSnd );
	ui->sampleRateSpinBox->setEnabled( zdoomStyleVidSnd );
	ui->outputBackendCmbBox->setEnabled( zdoomStyleVidSnd );

	// Helion and similar ports don't support the following options.
	ui->resolutionXLine->setEnabled( engine && engine->supportsResolution() );
	ui->resolutionYLine->setEnabled( engine && engine->supportsResolution() );
	ui->noSoundChkBox->setEnabled( engine && engine->supportsNoSound() );
	ui->noSfxChkBox->setEnabled( engine && engine->supportsNoSfx() );

	// Resume demo uses -recordfromto, which Helion does not support.
	ui->launchMode_resumeDemo->setEnabled( !engine || engine->supportsResumeDemo() );
}

void MainWindow::onConfigSelected( int index )
{
	// at index 0 there is an empty placeholder to allow deselecting config
	selectedConfig = index > 0 && index < configModel.size() ? &configModel[ index ] : nullptr;

	if (disableSelectionCallbacks)
		return;

	const QString & configFileName = selectedConfig ? selectedConfig->fileName : emptyString;

	bool storageModified = STORE_TO_CURRENT_PRESET_IF_SAFE( .selectedConfig, configFileName );

	/*if (selectedConfig)
	{
		QString configPath = fs::getPathFromFileName( getConfigDir(), configFileName );
	}*/

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onIWADToggled( const QItemSelection & /*selected*/, const QItemSelection & /*deselected*/ )
{
	selectedIWAD = wdg::getSelectedItem( ui->iwadListView, iwadModel );

	if (disableSelectionCallbacks)
		return;

	const QString & iwadPath = selectedIWAD ? selectedIWAD->path : emptyString;

	bool storageModified = STORE_TO_CURRENT_PRESET_IF_SAFE( .selectedIWAD, iwadPath );

	// activeSaveDir may depend on IWAD -> update it
	activeSaveDir = getActiveSaveDir( selectedEngine, selectedIWAD, ui->altSaveDirLine->text() );

	updateSaveFilesFromDir();   // IWAD determines the directory in which the save files and demo files are stored
	updateDemoFilesFromDir();
	updateMapNamesFromSelectedFiles();   // IWAD determines the maps we can choose from, we must reload the combo-box
	selectStartingMapFromSelectedFiles();

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onMapPackToggled( const QItemSelection & /*selected*/, const QItemSelection & /*deselected*/ )
{
	selectedMapPacks = getSelectedMapPacks();

	if (disableSelectionCallbacks)
		return;

	/*bool storageModified =*/ STORE_TO_CURRENT_PRESET_IF_SAFE( .selectedMapPacks, selectedMapPacks );

	// expand the parent directory nodes that are collapsed
	const auto selectedRows = wdg::getSelectedRows( ui->mapDirView );
	for (const QModelIndex & index : selectedRows)
		wdg::expandParentsOfNode( ui->mapDirView, index );

	// map packs can contain custom map names and custom starting map -> update the corresponding combo-boxes
	updateMapNamesFromSelectedFiles();
	selectStartingMapFromSelectedFiles();

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onModDataChanged( int row, int count, const QVector<int> & roles )
{
	auto updateEachModifiedModInPreset = [ this, row, count ]( const auto & updateMod )
	{
		if (selectedPreset && !restoringPresetInProgress)
		{
			for (int idx = row; idx < row + count; idx++)
			{
				updateMod( selectedPreset->mods[ idx ], modModel[ idx ] );
			}
		}
	};

	if (roles.contains( Qt::CheckStateRole ))  // check state of some checkboxes changed
	{
		// update the current preset
		updateEachModifiedModInPreset( []( Mod & presetMod, const Mod & changedMod )
		{
			presetMod.checked = changedMod.checked;
		});
	}
	else if (roles.contains( Qt::EditRole ))  // name of separator or data of custom cmd argument changed
	{
		// update the current preset
		updateEachModifiedModInPreset( []( Mod & presetMod, const Mod & changedMod )
		{
			presetMod.name = changedMod.name;
		});
	}

	// mods can contain custom map names and custom starting map -> update the corresponding combo-boxes
	if (canAnyOfTheModsContainMapNames( modModel.list(), row, count ))
	{
		updateMapNamesFromSelectedFiles();
		selectStartingMapFromSelectedFiles();
	}

	scheduleSavingOptions( true );  // we can assume options storage was modified, otherwise this callback wouldn't be called
	updateLaunchCommand();
}

void MainWindow::onIWADDoubleClicked( const QModelIndex & index )
{
	const QString & filePath = iwadModel[ index.row() ].path;

	showTxtDescriptionFor( this, filePath, "IWAD description", settings.wrapLinesInTxtViewer );
}

void MainWindow::onMapPackDoubleClicked( const QModelIndex & index )
{
	QFileInfo fileInfo( mapModel.filePath( index ) );

	if (fileInfo.isDir())
	{
		return;
	}

	if (fileInfo.suffix() == dmb::fileSuffix)
	{
		editDMB( fileInfo.filePath() );

		updateLaunchCommand();
	}
	else
	{
		showTxtDescriptionFor( this, fileInfo.filePath(), "map description", settings.wrapLinesInTxtViewer );
	}
}

void MainWindow::onModDoubleClicked( const QModelIndex & index )
{
	QFileInfo fileInfo( modModel[ index.row() ].path );

	if (fileInfo.isDir())
	{
		return;
	}

	if (fileInfo.suffix() == dmb::fileSuffix)
	{
		if (!PathChecker::checkItemFilePath( modModel[ index.row() ], true, "selected Mod Bundle", "" ))
		{
			return;  // do not open the dialog for non-existing file
		}

		auto result = editDMB( fileInfo.filePath() );

		// update the mod list
		if (result.outcome == DMBEditor::Outcome::SavedAsNew)
		{
			Mod newDMB( result.savedFilePath, /*checked*/true );

			modModel.startAppendingItems( 1 );
			modModel.append( newDMB );
			modModel.finishAppendingItems();

			// add it also to the current preset
			if (selectedPreset)
			{
				selectedPreset->mods.append( newDMB );
			}

			scheduleSavingOptions();
		}
		else if (result.outcome == DMBEditor::Outcome::Deleted)
		{
			modModel.startRemovingItems( index.row(), 1 );
			modModel.removeAt( index.row() );
			modModel.finishRemovingItems();

			// remove it also from the current preset
			if (selectedPreset)
			{
				selectedPreset->mods.removeAt( index.row() );
			}

			scheduleSavingOptions();
		}

		updateLaunchCommand();
	}
	else
	{
		showTxtDescriptionFor( this, fileInfo.filePath(), "mod description", settings.wrapLinesInTxtViewer );
	}
}

void MainWindow::onEngineDirBtnClicked()
{
	// the folder button next to the engine selector opens the Initial Setup dialog,
	// where the user can add and configure the engines
	runSetupDialog();
}

void MainWindow::onCloneConfigBtnClicked()
{
	cloneCurrentEngineConfigFile();
}

void MainWindow::onMapDirUpdated( const QString & path )
{
	// the QFileSystemModel mapModel has finally updated its content from mapSettings.dir
	if (path == pathConvertor.getAbsolutePath( mapSettings.dir ))
	{
		// idiotic workaround, because Qt never stops surprising me with its stupidity.
		//
		// The QFileSystemModel::directoryLoaded signal is supposed to indicate the mapModel is fully loaded,
		// but still when we call mapModel.index( path ), it returns a zeroed-out model index with incorrect row number.
		// This is a desperate attempt to call restoreSelectedMapPacks() when the mapModel.index( path ) finally starts
		// returning valid indexes so that we can select the right items in the view.
		QTimer::singleShot( 0, nullptr, [ this ]()
		{
			if (selectedPreset)
			{
				// now we can finally select the right items in the map pack view
				restoreSelectedMapPacks( *selectedPreset );
			}
		});
	}
}


//----------------------------------------------------------------------------------------------------------------------
// preset list manipulation

static uint getHighestDefaultPresetNameIndex( const PtrList< Preset > & presetList )
{
	uint maxIndex = 0;
	static const QRegularExpression defaultPresetRegex("Preset(\\d+)");
	for (const Preset & preset : presetList)
	{
		auto match = defaultPresetRegex.match( preset.name );
		if (match.hasMatch())
		{
			bool isInt;
			uint index = match.captured(1).toUInt( &isInt );
			if (isInt && index > maxIndex)
				maxIndex = index;
		}
	}
	return maxIndex;
}

void MainWindow::presetAdd()
{
	uint presetNum = getHighestDefaultPresetNameIndex( presetModel.fullList() ) + 1;

	int appendedIdx = wdg::appendItem( ui->presetListView, presetModel, { "Preset"+QString::number( presetNum ) } );

	// clear the widgets to represent an empty preset
	// the widgets must be cleared AFTER the new preset is added and selected, otherwise it will clear the prev preset
	clearPresetSubWidgets();

	// try to select the essential items automatically
	autoselectItems();

	// open edit mode so that user can name the preset
	wdg::editItemAtIndex( ui->presetListView, appendedIdx );

	scheduleSavingOptions();
}

void MainWindow::presetInsertSeparator()
{
	Preset separator;
	separator.isSeparator = true;
	separator.name = "New Separator";

	int insertIdx = wdg::getRowIndexToInsertTo( ui->presetListView );

	wdg::insertItem( ui->presetListView, presetModel, separator, insertIdx );

	// open edit mode so that user can name the preset
	wdg::editItemAtIndex( ui->presetListView, insertIdx );

	scheduleSavingOptions();
}

void MainWindow::presetDelete()
{
	if (selectedPreset && !selectedPreset->isSeparator)
	{
		QMessageBox::StandardButton reply = QMessageBox::question( this,
			"Delete preset?", "Are you sure you want to delete preset "%selectedPreset->name%"?",
			QMessageBox::Yes | QMessageBox::No
		);
		if (reply != QMessageBox::Yes)
			return;
	}

	// prevent our selection-rescue from kicking in while the list is being bulk-modified
	const bool wasSuppressed = suppressPresetSelectionRescue_;
	suppressPresetSelectionRescue_ = true;
	const auto removedIndexes = wdg::removeSelectedItems( ui->presetListView, presetModel );
	if (removedIndexes.isEmpty())  // no item was selected
	{
		suppressPresetSelectionRescue_ = wasSuppressed;
		return;
	}
	suppressPresetSelectionRescue_ = wasSuppressed;

	// If a preset is still selected, update the widgets to its content. Otherwise ones that got removed
	// supplied all the configs, so we need to clear the widgets.
	if (selectedPreset)
	{
		restorePreset( *selectedPreset );  // select the next preset
	}
	else
	{
		togglePresetSubWidgets( nullptr );  // disable the widgets so that user can't enter data that would not be saved anywhere
		clearPresetSubWidgets();
	}

	// Always keep at least one preset in the list.
	ensureAtLeastOnePreset();

	scheduleSavingOptions();
}

void MainWindow::presetClone()
{
	int selectedIdx = wdg::cloneSelectedItem( ui->presetListView, presetModel );

	// automatic alt dirs are derived from preset name, and we generated a new one, so this needs to be refreshed
	restoreAlternativePaths( presetModel[ selectedIdx ] );

	if (selectedIdx >= 0)
	{
		// open edit mode so that user can name the preset
		wdg::editItemAtIndex( ui->presetListView, int( presetModel.size() ) - 1 );

		scheduleSavingOptions();
	}
}

void MainWindow::presetMoveUp()
{
	const auto selectedIndexes = wdg::moveSelectedItemsUp( ui->presetListView, presetModel );

	if (!selectedIndexes.isEmpty())
	{
		scheduleSavingOptions();
	}
}

void MainWindow::presetMoveDown()
{
	const auto selectedIndexes = wdg::moveSelectedItemsDown( ui->presetListView, presetModel );

	if (!selectedIndexes.isEmpty())
	{
		scheduleSavingOptions();
	}
}

void MainWindow::presetMoveToTop()
{
	const auto selectedIndexes = wdg::moveSelectedItemsToTop( ui->presetListView, presetModel );

	if (!selectedIndexes.isEmpty())
	{
		scheduleSavingOptions();
	}
}

void MainWindow::presetMoveToBottom()
{
	const auto selectedIndexes = wdg::moveSelectedItemsToBottom( ui->presetListView, presetModel );

	if (!selectedIndexes.isEmpty())
	{
		scheduleSavingOptions();
	}
}

void MainWindow::onPresetDataChanged( int row, int count, const QVector<int> & roles )
{
	if (roles.contains( Qt::EditRole ))
	{
		for (int idx = row; idx < row + count; idx++)
		{
			if (wdg::isSelectedIndex( ui->presetListView, idx ))
			{
				// automatic alt dirs are derived from preset name, which has now changed, so this needs to be refreshed
				restoreAlternativePaths( presetModel[ idx ] );
			}
		}
	}

	scheduleSavingOptions( true );  // there's no way to determine if the name has changed, because the value in the model is already modified.
}

void MainWindow::onPresetsReordered()
{
	scheduleSavingOptions();
}

void MainWindow::searchPanelToggled( bool expanded )
{
	uiState.presetSearch.panelExpanded = expanded;
}

void MainWindow::searchPresets( const QString & phrase, bool caseSensitive, bool useRegex )
{
	//settings.presetSearch.phrase = phrase;
	uiState.presetSearch.caseSensitive = caseSensitive;
	uiState.presetSearch.useRegex = useRegex;

	if (phrase.length() > 0)
	{
		// remember which preset was selected before the search results were shown
		if (wdg::isSomethingSelected( ui->presetListView ))
		{
			selectedPresetBeforeSearch = wdg::getSelectedItemID( ui->presetListView, presetModel );
		}

		// filter the model data
		presetModel.startCompleteUpdate();
		presetModel.search( phrase, caseSensitive, useRegex );
		presetModel.finishCompleteUpdate();

		// try to re-select the same preset as before
		if (!selectedPresetBeforeSearch.isEmpty())
		{
			wdg::selectItemByID( ui->presetListView, presetModel, selectedPresetBeforeSearch );
		}

		// disable UI actions that are not allowed in a filtered list
		ui->presetBtnAdd->setEnabled( false );
		ui->presetBtnClone->setEnabled( false );
		ui->presetBtnUp->setEnabled( false );
		ui->presetBtnDown->setEnabled( false );
		ui->presetListView->toggleListModifications( false );
		ui->presetListView->setAllowedDnDSources( DnDSource::None );
	}
	else
	{
		// remember which preset was selected before the search results were deleted
		if (wdg::isSomethingSelected( ui->presetListView ))
		{
			selectedPresetBeforeSearch = wdg::getSelectedItemID( ui->presetListView, presetModel );
		}

		// restore the model data
		presetModel.startCompleteUpdate();
		presetModel.restore();
		presetModel.finishCompleteUpdate();

		// try to re-select the same preset as before
		if (!selectedPresetBeforeSearch.isEmpty())
		{
			wdg::selectItemByID( ui->presetListView, presetModel, selectedPresetBeforeSearch );
		}

		// re-enable all UI actions
		ui->presetBtnAdd->setEnabled( true );
		ui->presetBtnClone->setEnabled( true );
		ui->presetBtnUp->setEnabled( true );
		ui->presetBtnDown->setEnabled( true );
		ui->presetListView->toggleListModifications( true );
		ui->presetListView->setAllowedDnDSources( DnDSource::ThisWidget );
	}
}


//----------------------------------------------------------------------------------------------------------------------
// map list settings

void MainWindow::onMapIconsToggled()
{
	mapSettings.showIcons = ui->mapDirView->areIconsEnabled();

	//scheduleSavingOptions();
}

void MainWindow::onSortActionTriggered( ExtendedTreeView::SortKey key, Qt::SortOrder order )
{
	mapSettings.sortColumn = int(key);
	mapSettings.sortOrder = order;

	// Our sort keys correspond to the column indexes in the QFileSystemModel, so we can convert it directly.
	mapModel.sort( int(key), order );

	//scheduleSavingOptions();
}

void MainWindow::onMapHelpLabelHideTriggered()
{
	uiState.hideMapHelpLabel = true;

	ui->mapDirHelpLabel->setHidden( true );

	scheduleSavingOptions();
}


//----------------------------------------------------------------------------------------------------------------------
// mod list manipulation

void MainWindow::modAdd()
{
	const QStringList paths = DialogWithPaths::selectFiles( this, "mod file", {},
		  makeFileDialogFilter( "Doom mod files", doom::getModSuffixes() )
		+ "All files (*)"
	);
	if (paths.isEmpty())  // user probably clicked cancel
		return;

	modSettings.lastUsedDir = DialogWithPaths::lastUsedDir;

	for (const QString & path : paths)
	{
		Mod mod( path, /*checked*/true );

		wdg::appendItem( ui->modListView, modModel, mod );

		// add it also to the current preset
		if (selectedPreset)
		{
			selectedPreset->mods.append( mod );
		}
	}

	// some mods contain custom map names -> update the corresponding combo-boxes
	if (canAnyOfTheFilesContainMapNames( paths ))
	{
		updateMapNamesFromSelectedFiles();
		selectStartingMapFromSelectedFiles();
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::addLocalFileToSelectedPreset( const QString & path )
{
	// The dialog already checked this, but the file may have disappeared or been replaced while the dialog
	// was open, and the path must never be trusted without rechecking it.
	const QFileInfo file( path );
	if (!file.isFile() || !isLoadableModFile( file ))
	{
		reportUserError( "Cannot add file to preset",
			"\"%path%\" is no longer a present, engine-loadable file. Generic ZIP/7z archives must be "
			"extracted first." );
		return;
	}

	// Do not create or switch presets here; adding a library file must not silently change the preset state.
	if (!selectedPreset || selectedPreset->isSeparator)
	{
		reportUserError( "No preset selected",
			"Select a non-separator preset before adding a library file to it." );
		return;
	}

	Mod mod( path, /*checked*/true );

	// Same append/update path as modAdd(): keep the mod list widget and the selected preset in sync without
	// replacing or reordering any existing entries.
	wdg::appendItem( ui->modListView, modModel, mod );

	selectedPreset->mods.append( mod );

	// some mods contain custom map names -> update the corresponding combo-boxes
	if (canAnyOfTheFilesContainMapNames({ path }))
	{
		updateMapNamesFromSelectedFiles();
		selectStartingMapFromSelectedFiles();
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modAddDir()
{
	QString path = DialogWithPaths::selectDir( this, "of the mod" );
	if (path.isEmpty())  // user probably clicked cancel
		return;

	modSettings.lastUsedDir = DialogWithPaths::lastUsedDir;

	Mod mod( path, /*checked*/true );

	wdg::appendItem( ui->modListView, modModel, mod );

	// add it also to the current preset
	if (selectedPreset)
	{
		selectedPreset->mods.append( mod );
	}

	// some mods contain custom map names -> update the corresponding combo-boxes
	if (canAnyOfTheFilesContainMapNames({ path }))
	{
		updateMapNamesFromSelectedFiles();
		selectStartingMapFromSelectedFiles();
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modAddArg()
{
	Mod mod( /*checked*/true );
	mod.isCmdArg = true;

	int appendedIdx = wdg::appendItem( ui->modListView, modModel, mod );

	// add it also to the current preset
	if (selectedPreset)
	{
		selectedPreset->mods.append( mod );
	}

	// open edit mode so that user can enter the command line argument
	wdg::editItemAtIndex( ui->modListView, appendedIdx );

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modCreateNewDMB()
{
	QString newFilePath = createNewDMB();
	if (newFilePath.isEmpty())
		return;  // update the data only if user clicked Ok and the save was successful

	Mod mod( newFilePath, /*checked*/true );

	wdg::appendItem( ui->modListView, modModel, mod );

	// add it also to the current preset
	if (selectedPreset)
	{
		selectedPreset->mods.append( mod );
	}

	// some mods contain custom map names -> update the corresponding combo-boxes
	updateMapNamesFromSelectedFiles();
	selectStartingMapFromSelectedFiles();

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modAddExistingDMB()
{
	const QStringList filePaths = addExistingDMB();
	if (filePaths.isEmpty())  // user probably clicked cancel
		return;

	for (const QString & path : filePaths)
	{
		Mod mod( path, /*checked*/true );

		wdg::appendItem( ui->modListView, modModel, mod );

		// add it also to the current preset
		if (selectedPreset)
		{
			selectedPreset->mods.append( mod );
		}
	}

	// some mods contain custom map names -> update the corresponding combo-boxes
	updateMapNamesFromSelectedFiles();

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modInsertSeparator()
{
	Mod separator( /*checked*/false );
	separator.isSeparator = true;
	separator.name = "New Separator";

	int insertIdx = wdg::getRowIndexToInsertTo( ui->modListView );

	wdg::insertItem( ui->modListView, modModel, separator, insertIdx );

	// insert it also to the current preset
	if (selectedPreset)
	{
		selectedPreset->mods.insert( insertIdx, separator );
	}

	// open edit mode so that user can name the preset
	wdg::editItemAtIndex( ui->modListView, insertIdx );

	scheduleSavingOptions();
}

void MainWindow::modDelete()
{
	const auto removedItems = wdg::removeSelectedItems( ui->modListView, modModel );

	if (removedItems.isEmpty())  // no item was selected
		return;

	// remove it also from the current preset
	if (selectedPreset)
	{
		int removedCnt = 0;
		for (const auto & removedItem : removedItems)
		{
			selectedPreset->mods.removeAt( removedItem.index - removedCnt );
			removedCnt++;
		}
	}

	// some mods contain custom map names -> update the corresponding combo-boxes
	if (canAnyOfTheModsContainMapNames( removedItems ))
	{
		updateMapNamesFromSelectedFiles();
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modMoveUp()
{
	restoringPresetInProgress = true;  // prevent onModDataChanged() from updating our preset too early and incorrectly

	const auto movedIndexes = wdg::moveSelectedItemsUp( ui->modListView, modModel );

	restoringPresetInProgress = false;

	if (movedIndexes.isEmpty())  // no item was selected or they were already at the top
		return;

	// move it up also in the preset
	if (selectedPreset)
	{
		for (int movedIdx : movedIndexes)
		{
			selectedPreset->mods.move( movedIdx, movedIdx - 1 );
		}
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modMoveDown()
{
	restoringPresetInProgress = true;  // prevent onModDataChanged() from updating our preset too early and incorrectly

	const auto movedIndexes = wdg::moveSelectedItemsDown( ui->modListView, modModel );

	restoringPresetInProgress = false;

	if (movedIndexes.isEmpty())  // no item was selected or they were already at the bottom
		return;

	// move it down also in the preset
	if (selectedPreset)
	{
		for (int movedIdx : movedIndexes)
		{
			selectedPreset->mods.move( movedIdx, movedIdx + 1 );
		}
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modMoveToTop()
{
	restoringPresetInProgress = true;  // prevent onModDataChanged() from updating our preset too early and incorrectly

	const auto movedIndexes = wdg::moveSelectedItemsToTop( ui->modListView, modModel );

	restoringPresetInProgress = false;

	if (movedIndexes.isEmpty())  // no item was selected
		return;

	// update the preset
	if (selectedPreset)
	{
		selectedPreset->mods = modModel.list();  // not the most optimal way, but the size of the list will be always small
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modMoveToBottom()
{
	restoringPresetInProgress = true;  // prevent onModDataChanged() from updating our preset too early and incorrectly

	const auto movedIndexes = wdg::moveSelectedItemsToBottom( ui->modListView, modModel );

	restoringPresetInProgress = false;

	if (movedIndexes.isEmpty())  // no item was selected
		return;

	// update the preset
	if (selectedPreset)
	{
		selectedPreset->mods = modModel.list();  // not the most optimal way, but the size of the list will be always small
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::modUncheckAll()
{
	// uncheck all mods (clear all the "included in launch" checkboxes) in the current preset
	if (modModel.isEmpty())  // nothing to uncheck
		return;

	modModel.startEditingItemData();
	for (Mod & mod : modModel)
		mod.setChecked( false );
	modModel.finishEditingItemData( 0, modModel.size(), AListModel::onlyCheckStateRole );
	modModel.notifyDataChanged( 0, modModel.size(), AListModel::onlyCheckStateRole );  // updates the current preset + launch command
}

void MainWindow::onModsInserted( int row, int count )
{
	if (selectedPreset)
	{
		subrange insertedMods( modModel.cbegin() + row, modModel.cbegin() + row + count );
		selectedPreset->mods.insertMultiple( row, insertedMods );
	}

	// Let's not update now, when the state of the model might not be final (rows may be removed soon after).
	// onModsDropped() will be called when the drag&drop is finished, so that we can update it only once.
	if (ui->modListView->isDragAndDropInProgress())
	{
		return;
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::onModsRemoved( int row, int count )
{
	if (selectedPreset)
	{
		selectedPreset->mods.removeCountAt( row, count );
	}

	// Let's not update now, when the state of the model might not be final (more rows may be removed soon after).
	// onModsDropped() will be called when the drag&drop is finished, so that we can update it only once.
	if (ui->modListView->isDragAndDropInProgress())
	{
		return;
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

// This call will always be preceeded by a call to onModsInserted,
// and may also be preceeded by onModsDeleted, if the items were dragged from the same list.
void MainWindow::onModsDropped( int row, int count, DnDSources dndSource )
{
	// if these files were dragged here from the map pack list, deselect them there
	if (dndSource == DnDSource::OtherWidget)
	{
		QDir mapRootDir = mapModel.rootDirectory();
		for (int idx = row; idx < row + count; ++idx)
		{
			const Mod & mod = modModel[ idx ];
			if (fs::isInsideDir( mapRootDir, mod.path ))
			{
				QModelIndex mapPackIdx = mapModel.index( mod.path );
				if (mapPackIdx.isValid())
				{
					wdg::deselectItemByIndex( ui->mapDirView, mapPackIdx );
				}
			}
		}
	}

	scheduleSavingOptions();
	updateLaunchCommand();
}

void MainWindow::onMapsAfterModsToggled( bool checked )
{
	bool storageModified = STORE_PRESET_OPTION( .loadMapsAfterMods, checked );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onModIconsToggled()
{
	modSettings.showIcons = modModel.areIconsEnabled();

	scheduleSavingOptions();
}


//----------------------------------------------------------------------------------------------------------------------
// launch mode

void MainWindow::onModeChosen_Default()
{
	constexpr LaunchMode chosenMode = Default;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mode, chosenMode );

	toggleLaunchModeSubwidgets( chosenMode );
	toggleSkillSubwidgets( chosenMode );
	toggleOptionsSubwidgets( chosenMode );

	if (ui->multiplayerGrpBox->isChecked() && ui->multRoleCmbBox->currentIndex() == Server)
	{
		ui->multRoleCmbBox->setCurrentIndex( Client );   // only client can use default launch mode
	}

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onModeChosen_LaunchMap()
{
	constexpr LaunchMode chosenMode = LaunchMap;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mode, chosenMode );

	toggleLaunchModeSubwidgets( chosenMode );
	toggleSkillSubwidgets( chosenMode );
	toggleOptionsSubwidgets( chosenMode );

	if (ui->multiplayerGrpBox->isChecked() && ui->multRoleCmbBox->currentIndex() == Client)
	{
		ui->multRoleCmbBox->setCurrentIndex( Server );   // only server can select a map
	}

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onModeChosen_SavedGame()
{
	constexpr LaunchMode chosenMode = LoadSave;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mode, chosenMode );

	toggleLaunchModeSubwidgets( chosenMode );
	toggleSkillSubwidgets( chosenMode );
	toggleOptionsSubwidgets( chosenMode );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onModeChosen_RecordDemo()
{
	constexpr LaunchMode chosenMode = RecordDemo;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mode, chosenMode );

	toggleLaunchModeSubwidgets( chosenMode );
	toggleSkillSubwidgets( chosenMode );
	toggleOptionsSubwidgets( chosenMode );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onModeChosen_ReplayDemo()
{
	constexpr LaunchMode chosenMode = ReplayDemo;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mode, chosenMode );

	toggleLaunchModeSubwidgets( chosenMode );
	toggleSkillSubwidgets( chosenMode );
	toggleOptionsSubwidgets( chosenMode );

	ui->multiplayerGrpBox->setChecked( false );   // no multiplayer when replaying demo

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onModeChosen_ResumeDemo()
{
	constexpr LaunchMode chosenMode = ResumeDemo;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mode, chosenMode );

	toggleLaunchModeSubwidgets( chosenMode );
	toggleSkillSubwidgets( chosenMode );
	toggleOptionsSubwidgets( chosenMode );

	ui->multiplayerGrpBox->setChecked( false );   // no multiplayer when replaying demo

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::toggleLaunchModeSubwidgets( LaunchMode mode )
{
	ui->mapCmbBox->setEnabled( mode == LaunchMap );
	ui->saveFileCmbBox->setEnabled( mode == LoadSave );
	ui->mapCmbBox_demo->setEnabled( mode == RecordDemo );
	ui->demoFileLine_record->setEnabled( mode == RecordDemo );
	ui->demoFileCmbBox_replay->setEnabled( mode == ReplayDemo );
	ui->demoFileCmbBox_resume->setEnabled( mode == ResumeDemo );
	ui->demoFileLine_resume->setEnabled( mode == ResumeDemo );

	updateSavePreview();
}

void MainWindow::toggleSkillSubwidgets( LaunchMode mode )
{
	// skillIdx is an index in the combo-box, which starts from 0, but Doom skill numbers actually start from 1
	int skillIdx = ui->skillCmbBox->currentIndex() + 1;

	bool enableSkillSelector = shouldEnableSkillSelector( mode );
	ui->skillLabel->setEnabled( enableSkillSelector );
	ui->skillCmbBox->setEnabled( enableSkillSelector );
	ui->skillSpinBox->setEnabled( enableSkillSelector && skillIdx == Skill::Custom );
}

void MainWindow::toggleOptionsSubwidgets( LaunchMode mode )
{
	bool enableBasicGameplayOptions = isDirectLaunch( mode ) || mode == Default;
	ui->noMonstersChkBox->setEnabled( enableBasicGameplayOptions );
	ui->fastMonstersChkBox->setEnabled( enableBasicGameplayOptions );
	ui->monstersRespawnChkBox->setEnabled( enableBasicGameplayOptions && selectedEngine && selectedEngine->supportsMonstersRespawn() );

	// extra gameplay / loading options
	ui->gameplayTimeLimitSpinBox->setEnabled( enableBasicGameplayOptions );
	ui->turboSpinBox->setEnabled( enableBasicGameplayOptions );
	ui->playerClassLine->setEnabled( enableBasicGameplayOptions && selectedEngine && selectedEngine->hasDetailedGameOptions() );
	ui->noAutoLoadChkBox->setEnabled( enableBasicGameplayOptions && selectedEngine && selectedEngine->hasDetailedGameOptions() );
	ui->noAutoExecChkBox->setEnabled( enableBasicGameplayOptions && selectedEngine && selectedEngine->hasDetailedGameOptions() );
	ui->allowDuplicatesChkBox->setEnabled( enableBasicGameplayOptions && selectedEngine && selectedEngine->hasDetailedGameOptions() );
	ui->useGamepadChkBox->setEnabled( selectedEngine != nullptr && selectedEngine->supportsGamepad() );

	ui->pistolStartChkBox->setEnabled( shouldEnablePistolStart( mode, selectedEngine ) );
	ui->allowCheatsChkBox->setEnabled( shouldEnableAllowCheats( mode, selectedEngine ) );

	ui->gameOptsBtn->setEnabled( shouldEnableGameOptsBtn( mode, selectedEngine ) );
	ui->compatOptsBtn->setEnabled( shouldEnableCompatOptsBtn( mode, selectedEngine ) );
	bool enableCompatModeSelector = shouldEnableCompatModeCmbBox( mode, selectedEngine );
	ui->compatModeLabel->setEnabled( enableCompatModeSelector );
	ui->compatModeCmbBox->setEnabled( enableCompatModeSelector );
}

void MainWindow::onMapChanged( const QString & mapName )
{
	if (disableSelectionCallbacks)
		return;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mapName, mapName );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onMapChanged_demo( const QString & mapName )
{
	if (disableSelectionCallbacks)
		return;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .mapName_demo, mapName );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onSavedGameSelected( int saveIdx )
{
	if (disableSelectionCallbacks)
		return;

	const QString & saveFileName = saveIdx >= 0 ? saveModel[ saveIdx ].fileName : emptyString;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .saveFile, saveFileName );

	//scheduleSavingOptions( storageModified );
	updateSavePreview();
	updateLaunchCommand();
}

void MainWindow::onDemoFileChanged_record( const QString & fileName )
{
	if (disableSelectionCallbacks)
		return;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .demoFile_record, fileName );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onDemoFileSelected_replay( int demoIdx )
{
	if (disableSelectionCallbacks)
		return;

	const QString & demoFileName = demoIdx >= 0 ? demoModel[ demoIdx ].fileName : emptyString;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .demoFile_replay, demoFileName );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onDemoFileSelected_resume( int demoIdx )
{
	if (disableSelectionCallbacks)
		return;

	const QString & demoFileName = demoIdx >= 0 ? demoModel[ demoIdx ].fileName : emptyString;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .demoFile_resumeFrom, demoFileName );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onDemoFileChanged_resume( const QString & fileName )
{
	if (disableSelectionCallbacks)
		return;

	/*bool storageModified =*/ STORE_LAUNCH_OPTION( .demoFile_resumeTo, fileName );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}


//----------------------------------------------------------------------------------------------------------------------
// gameplay options

void MainWindow::onSkillSelected( int comboBoxIdx )
{
	// skillIdx is an index in the combo-box which starts from 0, but Doom skill number actually starts from 1
	int skillIdx = comboBoxIdx + 1;

	/*bool storageModified =*/ STORE_GAMEPLAY_OPTION( .skillIdx, skillIdx );

	LaunchMode launchMode = getLaunchModeFromUI();

	ui->skillSpinBox->setEnabled( shouldEnableSkillSelector( launchMode ) && skillIdx == Skill::Custom );
	if (skillIdx != Skill::Custom)
		ui->skillSpinBox->setValue( skillIdx );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onSkillNumChanged( int skillNum )
{
	bool storageModified = STORE_GAMEPLAY_OPTION( .skillNum, skillNum );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onNoMonstersToggled( bool checked )
{
	bool storageModified = STORE_GAMEPLAY_OPTION( .noMonsters, checked );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onFastMonstersToggled( bool checked )
{
	bool storageModified = STORE_GAMEPLAY_OPTION( .fastMonsters, checked );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onMonstersRespawnToggled( bool checked )
{
	bool storageModified = STORE_GAMEPLAY_OPTION( .monstersRespawn, checked );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onPistolStartToggled( bool checked )
{
	bool storageModified = STORE_GAMEPLAY_OPTION( .pistolStart, checked );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onAllowCheatsToggled( bool checked )
{
	bool storageModified = STORE_GAMEPLAY_OPTION( .allowCheats, checked );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onGameOptsBtnClicked()
{
	runGameOptsDialog();
}


//----------------------------------------------------------------------------------------------------------------------
// compatibility options

void MainWindow::onCompatOptsBtnClicked()
{
	runCompatOptsDialog();
}

void MainWindow::onCompatModeSelected( int compatMode )
{
	if (disableSelectionCallbacks)
		return;

	bool storageModified = STORE_COMPAT_OPTION( .compatMode, compatMode - 1 );  // first item is reserved for indicating no selection

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}


//----------------------------------------------------------------------------------------------------------------------
// multiplayer

void MainWindow::onMultiplayerToggled( bool checked )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .isMultiplayer, checked );

	if (checked)  // do not mess with the sub-widgets if the parent widget is not checked
	{
		LaunchMode launchMode = getLaunchModeFromUI();
		int multRole = ui->multRoleCmbBox->currentIndex();
		int gameMode = ui->gameModeCmbBox->currentIndex();
		bool isDeathMatch = gameMode >= Deathmatch && gameMode <= AltTeamDeathmatch;
		bool isTeamPlay = gameMode == TeamDeathmatch || gameMode == AltTeamDeathmatch || gameMode == Cooperative;

		ui->hostnameLabel->setEnabled( multRole == Client );
		ui->hostnameLine->setEnabled( multRole == Client );
		ui->gameModeLabel->setEnabled( multRole == Server );
		ui->gameModeCmbBox->setEnabled( multRole == Server );
		bool enableNetMode = shouldEnableNetModeCmbBox( true, multRole, selectedEngine );
		ui->netModeLabel->setEnabled( enableNetMode );
		ui->netModeCmbBox->setEnabled( enableNetMode );
		bool enablePlayerCount = shouldEnablePlayerCount( true, multRole, selectedEngine );
		ui->playerCountLabel->setEnabled( enablePlayerCount );
		ui->playerCountSpinBox->setEnabled( enablePlayerCount );
		ui->teamDmgLabel->setEnabled( multRole == Server && isTeamPlay && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->teamDmgSpinBox->setEnabled( multRole == Server && isTeamPlay && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->timeLimitLabel->setEnabled( multRole == Server && isDeathMatch );
		ui->timeLimitSpinBox->setEnabled( multRole == Server && isDeathMatch );
		ui->fragLimitLabel->setEnabled( multRole == Server && isDeathMatch && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->fragLimitSpinBox->setEnabled( multRole == Server && isDeathMatch && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		bool enablePlayerCustomization = shouldEnablePlayerCustomization( true, selectedEngine );
		ui->playerNameLabel->setEnabled( enablePlayerCustomization );
		ui->playerNameLine->setEnabled( enablePlayerCustomization );
		ui->playerColorLabel->setEnabled( enablePlayerCustomization );
		ui->playerColorBtn->setEnabled( enablePlayerCustomization );

		if (launchMode == LaunchMap && multRole == Client)  // client doesn't select map, server does
		{
			ui->multRoleCmbBox->setCurrentIndex( Server );
		}
		if (launchMode == Default && multRole == Server)  // server cannot start as default, only client can
		{
			ui->multRoleCmbBox->setCurrentIndex( Client );
		}
		if (launchMode == ReplayDemo || launchMode == ResumeDemo)  // can't replay demo in multiplayer
		{
			ui->launchMode_default->click();
		}
	}

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onMultRoleSelected( int multRole )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .multRole, MultRole(multRole) );

	if (ui->multiplayerGrpBox->isChecked())  // do not mess with the sub-widgets if the parent widget is not checked
	{
		LaunchMode launchMode = getLaunchModeFromUI();
		int gameMode = ui->gameModeCmbBox->currentIndex();
		bool isDeathMatch = gameMode >= Deathmatch && gameMode <= AltTeamDeathmatch;
		bool isTeamPlay = gameMode == TeamDeathmatch || gameMode == AltTeamDeathmatch || gameMode == Cooperative;

		ui->hostnameLabel->setEnabled( multRole == Client );
		ui->hostnameLine->setEnabled( multRole == Client );
		ui->gameModeLabel->setEnabled( multRole == Server );
		ui->gameModeCmbBox->setEnabled( multRole == Server );
		bool enableNetMode = shouldEnableNetModeCmbBox( true, multRole, selectedEngine );
		ui->netModeLabel->setEnabled( enableNetMode );
		ui->netModeCmbBox->setEnabled( enableNetMode );
		bool enablePlayerCount = shouldEnablePlayerCount( true, multRole, selectedEngine );
		ui->playerCountLabel->setEnabled( enablePlayerCount );
		ui->playerCountSpinBox->setEnabled( enablePlayerCount );
		ui->teamDmgLabel->setEnabled( multRole == Server && isTeamPlay && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->teamDmgSpinBox->setEnabled( multRole == Server && isTeamPlay && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->timeLimitLabel->setEnabled( multRole == Server && isDeathMatch );
		ui->timeLimitSpinBox->setEnabled( multRole == Server && isDeathMatch );
		ui->fragLimitLabel->setEnabled( multRole == Server && isDeathMatch && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->fragLimitSpinBox->setEnabled( multRole == Server && isDeathMatch && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );

		if (multRole == Client && launchMode == LaunchMap)  // client doesn't select map, server does
		{
			ui->launchMode_default->click();
		}
		if (multRole == Server && launchMode == Default)  // server MUST choose a map
		{
			ui->launchMode_map->click();
		}
	}

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onHostChanged( const QString & hostName )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .hostName, hostName );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onPortChanged( int port )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .port, uint16_t(port) );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onNetModeSelected( int netMode )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .netMode, NetMode(netMode) );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onGameModeSelected( int gameMode )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .gameMode, GameMode(gameMode) );

	if (ui->multiplayerGrpBox->isChecked())  // do not mess with the sub-widgets if the parent widget is not checked
	{
		int multRole = ui->multRoleCmbBox->currentIndex();
		bool isDeathMatch = gameMode >= Deathmatch && gameMode <= AltTeamDeathmatch;
		bool isTeamPlay = gameMode == TeamDeathmatch || gameMode == AltTeamDeathmatch || gameMode == Cooperative;

		ui->teamDmgLabel->setEnabled( multRole == Server && isTeamPlay && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->teamDmgSpinBox->setEnabled( multRole == Server && isTeamPlay && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->timeLimitLabel->setEnabled( multRole == Server && isDeathMatch );
		ui->timeLimitSpinBox->setEnabled( multRole == Server && isDeathMatch );
		ui->fragLimitLabel->setEnabled( multRole == Server && isDeathMatch && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
		ui->fragLimitSpinBox->setEnabled( multRole == Server && isDeathMatch && selectedEngine && selectedEngine->supportsZDoomStyleSettings() );
	}

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onPlayerCountChanged( int count )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .playerCount, uint( count ) );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onTeamDamageChanged( double damage )
{
 #ifdef __GNUC__
  #pragma GCC diagnostic push
  #pragma GCC diagnostic ignored "-Wfloat-equal"
 #endif
	/*bool storageModified =*/ STORE_MULT_OPTION( .teamDamage, damage );
 #ifdef __GNUC__
  #pragma GCC diagnostic pop
 #endif

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onTimeLimitChanged( int timeLimit )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .timeLimit, uint(timeLimit) );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onFragLimitChanged( int fragLimit )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .fragLimit, uint(fragLimit) );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onPlayerNameChanged( const QString & name )
{
	/*bool storageModified =*/ STORE_MULT_OPTION( .playerName, name );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onPlayerColorResetTriggered()
{
	bool storageModified = STORE_MULT_OPTION( .playerColor, QColor() );

	wdg::restoreButtonColor( ui->playerColorBtn );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}


//----------------------------------------------------------------------------------------------------------------------
// alternative paths

void MainWindow::updateAlternativePath( QLineEdit * altPathLine )
{
	if (selectedPreset)
	{
		altPathLine->setText( fs::sanitizePath_strict( selectedPreset->name ) );
	}
	else
	{
		altPathLine->clear();
	}
}

void MainWindow::onUsePresetNameForConfigsToggled( bool checked )
{
	bool storageModified = STORE_GLOBAL_OPTION( .usePresetNameAsConfigDir, checked );

	bool enable = shouldEnableAltConfigDir( selectedEngine, checked );
	ui->altConfigDirLine->setEnabled( enable );
	ui->altConfigDirBtn->setEnabled( enable );

	if (checked)
	{
		updateAlternativePath( ui->altConfigDirLine );
	}
	else
	{
		ui->altConfigDirLine->clear();
	}

	scheduleSavingOptions( storageModified );
}

void MainWindow::onUsePresetNameForSavesToggled( bool checked )
{
	bool storageModified = STORE_GLOBAL_OPTION( .usePresetNameAsSaveDir, checked );

	bool enable = shouldEnableAltSaveDir( selectedEngine, checked );
	ui->altSaveDirLine->setEnabled( enable );
	ui->altSaveDirBtn->setEnabled( enable );

	if (checked)
	{
		updateAlternativePath( ui->altSaveDirLine );
	}
	else
	{
		ui->altSaveDirLine->clear();
	}

	scheduleSavingOptions( storageModified );
}

void MainWindow::onUsePresetNameForDemosToggled( bool checked )
{
	bool storageModified = STORE_GLOBAL_OPTION( .usePresetNameAsDemoDir, checked );

	bool enable = shouldEnableAltDemoDir( selectedEngine, checked );
	ui->altDemoDirLine->setEnabled( enable );
	ui->altDemoDirBtn->setEnabled( enable );

	if (checked)
	{
		updateAlternativePath( ui->altDemoDirLine );
	}
	else
	{
		ui->altDemoDirLine->clear();
	}

	scheduleSavingOptions( storageModified );
}

void MainWindow::onUsePresetNameForScreenshotsToggled( bool checked )
{
	bool storageModified = STORE_GLOBAL_OPTION( .usePresetNameAsScreenshotDir, checked );

	bool enable = shouldEnableAltScreenshotDir( selectedEngine, checked );
	ui->altScreenshotDirLine->setEnabled( enable );
	ui->altScreenshotDirBtn->setEnabled( enable );

	if (checked)
	{
		updateAlternativePath( ui->altScreenshotDirLine );
	}
	else
	{
		ui->altScreenshotDirLine->clear();
	}

	scheduleSavingOptions( storageModified );
}

void MainWindow::onAltConfigDirChanged( const QString & rebasedDir )
{
	// the path in altConfigDirLine is relative to the engine's config dir by convention,
	// need to make it absolute or rebase it to the current working dir
	QString dirPath = altConfigDirRebaser.rebaseBackAndConvert( sanitizeInputPath( rebasedDir ) );

	bool storageModified = false;
	if (globalOpts.usePresetNameAsConfigDir)
	{
		// dir is being chosen automatically by the launcher, delete user overrides
		storageModified = STORE_ALT_PATH( .configDir, emptyString );
	}
	else
	{
		// dir is being edited manually by the user, store his value
		storageModified = STORE_ALT_PATH( .configDir, rebasedDir );
	}

	highlightDirPathIfFileOrCanBeCreated( ui->altConfigDirLine, dirPath );  // non-existing dir is ok becase it will be created automatically

	// update active dir
	activeConfigDir = getActiveConfigDir( selectedEngine, rebasedDir );

	updateConfigFilesFromDir();

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onAltSaveDirChanged( const QString & rebasedDir )
{
	// the path in altSaveDirLine is relative to the engine's data dir by convention,
	// need to make it absolute or rebase it to the current working dir
	QString dirPath = altSaveDirRebaser.rebaseBackAndConvert( sanitizeInputPath( rebasedDir ) );

	bool storageModified = false;
	if (globalOpts.usePresetNameAsSaveDir)
	{
		// dir is being chosen automatically by the launcher, delete user overrides
		storageModified = STORE_ALT_PATH( .saveDir, emptyString );
	}
	else
	{
		// dir is being edited manually by the user, store his value
		storageModified = STORE_ALT_PATH( .saveDir, rebasedDir );
	}

	highlightDirPathIfFileOrCanBeCreated( ui->altSaveDirLine, dirPath );  // non-existing dir is ok becase it will be created automatically

	// update active dir
	activeSaveDir = getActiveSaveDir( selectedEngine, selectedIWAD, rebasedDir );

	updateSaveFilesFromDir();

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onAltDemoDirChanged( const QString & rebasedDir )
{
	// the path in altDemoDirLine is relative to the engine's data dir by convention,
	// need to make it absolute or rebase it to the current working dir
	QString dirPath = altDemoDirRebaser.rebaseBackAndConvert( sanitizeInputPath( rebasedDir ) );

	bool storageModified = false;
	if (globalOpts.usePresetNameAsDemoDir)
	{
		// dir is being chosen automatically by the launcher, delete user overrides
		storageModified = STORE_ALT_PATH( .demoDir, emptyString );
	}
	else
	{
		// dir is being edited manually by the user, store his value
		storageModified = STORE_ALT_PATH( .demoDir, rebasedDir );
	}

	highlightDirPathIfFileOrCanBeCreated( ui->altDemoDirLine, dirPath );  // non-existing dir is ok becase it will be created automatically

	// update active dir
	activeDemoDir = getActiveDemoDir( selectedEngine, rebasedDir );

	updateDemoFilesFromDir();

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onAltScreenshotDirChanged( const QString & rebasedDir )
{
	// the path in altScreenshotDirLine is relative to the engine's data dir by convention,
	// need to make it absolute or rebase it to the current working dir
	QString dirPath = altScreenshotDirRebaser.rebaseBackAndConvert( sanitizeInputPath( rebasedDir ) );

	bool storageModified = false;
	if (globalOpts.usePresetNameAsScreenshotDir)
	{
		// dir is being chosen automatically by the launcher, delete user overrides
		storageModified = STORE_ALT_PATH( .screenshotDir, emptyString );
	}
	else
	{
		// dir is being edited manually by the user, store his value
		storageModified = STORE_ALT_PATH( .screenshotDir, rebasedDir );
	}

	highlightDirPathIfFileOrCanBeCreated( ui->altScreenshotDirLine, dirPath );  // non-existing dir is ok becase it will be created automatically

	// update active dir
	activeScreenshotDir = getActiveScreenshotDir( selectedEngine, rebasedDir );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::selectAltConfigDir()
{
	const QString & currentConfigDir = activeConfigDir;

	QString newConfigDir = DialogWithPaths::selectDir( this, "with config files", currentConfigDir );
	if (newConfigDir.isEmpty())  // user probably clicked cancel
		return;

	// the path in altConfigDirLine is relative to the engine's config dir by convention,
	// but the path from the file dialog is relative to the current working dir -> need to rebase it
	ui->altConfigDirLine->setText( altConfigDirRebaser.rebaseAndMakeRelative( newConfigDir ) );
}

void MainWindow::selectAltSaveDir()
{
	const QString & currentSaveDir = activeSaveDir;

	QString newSaveDir = DialogWithPaths::selectDir( this, "with save files", currentSaveDir );
	if (newSaveDir.isEmpty())  // user probably clicked cancel
		return;

	// the path in altSaveDirLine is relative to the engine's data dir by convention,
	// but the path from the file dialog is relative to the current working dir -> need to rebase it
	ui->altSaveDirLine->setText( altSaveDirRebaser.rebaseAndMakeRelative( newSaveDir ) );
}

void MainWindow::selectAltDemoDir()
{
	const QString & currentDemoDir = activeDemoDir;

	QString newDemoDir = DialogWithPaths::selectDir( this, "with demo files", currentDemoDir );
	if (newDemoDir.isEmpty())  // user probably clicked cancel
		return;

	// the path in altDemoDirLine is relative to the engine's data dir by convention,
	// but the path from the file dialog is relative to the current working dir -> need to rebase it
	ui->altDemoDirLine->setText( altDemoDirRebaser.rebaseAndMakeRelative( newDemoDir ) );
}

void MainWindow::selectAltScreenshotDir()
{
	const QString & currentScreenshotDir = activeScreenshotDir;

	QString newScreenshotDir = DialogWithPaths::selectDir( this, "for screenshots", currentScreenshotDir );
	if (newScreenshotDir.isEmpty())  // user probably clicked cancel
		return;

	// the path in altScreenshotDirLine is relative to the engine's data dir by convention,
	// but the path from the file dialog is relative to the current working dir -> need to rebase it
	ui->altScreenshotDirLine->setText( altScreenshotDirRebaser.rebaseAndMakeRelative( newScreenshotDir ) );
}


//----------------------------------------------------------------------------------------------------------------------
// video options

void MainWindow::onMonitorSelected( int index )
{
	/*bool storageModified =*/ STORE_VIDEO_OPTION( .monitorIdx, index );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onResolutionXChanged( const QString & xStr )
{
	bool storageModified = STORE_VIDEO_OPTION( .resolutionX, xStr.toUInt() );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onResolutionYChanged( const QString & yStr )
{
	bool storageModified = STORE_VIDEO_OPTION( .resolutionY, yStr.toUInt() );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onShowFpsToggled( bool checked )
{
	bool storageModified = STORE_VIDEO_OPTION( .showFPS, checked );

	scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}


//----------------------------------------------------------------------------------------------------------------------
// audio options

void MainWindow::onNoSoundToggled( bool checked )
{
	/*bool storageModified =*/ STORE_AUDIO_OPTION( .noSound, checked );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onNoSFXToggled( bool checked )
{
	/*bool storageModified =*/ STORE_AUDIO_OPTION( .noSFX, checked );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onNoMusicToggled( bool checked )
{
	/*bool storageModified =*/ STORE_AUDIO_OPTION( .noMusic, checked );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}


//----------------------------------------------------------------------------------------------------------------------
// environment variables

void MainWindow::presetEnvVarAdd()
{
	disableEnvVarsCallbacks = true;
	int appendedIdx = wdg::appendRow( ui->presetEnvVarTable );
	disableEnvVarsCallbacks = false;

	// also add it to the preset
	if (selectedPreset)
	{
		selectedPreset->envVars.append( os::EnvVar{} );
	}

	// open edit mode so that user can start writing the variable name
	wdg::editCellAtIndex( ui->presetEnvVarTable, appendedIdx, EnvVarsColumn::VarName );

	//scheduleSavingOptions();
}

void MainWindow::presetEnvVarDelete()
{
	disableEnvVarsCallbacks = true;
	int removedIdx = wdg::removeSelectedRow( ui->presetEnvVarTable );
	disableEnvVarsCallbacks = false;
	if (removedIdx < 0)  // no item was selected
		return;

	// also remove it from the preset
	if (selectedPreset)
	{
		selectedPreset->envVars.removeAt( removedIdx );
	}

	scheduleSavingOptions();
}

void MainWindow::globalEnvVarAdd()
{
	disableEnvVarsCallbacks = true;
	int appendedIdx = wdg::appendRow( ui->globalEnvVarTable );
	disableEnvVarsCallbacks = false;

	// also add it to the global options
	globalOpts.envVars.append( os::EnvVar{} );

	// open edit mode so that user can start writing the variable name
	wdg::editCellAtIndex( ui->globalEnvVarTable, appendedIdx, EnvVarsColumn::VarName );

	//scheduleSavingOptions();
}

void MainWindow::globalEnvVarDelete()
{
	disableEnvVarsCallbacks = true;
	int removedIdx = wdg::removeSelectedRow( ui->globalEnvVarTable );
	disableEnvVarsCallbacks = false;
	if (removedIdx < 0)  // no item was selected
		return;

	// also remove it from the global options
	globalOpts.envVars.removeAt( removedIdx );

	scheduleSavingOptions();
}

static void swapEnvVarTableRows( QTableWidget * table, int row1, int row2 )
{
	QTableWidgetItem * nameItem1  = table->takeItem( row1, EnvVarsColumn::VarName );
	QTableWidgetItem * valueItem1 = table->takeItem( row1, EnvVarsColumn::VarValue );
	QTableWidgetItem * nameItem2  = table->takeItem( row2, EnvVarsColumn::VarName );
	QTableWidgetItem * valueItem2 = table->takeItem( row2, EnvVarsColumn::VarValue );
	table->setItem( row1, EnvVarsColumn::VarName,  nameItem2 );
	table->setItem( row1, EnvVarsColumn::VarValue, valueItem2 );
	table->setItem( row2, EnvVarsColumn::VarName,  nameItem1 );
	table->setItem( row2, EnvVarsColumn::VarValue, valueItem1 );
}

void MainWindow::moveEnvVarToKeepTableSorted( QTableWidget * table, EnvVars * envVars, int rowIdx )
{
	QString newVarName = table->item( rowIdx, EnvVarsColumn::VarName )->text();

	// This must be done, otherwise table->takeItem() / table->setItem() will call onPresetEnvVarDataChanged(),
	// and this function will be recursively called again.
	disableEnvVarsCallbacks = true;

	wdg::deselectAllAndUnsetCurrent( table );

	while (rowIdx > 0 && newVarName < table->item( rowIdx - 1, EnvVarsColumn::VarName )->text())
	{
		swapEnvVarTableRows( table, rowIdx, rowIdx - 1 );
		if (envVars)
			std::swap( (*envVars)[ rowIdx ], (*envVars)[ rowIdx - 1 ] );
		rowIdx -= 1;
	}
	while (rowIdx < table->rowCount() - 1 && newVarName > table->item( rowIdx + 1, EnvVarsColumn::VarName )->text())
	{
		swapEnvVarTableRows( table, rowIdx, rowIdx + 1 );
		if (envVars)
			std::swap( (*envVars)[ rowIdx ], (*envVars)[ rowIdx + 1 ] );
		rowIdx += 1;
	}

	wdg::selectAndSetCurrentRowByIndex( table, rowIdx );

	disableEnvVarsCallbacks = false;
}

void MainWindow::onPresetEnvVarDataChanged( int row, int column )
{
	if (disableEnvVarsCallbacks)
		return;

	if (selectedPreset)
	{
		if (column == EnvVarsColumn::VarName)
			selectedPreset->envVars[ row ].name = ui->presetEnvVarTable->item( row, column )->text();
		else if (column == EnvVarsColumn::VarValue)
			selectedPreset->envVars[ row ].value = ui->presetEnvVarTable->item( row, column )->text();
	}

	if (column == EnvVarsColumn::VarName)
	{
		// the sort key has changed, move the entry so that the table remains sorted
		moveEnvVarToKeepTableSorted( ui->presetEnvVarTable, selectedPreset ? &selectedPreset->envVars : nullptr, row );
	}
}

void MainWindow::onGlobalEnvVarDataChanged( int row, int column )
{
	if (disableEnvVarsCallbacks)
		return;

	if (column == EnvVarsColumn::VarName)
		globalOpts.envVars[ row ].name = ui->globalEnvVarTable->item( row, column )->text();
	else if (column == EnvVarsColumn::VarValue)
		globalOpts.envVars[ row ].value = ui->globalEnvVarTable->item( row, column )->text();

	if (column == EnvVarsColumn::VarName)
	{
		// the sort key has changed, move the entry so that the table remains sorted
		moveEnvVarToKeepTableSorted( ui->globalEnvVarTable, &globalOpts.envVars, row );
	}
}


//----------------------------------------------------------------------------------------------------------------------
// additional command line arguments

void MainWindow::onPresetCmdArgsChanged( const QString & text )
{
	/*bool storageModified =*/ STORE_PRESET_OPTION( .cmdArgs, text );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onGlobalCmdArgsChanged( const QString & text )
{
	/*bool storageModified =*/ STORE_GLOBAL_OPTION( .cmdArgs, text );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onCmdPrefixChanged( const QString & text )
{
	/*bool storageModified =*/ STORE_GLOBAL_OPTION( .cmdPrefix, text );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onGamescopeToggled( bool checked )
{
	/*bool storageModified =*/ STORE_PRESET_OPTION( .useGamescope, checked );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onGamescopeArgsChanged( const QString & text )
{
	/*bool storageModified =*/ STORE_PRESET_OPTION( .gamescopeArgs, text );

	//scheduleSavingOptions( storageModified );
	updateLaunchCommand();
}

void MainWindow::onLaunchBtnClicked()
{
	executeLaunchCommand();
}

void MainWindow::onAddToSteamBtnClicked()
{
 #if IS_LINUX

	if (!selectedPreset)
	{
		reportUserError( "No preset selected", "Select a preset from the preset list." );
		return;
	}
	if (!selectedEngine)
	{
		reportUserError( "No engine selected", "No Doom engine is selected." );
		return;  // no point in generating a command if we don't even know the engine, it determines everything
	}

	// propose a shortcut name based on the currently selected map pack and engine
	QString proposedName;
	if (selectedIWAD && !selectedIWAD->path.isEmpty())
		proposedName = fs::getParentDirName( selectedIWAD->path ) % " ("%selectedEngine->name%")";
	else
		proposedName = selectedEngine->name;

	bool confirmed = false;
	const QString shortcutName = QInputDialog::getText(
		this, "Add to Steam", "Name of the new Steam shortcut:", QLineEdit::Normal, proposedName, &confirmed
	);
	if (!confirmed || shortcutName.isEmpty())  // user probably clicked cancel
	{
		return;
	}

	// Steam reads its shortcuts only at startup and saves them back from memory when it exits,
	// so a shortcut added while Steam is running may not appear or may get overwritten.
	if (steam::isSteamRunning())
	{
		const auto answer = QMessageBox::warning( this, "Steam is running",
			"Steam is currently running. Steam reads its shortcuts only when it starts and saves them back "
			"when it exits, so a shortcut added now may not appear or may get overwritten.\n\n"
			"For best results: fully quit Steam, then click \"Add to Steam\" again, and only then start Steam.\n\n"
			"Do you want to continue anyway?",
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No );
		if (answer != QMessageBox::Yes)
		{
			return;
		}
	}

	const QString currentWorkingDir = pathConvertor.workingDir().path();
	const QString engineExeDir = fs::getAbsoluteParentDir( selectedEngine->executablePath );

	// The shortcut will point directly at the engine's executable (or the command prefix, if one is set),
	// with the rest of the final launch command as launch options.
	// - The engine must be launched using absolute path, because some engines cannot handle being started
	//   from another directory with relative executable path.
	// - All other paths will be relative to the engine's dir, because Steam will start the shortcut
	//   with the working directory set to the engine's dir.
	// - Paths need to be quoted, because Steam passes the launch options as a single string.
	auto cmd = generateLaunchCommand({
		.selectedEngine = *selectedEngine,
		.exePathStyle = PathStyle::Absolute,
		.runnersWorkingDir = currentWorkingDir,
		.quotePaths = true,
		.verifyPaths = false,
	});

	if (cmd.executable.isNull())
	{
		return;  // errors are already shown during the generation
	}

	QString shortcutExe = cmd.executable;
	if (!QFileInfo( shortcutExe ).isAbsolute())  // e.g. a command prefix like "gamescope" - Steam needs an absolute path
	{
		const QString resolvedExe = QStandardPaths::findExecutable( shortcutExe );
		if (!resolvedExe.isEmpty())
			shortcutExe = resolvedExe;
	}

	const QString launchOptions = cmd.arguments.join( ' ' );

	bool alreadyExisted = false;
	const QString error = steam::addShortcut( shortcutName, shortcutExe, engineExeDir, launchOptions, &alreadyExisted );
	if (!error.isEmpty())
	{
		reportRuntimeError( "Cannot add to Steam", error );
		return;
	}

	if (alreadyExisted)
	{
		QMessageBox::information( this, "Already in Steam",
			"A Steam shortcut named \""%shortcutName%"\" already exists, so nothing was changed."
		);
		return;
	}

	QMessageBox::information( this, "Added to Steam",
		"Shortcut \""%shortcutName%"\" was added to Steam.\n\n"
		"Fully quit Steam (if it is running) and start it again - the shortcut will then appear in your Library "
		"under the \"Non-Steam\" category."
	);

 #else

	reportUserError( "Not supported", "This feature only works on Linux." );

 #endif
}

void MainWindow::nextMainTab()
{
	if (libraryWorkspaceActive_)  // the classic tab bar is not visible while the library is shown
		return;

	const int count = ui->tabWidget->count();
	if (count > 0)
		ui->tabWidget->setCurrentIndex( ( ui->tabWidget->currentIndex() + 1 ) % count );
}

void MainWindow::prevMainTab()
{
	if (libraryWorkspaceActive_)  // the classic tab bar is not visible while the library is shown
		return;

	const int count = ui->tabWidget->count();
	if (count > 0)
		ui->tabWidget->setCurrentIndex( ( ui->tabWidget->currentIndex() - 1 + count ) % count );
}


//----------------------------------------------------------------------------------------------------------------------
// miscellaneous

void MainWindow::togglePathStyle( PathStyle style )
{
	bool styleChanged = style != pathConvertor.pathStyle();

	pathConvertor.setPathStyle( style );

	for (Engine & engine : engineModel)
	{
		engine.executablePath = pathConvertor.convertPath( engine.executablePath );
		// don't convert the config/data dirs, some of them may be better stored as relative, some as absolute
	}

	iwadSettings.dir = pathConvertor.convertPath( iwadSettings.dir );
	for (IWAD & iwad : iwadModel)
	{
		iwad.path = pathConvertor.convertPath( iwad.path );
	}

	mapSettings.dir = pathConvertor.convertPath( mapSettings.dir );
	mapModel.setRootPath( mapSettings.dir );

	for (Mod & mod : modModel)
	{
		mod.path = pathConvertor.convertPath( mod.path );
	}

	for (Preset & preset : presetModel)
	{
		preset.selectedIWAD = pathConvertor.convertPath( preset.selectedIWAD );
		for (QString & selectedMapPack : preset.selectedMapPacks)
		{
			selectedMapPack = pathConvertor.convertPath( selectedMapPack );
		}
		for (Mod & mod : preset.mods)
		{
			mod.path = pathConvertor.convertPath( mod.path );
		}
	}

	scheduleSavingOptions( styleChanged );
}

void MainWindow::fillDerivedEngineInfo( DirectList< EngineInfo > & engines, bool refreshAllAutoEngineInfo )
{
	for (EngineInfo & engine : engines)
	{
		engine.autoDetectTraits( engine.executablePath );

		// If the following fields are missing (may be options from an older version),
		// or the user wishes to refresh them, auto-detect them again.
		if (engine.configDir.isEmpty() || refreshAllAutoEngineInfo)
			engine.configDir = engine.getDefaultConfigDir();
		if (engine.dataDir.isEmpty() || refreshAllAutoEngineInfo)
			engine.dataDir = engine.getDefaultDataDir();
		if (engine.family == EngineFamily::_EnumEnd || refreshAllAutoEngineInfo)
			engine.family = engine.currentEngineFamily();  // update user-selected family from auto-detected family
		else
			engine.setFamilyTraits( engine.family );  // update family traits from user-selected family
	}
}


//----------------------------------------------------------------------------------------------------------------------
// automatic list updates according to directory content

// All lists must be updated with special care. In some widgets, when a selection is reset it calls our "item selected"
// callback and that causes the command to regenerate. Which means on every update tick the command is changed back and
// forth - first time when the old item is deselected when the list is cleared and second time when the new item is
// selected after the list is filled. This has an unplesant effect that it isn't possible to inspect the whole launch
// command or copy from it, because your cursor is cursor position is constantly reset by the constant updates.
// We work around this by setting a flag before the update starts and unsetting it after the update finishes. This flag
// is then used to abort the callbacks that are called during the update.
// However the originally selected file might have been deleted from the directory and then it is no longer in the list
// to be re-selected, so we have to manually notify the callbacks (which were disabled before) that the selection was
// reset, so that everything updates correctly.

void MainWindow::updateListsFromDirs()
{
	if (iwadSettings.updateFromDir)
		updateIWADsFromDir();
	updateConfigFilesFromDir();
	updateSaveFilesFromDir();
	updateDemoFilesFromDir();
}

void MainWindow::updateIWADsFromDir()
{
	// workaround (read the big comment above)
	int origIwadIdx = wdg::getSelectedItemIndex( ui->iwadListView );
	disableSelectionCallbacks = true;

	wdg::updateListFromDir( iwadModel, ui->iwadListView, iwadSettings.dir, iwadSettings.searchSubdirs, pathConvertor, doom::canBeIWAD );

	if (!iwadSettings.defaultIWAD.isEmpty())
	{
		// the default item marking was lost during the update, mark it again
		int defaultIdx = findSuch( iwadModel, [&]( const IWAD & i ){ return i.getID() == iwadSettings.defaultIWAD; } );
		if (defaultIdx >= 0)
			markItemAsDefault( iwadModel[ defaultIdx ] );
	}

	disableSelectionCallbacks = false;
	int newIwadIdx = wdg::getSelectedItemIndex( ui->iwadListView );

	if (newIwadIdx != origIwadIdx)
	{
		// selection changed while the callbacks were disabled, we need to call them manually
		onIWADToggled( QItemSelection(), QItemSelection()/*TODO*/ );
	}
}

/** NOTE: The content of the model is updated asynchronously (in a separate thread)
  * so it will most likely not be ready yet when this function returns. */
void MainWindow::resetMapDirModelAndView()
{
	// We use QFileSystemModel which updates the data from directory automatically.
	// But when the directory is changed, the model and view needs to be reset.
	QModelIndex newRootIdx = mapModel.setRootPath( mapSettings.dir );
	ui->mapDirView->setRootIndex( newRootIdx );
}

void MainWindow::refreshMapDirList()
{
	if (mapSettings.dir.isEmpty())
		return;  // no map directory configured, nothing to refresh

	// QFileSystemModel caches its content, so simply re-setting the same root path doesn't re-read the directory.
	// To really refresh the list we have to detach the old root and re-attach it, which forces a fresh scan.
	mapModel.setRootPath( QString() );
	const QModelIndex newRootIdx = mapModel.setRootPath( mapSettings.dir );
	ui->mapDirView->setRootIndex( newRootIdx );

	// QFileSystemModel fills the list asynchronously; re-selection is handled by onMapDirUpdated -> restoreSelectedMapPacks
}

void MainWindow::updateConfigFilesFromDir()
{
	if (!selectedEngine)
	{
		return;
	}

	const QString & configDir = activeConfigDir;

	// workaround (read the big comment above)
	int origConfigIdx = ui->configCmbBox->currentIndex();
	disableSelectionCallbacks = true;

	// if the configDir is empty (not set), it will clear the combo box, which is exactly what we want
	wdg::updateComboBoxFromDir( configModel, ui->configCmbBox, configDir, /*recursively*/false, /*emptyItem*/true, pathConvertor,
		/*isDesiredFile*/[&]( const QFileInfo & file ) { return file.suffix().toLower() == selectedEngine->configFileSuffix(); }
	);

	disableSelectionCallbacks = false;
	int newConfigIdx = ui->configCmbBox->currentIndex();

	if (newConfigIdx != origConfigIdx)
	{
		// selection changed while the callbacks were disabled, we need to call them manually
		onConfigSelected( newConfigIdx );
	}
}

void MainWindow::updateSaveFilesFromDir()
{
	if (!selectedEngine)
	{
		if (savePreview_)
			savePreview_->clearPreview();
		return;
	}

	const QString & saveDir = activeSaveDir;

	// workaround (read the big comment above)
	int origSaveIdx = ui->saveFileCmbBox->currentIndex();
	disableSelectionCallbacks = true;

	wdg::updateComboBoxFromDir( saveModel, ui->saveFileCmbBox, saveDir, /*recursively*/false, /*emptyItem*/false, pathConvertor,
		/*isDesiredFile*/[&]( const QFileInfo & file ) { return file.suffix().toLower() == selectedEngine->saveFileSuffix(); }
	);

	// TODO: select the latest one if nothing selected

	disableSelectionCallbacks = false;
	int newSaveIdx = ui->saveFileCmbBox->currentIndex();

	if (newSaveIdx != origSaveIdx)
	{
		// selection changed while the callbacks were disabled, we need to call them manually
		onSavedGameSelected( newSaveIdx );
	}

	// Also refresh when the selection index stayed the same but activeSaveDir changed with the engine/IWAD.
	updateSavePreview();
}

void MainWindow::updateSavePreview()
{
	if (!savePreview_)
		return;

	const bool loadSaveMode = getLaunchModeFromUI() == LoadSave;
	savePreview_->setActive( loadSaveMode );

	if (!loadSaveMode)
		return;

	const int saveIdx = ui->saveFileCmbBox->currentIndex();
	const QString & saveFileName = saveIdx >= 0 ? saveModel[ saveIdx ].fileName : emptyString;
	if (saveFileName.isEmpty())
	{
		savePreview_->setSaveFile( emptyString );
		return;
	}

	const QString saveFilePath = fs::getPathFromFileName( activeSaveDir, saveFileName );
	savePreview_->setSaveFile( saveFilePath );
}

void MainWindow::updateDemoFilesFromDir()
{
	if (!selectedEngine)
	{
		return;
	}

	// We have 2 combo-boxes sharing the same model, update the model only once.

	const QString & demoDir = activeDemoDir;

	// note down the currently selected item
	int origReplayDemoIdx = ui->demoFileCmbBox_replay->currentIndex();
	int origResumeDemoIdx = ui->demoFileCmbBox_resume->currentIndex();
	QString origReplayDemoText = ui->demoFileCmbBox_replay->currentText();
	QString origResumeDemoText = ui->demoFileCmbBox_resume->currentText();
	// workaround (read the big comment above)
	disableSelectionCallbacks = true;

	ui->demoFileCmbBox_replay->setCurrentIndex( -1 );
	ui->demoFileCmbBox_resume->setCurrentIndex( -1 );

	wdg::updateModelFromDir( demoModel, demoDir, /*recursively*/false, /*includeEmptyItem*/false, pathConvertor,
		/*isDesiredFile*/[&]( const QFileInfo & file ) { return file.suffix().toLower() == doom::demoFileSuffix; }
	);

	// restore the originally selected item, the selection will be reset if the item does not exist in the new content
	// because findText returns -1 which is valid value for setCurrentIndex
	ui->demoFileCmbBox_replay->setCurrentIndex( ui->demoFileCmbBox_replay->findText( origReplayDemoText ) );
	ui->demoFileCmbBox_resume->setCurrentIndex( ui->demoFileCmbBox_resume->findText( origResumeDemoText ) );

	disableSelectionCallbacks = false;
	int newReplayDemoIdx = ui->demoFileCmbBox_replay->currentIndex();
	int newResumeDemoIdx = ui->demoFileCmbBox_resume->currentIndex();
	if (newReplayDemoIdx != origReplayDemoIdx)
	{
		// selection changed while the callbacks were disabled, we need to call them manually
		onDemoFileSelected_replay( newReplayDemoIdx );
	}
	if (newResumeDemoIdx != origResumeDemoIdx)
	{
		// selection changed while the callbacks were disabled, we need to call them manually
		onDemoFileSelected_resume( newResumeDemoIdx );
	}
}

// this is not called regularly, but only when an IWAD or map WAD is selected or deselected
void MainWindow::updateMapNamesFromSelectedFiles()
{
	// don't update the map names for every single file change during preset restoration, that would be too expensive
	if (restoringPresetFilesInProgress)
		return;

	// note down the currently selected items
	QString origText = ui->mapCmbBox->currentText();
	QString origText_demo = ui->mapCmbBox_demo->currentText();

	disableSelectionCallbacks = true;  // workaround (read the big comment above)

	do
	{
		// We don't use the model-view architecture like with the rest of combo-boxes,
		// because the editable combo-box doesn't work well with a custom model.

		ui->mapCmbBox->setCurrentIndex( -1 );
		ui->mapCmbBox_demo->setCurrentIndex( -1 );

		ui->mapCmbBox->clear();
		ui->mapCmbBox_demo->clear();

		if (!selectedIWAD)
		{
			break;  // if no IWAD is selected, let's leave this empty, it cannot be launched anyway
		}

		// read the map names from the selected files and merge them so that entries are not duplicated
		auto uniqueMapNames = getUniqueMapNamesFromSelectedFiles();

		// fill the combox-box
		if (selectedEngine && selectedEngine->supportsCustomMapNames() && !uniqueMapNames.isEmpty())
		{
			auto mapNames = uniqueMapNames;
			ui->mapCmbBox->addItems( mapNames );
			ui->mapCmbBox_demo->addItems( mapNames );
		}
		else  // if we haven't found any map names in the WADs, fallback to the standard names based on IWAD name
		{
			auto mapNames = doom::getStandardMapNames( selectedIWAD->path );
			ui->mapCmbBox->addItems( mapNames );
			ui->mapCmbBox_demo->addItems( mapNames );
		}

		// restore the originally selected item
		ui->mapCmbBox->setCurrentIndex( ui->mapCmbBox->findText( origText ) );
		ui->mapCmbBox_demo->setCurrentIndex( ui->mapCmbBox_demo->findText( origText_demo ) );
	}
	while (false);  // this trick allows us to exit from the block without returning from a function

	disableSelectionCallbacks = false;

	if (ui->mapCmbBox->currentText() != origText)
	{
		// selection changed while the callbacks were disabled, we need to call them manually
		onMapChanged( ui->mapCmbBox->currentText() );
	}
	if (ui->mapCmbBox_demo->currentText() != origText_demo)
	{
		// selection changed while the callbacks were disabled, we need to call them manually
		onMapChanged_demo( ui->mapCmbBox->currentText() );
	}
}

void MainWindow::selectStartingMapFromSelectedFiles()
{
	// don't update the starting map for every single file change during preset restoration, that would be too expensive
	if (restoringPresetFilesInProgress)
		return;

	int startingMapIdx = getStartingMapIndexFromSelectedFiles();

	if (startingMapIdx < 0)  // we don't know the starting map, but we still have to select something
	{
		if (ui->mapCmbBox->count() > 0)
			startingMapIdx = 0;
		else  // there are no map names in the combo-box (probably shouldn't happen, but it's better to be safe)
			startingMapIdx = -1;
	}

	ui->mapCmbBox->setCurrentIndex( startingMapIdx );
	ui->mapCmbBox_demo->setCurrentIndex( startingMapIdx );
}

/// Updates the compat mode combo-box according to the currently selected engine.
void MainWindow::updateCompatModes()
{
	CompatModeStyle currentCompLvlStyle = selectedEngine ? selectedEngine->compatModeStyle() : CompatModeStyle::None;

	if (currentCompLvlStyle != lastCompLvlStyle)
	{
		disableSelectionCallbacks = true;  // workaround (read the big comment above)

		ui->compatModeCmbBox->setCurrentIndex( -1 );

		// automatically initialize compat mode combox fox according to the selected engine (its compat mode options)
		ui->compatModeCmbBox->clear();
		ui->compatModeCmbBox->addItem("");  // keep one empty item to allow explicitly deselecting
		if (currentCompLvlStyle != CompatModeStyle::None)
		{
			ui->compatModeCmbBox->addItems( getCompatModes( currentCompLvlStyle ) );
		}

		ui->compatModeCmbBox->setCurrentIndex( 0 );

		disableSelectionCallbacks = false;

		// available compat modes changed -> reset the compat mode index, because the previous one is no longer valid
		onCompatModeSelected( 0 );

		// keep the widget enabled only if the engine supports compatibility levels
		LaunchMode launchMode = getLaunchModeFromUI();
		bool enableCompatModeSelector = shouldEnableCompatModeCmbBox( launchMode, selectedEngine );
		ui->compatModeLabel->setEnabled( enableCompatModeSelector );
		ui->compatModeCmbBox->setEnabled( enableCompatModeSelector );

		lastCompLvlStyle = currentCompLvlStyle;
	}
}


//----------------------------------------------------------------------------------------------------------------------
// command export

void MainWindow::exportPresetToScript()
{
	if (!selectedPreset)
	{
		reportUserError( "No preset selected", "Select a preset from the preset list." );
		return;
	}
	if (!selectedEngine)
	{
		reportUserError( "No engine selected", "No Doom engine is selected." );
		return;  // no point in generating a command if we don't even know the engine, it determines everything
	}

	QString scriptFilePath = DialogWithPaths::selectDestFile( this, "Export preset", emptyString,
		makeFileDialogFilter( "Shell script files", { os::scriptFileSuffix } )
		+ "All files (*)"
	);
	if (scriptFilePath.isEmpty())  // user probably clicked cancel
	{
		return;
	}

	QString engineExeDir = fs::getAbsoluteParentDir( selectedEngine->executablePath );

	auto cmd = generateLaunchCommand({
		.selectedEngine = *selectedEngine,
		.exePathStyle = PathStyle::Relative,
		.runnersWorkingDir = engineExeDir,
		.quotePaths = true,
		.verifyPaths = false,
	});

	QFile scriptFile( scriptFilePath );
	if (!scriptFile.open( QIODevice::WriteOnly | QIODevice::Text ))
	{
		reportRuntimeError( "Cannot open file", "Cannot open file for writing ("%scriptFile.errorString()%")" );
		return;
	}

	QTextStream stream( &scriptFile );

	// Make sure the working directory is set to the engine's executable directory,
	// because some engines refuse to start or don't work properly when the working dir is not their executable dir.
	if constexpr (IS_WINDOWS)
	{
		stream << "cd \""%fs::toNativePath( engineExeDir )%"\"" << '\n';
	}
	else
	{
		stream << "#!/bin/bash\n\n";
		stream << "cd '"%fs::toNativePath( engineExeDir )%"'" << '\n';
	}

	stream << cmd.executable << " " << cmd.arguments.join(' ') << '\n';

	scriptFile.close();
}

void MainWindow::exportPresetToShortcut()
{
 #if IS_WINDOWS

	if (!selectedPreset)
	{
		reportUserError( "No preset selected", "Select a preset from the preset list." );
		return;
	}
	if (!selectedEngine)
	{
		reportUserError( "No engine selected", "No Doom engine is selected." );
		return;  // no point in generating a command if we don't even know the engine, it determines everything
	}

	QString shortcutPath = DialogWithPaths::selectDestFile( this, "Export preset", emptyString,
		makeFileDialogFilter( "Windows file shortcuts", { os::shortcutFileSuffix } )
		+ "All files (*)"
	);
	if (shortcutPath.isEmpty())  // user probably clicked cancel
	{
		return;
	}

	QString currentWorkingDir = pathConvertor.workingDir().path();
	QString engineExeDir = fs::getAbsoluteParentDir( selectedEngine->executablePath );

	// - The executable itself must be either absolute or relative to the current working dir
	//   so that it is correctly saved to the shortcut.
	// - Paths need to be quoted because Windows accepts a single string with all arguments concatenated instead of a list.
	auto cmd = generateLaunchCommand({
		.selectedEngine = *selectedEngine,
		.exePathStyle = PathStyle::Absolute,
		.runnersWorkingDir = currentWorkingDir,
		.quotePaths = true,
		.verifyPaths = false,
	});

	bool success = win::createShortcut( shortcutPath, cmd.executable, cmd.arguments, engineExeDir, selectedPreset->name );
	if (!success)
	{
		reportRuntimeError( "Cannot create shortcut", "Failed to create a shortcut. Check errors.txt for details." );
		return;
	}

 #else

	reportUserError( "Not supported", "This feature only works on Windows." );

 #endif
}

/*
void MainWindow::importPresetFromScript()
{
	reportUserError( "Not implemented", "Sorry, this feature is not implemented yet." );
}
*/


//----------------------------------------------------------------------------------------------------------------------
// launch command generation

static void appendCustomArguments( QStringList & args, const QString & customArgsStr, bool quotePaths )
{
	auto splitArgs = splitCommandLineArguments( customArgsStr );
	for (auto & arg : splitArgs)
	{
		if (quotePaths && arg.wasQuoted)
			args << quoted( arg.str );
		else
			args << std::move( arg.str );
	}
};

static void prependCommandWith( os::ShellCommand & cmd, const QString & cmdPrefix, bool quotePaths )
{
	QStringList cmdParts;
	appendCustomArguments( cmdParts, cmdPrefix, quotePaths );
	cmdParts << std::move( cmd.executable );
	cmdParts << std::move( cmd.arguments );

	cmd.executable = cmdParts.takeFirst();
	cmd.arguments = std::move( cmdParts );
}

os::ShellCommand MainWindow::generateLaunchCommand( LaunchCommandOptions opts )
{
	os::ShellCommand cmd;

	const EngineInfo & engine = opts.selectedEngine;  // let's make it little shorter

	const QString currentWorkingDir = pathConvertor.workingDir().path();
	const QString engineExeDir = fs::getAbsoluteParentDir( engine.executablePath );

	// The stored engine path is relative to DoomRunner's directory, but we need it relative to runnersWorkingDir.
	PathRebaser runnersDirRebaser( currentWorkingDir, opts.runnersWorkingDir, opts.quotePaths );
	runnersDirRebaser.setRequiredPathStyle( opts.exePathStyle );
	// All stored paths are relative to DoomRunner's directory, but we need them relative to to the engine's executable
	// directory, because the engine must be started with the working directory set to its executable directory.
	PathRebaser runDirRebaser( currentWorkingDir, engineExeDir, opts.quotePaths );
	if (engine.requiresAbsolutePaths())
		runDirRebaser.enforceAbsolutePaths();
	// Checks if the required files or directories exist and displays error message if requested.
	PathChecker p( this, opts.verifyPaths );

	QString cmdPrefixStr = ui->cmdPrefixLine->text();

	//-- engine --------------------------------------------------------------------

	p.checkItemFilePath( engine, "the selected engine", "Please update its path in Menu -> Initial Setup, or select another one." );

	// get the beginning of the launch command based on OS and installation type
	cmd = os::getRunCommand( engine.executablePath, runnersDirRebaser, getDirsToBeAccessed() );

	//-- command prefix ------------------------------------------------------------

	if (!cmdPrefixStr.isEmpty())
	{
		prependCommandWith( cmd, cmdPrefixStr, opts.quotePaths );
	}

	//-- engine's config -----------------------------------------------------------

	if (selectedConfig)
	{
		// at this point the configDir cannot be empty, otherwise the configCmbBox would be empty and there would not be any selected config
		QString configPath = fs::getPathFromFileName( activeConfigDir, selectedConfig->fileName );

		p.checkFilePath( configPath, "the selected config", "Please update the config dir in Menu -> Initial Setup, or select another one." );
		cmd.arguments << "-config" << runDirRebaser.makeRequiredCmdPath( configPath );
	}

	//-- game data files -----------------------------------------------------------

	// IWAD
	if (selectedIWAD)
	{
		p.checkItemFilePath( *selectedIWAD, "selected IWAD", "Please select another one." );
		cmd.arguments << "-iwad" << runDirRebaser.makeRequiredCmdPath( selectedIWAD->path );
	}

	// This part is tricky.
	// Older engines only accept single -file parameter, so all the regular map/mod files must be listed together.
	// But the user is allowed to intersperse the regular files with deh/bex files or custom cmd arguments.
	// So we must somehow build an ordered sequence of mod files and custom arguments in which all the regular files are
	// grouped together, and the easiest option seems to be by using a placeholder item.
	{
		/// Command line arguments constructed from the selected map files and the entries in the mod files list.
		/** Contains placeholder for the -file list until the last phase. */
		QStringList fileArgs;
		bool placeholderPlaced = false;

		auto addFileAccordingToSuffix = [&]( QStringList & fileList, const QString & filePath )
		{
			QString suffix = QFileInfo( filePath ).suffix().toLower();
			// dehacked files are special, they go directly into the arguments with a different command line option
			if (suffix == "deh" || suffix == "hhe" || suffix == "bex") {
				// BEX is a Dehacked format extension and is loaded with -deh (there is no -bex flag).
				fileArgs << "-deh" << runDirRebaser.makeRequiredCmdPath( filePath );
			} else {
				// for now, only insert a placeholder where all the files will be inserted later together
				if (!placeholderPlaced) {
					fileArgs << engine.loadFileParam() << "<files>";
					placeholderPlaced = true;
				}
				// and gather the files in a separate list
				fileList.append( runDirRebaser.makeRequiredCmdPath( filePath ) );
			}
		};

		/// Postponed map files that will be inserted together into the -file list.
		QStringList mapFiles;
		forEachSelectedMapPackWithExpandedDMBs( [&]( const QString & mapFilePath )
		{
			p.checkAnyPath( mapFilePath, "the selected map pack", "Please select another one." );
			addFileAccordingToSuffix( mapFiles, mapFilePath );
		});

		/// Postponed mod files that will be inserted together into the -file list.
		QStringList modFiles;
		forEachCheckedModItemWithExpandedDMBs( [&]( const Mod & mod )
		{
			if (mod.isCmdArg) {  // this is not a file but a custom command line argument, append it directly to the arguments
				appendCustomArguments( fileArgs, mod.name, opts.quotePaths );
			} else {
				p.checkItemAnyPath( mod, "the selected mod", "Please update the mod list." );
				addFileAccordingToSuffix( modFiles, mod.path );
			}
		});

		// output the final sequence to the cmd.arguments
		for (QString & argument : fileArgs)
		{
			if (argument == "<files>")
			{
				// replace the placeholder with the actual list
				if (ui->mapsAfterModsChkBox->isChecked()) {
					cmd.arguments << std::move( modFiles );
					cmd.arguments << std::move( mapFiles );
				} else {
					cmd.arguments << std::move( mapFiles );
					cmd.arguments << std::move( modFiles );
				}
			}
			else
			{
				cmd.arguments << std::move( argument );
			}
		}
	}

	//-- alternative directories ---------------------------------------------------
	// Rather set them before the launch parameters, because some of the parameters
	// (e.g. -loadgame) can be relative to these alternative directories.

	// Do not use -savedir or -shotdir for engines that don't support it,
	// some of them are bitchy and won't start if you supply them with unknown command line parameter.
	if (engine.saveDirParam() != nullptr && !ui->altSaveDirLine->text().isEmpty())
	{
		const QString & saveDirPath = activeSaveDir;  // rebased altSaveDirLine, keeps the path style of engine's data dir
		p.checkLineDirPath( saveDirPath, ui->altSaveDirLine, "the save dir", {} );
		cmd.arguments << engine.saveDirParam() << runDirRebaser.makeRequiredCmdPath( saveDirPath );
	}
	if (engine.screenshotDirParam() != nullptr && !ui->altScreenshotDirLine->text().isEmpty())
	{
		const QString & screenshotDirPath = activeScreenshotDir;  // rebased altScreenshotDirLine, keeps the path style of engine's data dir
		p.checkLineDirPath( screenshotDirPath, ui->altScreenshotDirLine, "the screenshot dir", {} );
		cmd.arguments << engine.screenshotDirParam() << runDirRebaser.makeRequiredCmdPath( screenshotDirPath );
	}

	//-- launch mode and parameters ------------------------------------------------
	// Beware that while -record and -playdemo are either absolute or relative to the current working dir
	// -loadgame might need to be relative to -savedir, depending on the engine and its version

	LaunchMode launchMode = getLaunchModeFromUI();
	if (launchMode == LaunchMap)
	{
		cmd.arguments << engine.getMapArgs( ui->mapCmbBox->currentIndex(), ui->mapCmbBox->currentText() );
	}
	else if (launchMode == LoadSave && !ui->saveFileCmbBox->currentText().isEmpty())
	{
		// save dir cannot be empty, otherwise the saveFileCmbBox would be empty
		const QString & saveDir = activeSaveDir;
		QString saveFileName = ui->saveFileCmbBox->currentText();
		QString saveFilePath = fs::getPathFromFileName( saveDir, saveFileName );
		p.checkFilePath( saveFilePath, "the selected save file", "Please select another one." );
		cmd.arguments << engine.getLoadSavedGameArgs( runDirRebaser, saveDir, saveFileName );
	}
	else if (launchMode == RecordDemo && !ui->demoFileLine_record->text().isEmpty())
	{
		// if demo dir is empty (demoDirLine is empty and engine.dataDir is not set), then the demoFileLine_record will be used as is
		const QString & demoDir = activeDemoDir;
		QString demoFileName = fs::ensureFileSuffix( ui->demoFileLine_record->text(), doom::demoFileSuffix );
		QString demoFilePath = fs::getPathFromFileName( demoDir, demoFileName );
		p.checkOverwrite( demoFilePath, "the specified demo file", "Please select another one." );
		cmd.arguments << "-record" << runDirRebaser.makeRequiredCmdPath( demoFilePath );
		cmd.arguments << engine.getMapArgs( ui->mapCmbBox_demo->currentIndex(), ui->mapCmbBox_demo->currentText() );
	}
	else if (launchMode == ReplayDemo && !ui->demoFileCmbBox_replay->currentText().isEmpty())
	{
		// demo dir cannot be empty, otherwise the demoFileCmbBox_replay would be empty
		const QString & demoDir = activeDemoDir;
		QString demoFileName = ui->demoFileCmbBox_replay->currentText();
		QString demoFilePath = fs::getPathFromFileName( demoDir, demoFileName );
		p.checkFilePath( demoFilePath, "the selected demo file", "Please select another one." );
		cmd.arguments << "-playdemo" << runDirRebaser.makeRequiredCmdPath( demoFilePath );
	}
	else if (launchMode == ResumeDemo
	      && !ui->demoFileCmbBox_resume->currentText().isEmpty() && !ui->demoFileLine_resume->text().isEmpty())
	{
		const QString & demoDir = activeDemoDir;  // demo dir cannot be empty, otherwise the demoFileCmbBox_resume would be empty
		QString origDemoPath = fs::getPathFromFileName( demoDir, ui->demoFileCmbBox_resume->currentText() );
		QString destDemoPath = fs::getPathFromFileName( demoDir, fs::ensureFileSuffix( ui->demoFileLine_resume->text(), doom::demoFileSuffix ) );
		p.checkFilePath( origDemoPath, "the original demo file", "Please select another one." );
		p.checkOverwrite( destDemoPath, "the destination demo file", "Please select another one." );
		cmd.arguments << "-recordfromto"
			<< runDirRebaser.makeRequiredCmdPath( origDemoPath ) << runDirRebaser.makeRequiredCmdPath( destDemoPath );
	}

	//-- gameplay and compatibility options ----------------------------------------
	// These widgets are enabled only if the corresponding command line options are supported by the engine.

	const GameplayOptions & activeGameOpts = activeGameplayOptions();
	if (ui->skillCmbBox->isEnabled())
		cmd.arguments << "-skill" << ui->skillSpinBox->text();
	if (ui->noMonstersChkBox->isEnabled() && ui->noMonstersChkBox->isChecked())
		cmd.arguments << "-nomonsters";
	if (ui->fastMonstersChkBox->isEnabled() && ui->fastMonstersChkBox->isChecked())
		cmd.arguments << "-fast";
	if (ui->monstersRespawnChkBox->isEnabled() && ui->monstersRespawnChkBox->isChecked())
		cmd.arguments << "-respawn";
	if (ui->pistolStartChkBox->isEnabled() && ui->pistolStartChkBox->isChecked())
		cmd.arguments << engine.pistolStartOption();
	if (ui->allowCheatsChkBox->isEnabled() && ui->allowCheatsChkBox->isChecked())
		cmd.arguments << engine.allowCheatsArgs();
	if (ui->gameOptsBtn->isEnabled() && activeGameOpts.dmflags1 != 0)
		cmd.arguments << "+dmflags" << QString::number( activeGameOpts.dmflags1 );
	if (ui->gameOptsBtn->isEnabled() && activeGameOpts.dmflags2 != 0)
		cmd.arguments << "+dmflags2" << QString::number( activeGameOpts.dmflags2 );
	if (ui->gameOptsBtn->isEnabled() && activeGameOpts.dmflags3 != 0)
		cmd.arguments << "+dmflags3" << QString::number( activeGameOpts.dmflags3 );

	if (ui->gameplayTimeLimitSpinBox->isEnabled() && ui->gameplayTimeLimitSpinBox->value() > 0)
		cmd.arguments << "-timer" << ui->gameplayTimeLimitSpinBox->text();
	if (ui->turboSpinBox->isEnabled() && ui->turboSpinBox->value() > 0)
		cmd.arguments << "-turbo" << ui->turboSpinBox->text();
	if (ui->playerClassLine->isEnabled() && !ui->playerClassLine->text().isEmpty())
		cmd.arguments << "+playerclass" << ui->playerClassLine->text();
	if (ui->noAutoLoadChkBox->isEnabled() && ui->noAutoLoadChkBox->isChecked())
		cmd.arguments << "-noautoload";
	if (ui->noAutoExecChkBox->isEnabled() && ui->noAutoExecChkBox->isChecked())
		cmd.arguments << "-noautoexec";
	if (ui->allowDuplicatesChkBox->isEnabled() && ui->allowDuplicatesChkBox->isChecked())
		cmd.arguments << "-allowduplicates";
	if (ui->useGamepadChkBox->isEnabled())
		cmd.arguments << engine.getGamepadArgs( ui->useGamepadChkBox->isChecked() );

	const CompatibilityOptions & activeCompatOpts = activeCompatOptions();
	if (ui->compatModeCmbBox->isEnabled() && activeCompatOpts.compatMode >= 0)
		cmd.arguments << engine.getCompatModeArgs( activeCompatOpts.compatMode );
	if (ui->compatOptsBtn->isEnabled() && !compatOptsCmdArgs.isEmpty())
		cmd.arguments << compatOptsCmdArgs;

	//-- multiplayer options -------------------------------------------------------

	if (ui->multiplayerGrpBox->isEnabled() && ui->multiplayerGrpBox->isChecked())
	{
		const MultiplayerOptions & activeMultOpts = activeMultiplayerOptions();

		switch (ui->multRoleCmbBox->currentIndex())
		{
		 case MultRole::Server:
			if (engine.multHostParam())
				cmd.arguments << engine.multHostParam();
			if (engine.multPlayerCountParam() && ui->playerCountSpinBox->isEnabled())
				cmd.arguments << engine.multPlayerCountParam() << ui->playerCountSpinBox->text();
			if (ui->portSpinBox->value() != 5029)
				cmd.arguments << "-port" << ui->portSpinBox->text();
			if (ui->netModeCmbBox->isEnabled())
				cmd.arguments << "-netmode" << QString::number( ui->netModeCmbBox->currentIndex() );
			switch (ui->gameModeCmbBox->currentIndex())
			{
			 case Deathmatch:
				cmd.arguments << "-deathmatch";
				break;
			 case TeamDeathmatch:
				cmd.arguments << "-deathmatch" << "+teamplay";
				break;
			 case AltDeathmatch:
				cmd.arguments << "-altdeath";
				break;
			 case AltTeamDeathmatch:
				cmd.arguments << "-altdeath" << "+teamplay";
				break;
			 case Deathmatch3:
				cmd.arguments << "-dm3";
				break;
			 case Cooperative: // default mode, which is started without any param
				break;
			 default:
				reportLogicError( u"generateLaunchCommand", "Invalid game mode index", "The game mode index is out of range." );
			}
			if (ui->teamDmgSpinBox->value() != 0.0)
				cmd.arguments << "+teamdamage" << QString::number( ui->teamDmgSpinBox->value(), 'f', 2 );
			if (ui->timeLimitSpinBox->value() != 0)
				cmd.arguments << "-timer" << ui->timeLimitSpinBox->text();
			if (ui->fragLimitSpinBox->value() != 0)
				cmd.arguments << "+fraglimit" << ui->fragLimitSpinBox->text();
			break;
		 case MultRole::Client:
			if (!engine.multJoinParam())
			{
				reportLogicError( u"generateLaunchCommand", "Multiplayer join parameter is null",
					"The multiplayer join parameter is not set. The multiplayer group-box should have been disabled."
				);
				break;
			}
			cmd.arguments << engine.multJoinParam() << ui->hostnameLine->text() % ":" % ui->portSpinBox->text();
			break;
		 default:
			reportLogicError( u"generateLaunchCommand", "Invalid multiplayer role index", "The multiplayer role index is out of range." );
		}

		if (ui->playerNameLine->isEnabled() && !ui->playerNameLine->text().isEmpty())
		{
			cmd.arguments << "+name" << ui->playerNameLine->text();

			if (activeMultOpts.playerColor.isValid())
			{
				QString colorArg = QStringLiteral("%1 %2 %3")
				                   .arg( activeMultOpts.playerColor.red(),   1, 16 )
				                   .arg( activeMultOpts.playerColor.green(), 1, 16 )
				                   .arg( activeMultOpts.playerColor.blue(),  1, 16 );
				cmd.arguments << "+color" << runDirRebaser.maybeQuoted( colorArg );
			}
		}
	}

	//-- output options ------------------------------------------------------------

	// On Windows, ZDoom doesn't log its output to stdout by default.
	// Force it to do so, so that our ProcessOutputWindow displays something.
	if (settings.showEngineOutput && engine.needsStdoutParam())
		cmd.arguments << "-stdout";

	// video options
	if (ui->monitorCmbBox->isEnabled() && ui->monitorCmbBox->currentIndex() > 0)
	{
		int monitorIndex = ui->monitorCmbBox->currentIndex() - 1;  // the first item is a placeholder for leaving it default
		cmd.arguments << "+vid_adapter" << engine.getCmdMonitorIndex( monitorIndex );  // some engines index monitors from 1 and others from 0
	}
	if (ui->resolutionXLine->isEnabled() && !ui->resolutionXLine->text().isEmpty())
		cmd.arguments << "-width" << ui->resolutionXLine->text();
	if (ui->resolutionYLine->isEnabled() && !ui->resolutionYLine->text().isEmpty())
		cmd.arguments << "-height" << ui->resolutionYLine->text();
	if (ui->showFpsChkBox->isEnabled() && ui->showFpsChkBox->isChecked())
		cmd.arguments << "+vid_fps" << "1";
	if (ui->rendererCmbBox->isEnabled())
	{
		switch (ui->rendererCmbBox->currentIndex())
		{
		 case 1: cmd.arguments << "-gl"; break;
		 case 2: cmd.arguments << "-vulkan"; break;
		 default: break;
		}
	}
	if (ui->fullscreenChkBox->isEnabled() && ui->fullscreenChkBox->isChecked())
		cmd.arguments << "+vid_fullscreen" << "1";
	if (ui->vsyncChkBox->isEnabled() && ui->vsyncChkBox->isChecked())
		cmd.arguments << "+vid_vsync" << "1";
	if (ui->widescreenChkBox->isEnabled() && ui->widescreenChkBox->isChecked())
		cmd.arguments << "+vid_widescreen" << "1";
	if (ui->maxFpsSpinBox->isEnabled() && ui->maxFpsSpinBox->value() > 0)
		cmd.arguments << "+vid_maxfps" << ui->maxFpsSpinBox->text();

	// audio options
	if (ui->noSoundChkBox->isEnabled() && ui->noSoundChkBox->isChecked())
		cmd.arguments << "-nosound";
	if (ui->noSfxChkBox->isEnabled() && ui->noSfxChkBox->isChecked())
		cmd.arguments << "-nosfx";
	if (ui->noMusicChkBox->isEnabled() && ui->noMusicChkBox->isChecked())
		cmd.arguments << "-nomusic";
	if (ui->sfxVolumeSpinBox->isEnabled() && ui->sfxVolumeSpinBox->value() != 1.0)
		cmd.arguments << "+snd_sfxvolume" << QString::number( ui->sfxVolumeSpinBox->value(), 'f', 2 );
	if (ui->musicVolumeSpinBox->isEnabled() && ui->musicVolumeSpinBox->value() != 1.0)
		cmd.arguments << "+snd_musicvolume" << QString::number( ui->musicVolumeSpinBox->value(), 'f', 2 );
	if (ui->sampleRateSpinBox->isEnabled() && ui->sampleRateSpinBox->value() > 0)
		cmd.arguments << "+snd_samplerate" << ui->sampleRateSpinBox->text();
	if (ui->outputBackendCmbBox->isEnabled() && ui->outputBackendCmbBox->currentIndex() > 0)
		cmd.arguments << "+snd_output" << ui->outputBackendCmbBox->currentText();

	//-- additional custom command line arguments ----------------------------------

	if (!ui->globalCmdArgsLine->text().isEmpty())
		appendCustomArguments( cmd.arguments, ui->globalCmdArgsLine->text(), opts.quotePaths );

	if (!ui->presetCmdArgsLine->text().isEmpty())
		appendCustomArguments( cmd.arguments, ui->presetCmdArgsLine->text(), opts.quotePaths );

	//-- misc launcher tweaks -------------------------------------------------------

	// Wrap the whole command in a gamescope fullscreen instance, so that on Steam Deck / handhelds
	// the engine always gets a visible, focused window instead of opening an invisible one in the background.
	// On a Steam Deck this is always done automatically (the per-preset toggle only matters on other platforms).
	//
	// SteamOS game mode already runs the entire session under gamescope, so wrapping the engine in a
	// second, nested gamescope would break gamescope's Vulkan swapchain layer ("non-Gamescope swapchain").
	// In that case the engine is started directly and inherits the session's compositor.
 #if !IS_WINDOWS && !IS_MACOS
	if (!os::isInsideGamescope() && (os::isSteamDeck() || (selectedPreset && selectedPreset->useGamescope)))
	{
		// -e enables Steam integration; on SteamOS the Steam client is always running, while
		//   a custom-Linux user who enables gamescope for other reasons might not have Steam.
		QString gamescopeCmd = QStringLiteral( "gamescope -f" );
		if (os::isSteamDeck())
			gamescopeCmd += QStringLiteral( " -e" );
		// optional user-supplied extra gamescope arguments for this preset
		if (selectedPreset && !selectedPreset->gamescopeArgs.trimmed().isEmpty())
			gamescopeCmd += QStringLiteral( " " ) + selectedPreset->gamescopeArgs.trimmed();
		gamescopeCmd += QStringLiteral( " --" );
		prependCommandWith( cmd, gamescopeCmd, opts.quotePaths );
	}
 #endif

	//------------------------------------------------------------------------------

	return !p.gotSomeInvalidPaths() ? cmd : os::ShellCommand{};
}

void MainWindow::updateLaunchCommand()
{
	// optimization: don't regenerate the command when we're about to make more changes right away
	if (restoringOptionsInProgress || restoringPresetInProgress)
		return;

	//static uint callCnt = 1;
	//logDebug() << "updateLaunchCommand() " << callCnt++;

	if (!selectedEngine)
	{
		ui->commandLine->clear();
		return;  // no point in generating a command if we don't even know the engine, it determines everything
	}

	QString currentCommand = ui->commandLine->toPlainText();

	QString engineExeDir = fs::getAbsoluteParentDir( selectedEngine->executablePath );

	// because some engines refuse to start or don't work properly when the working dir is not their executable dir.

	// The relative path of the executable does not matter, because here it is for displaying only.
	auto cmd = generateLaunchCommand({
		.selectedEngine = *selectedEngine,
		.exePathStyle = PathStyle::Relative,
		.runnersWorkingDir = engineExeDir,
		.quotePaths = true,
		.verifyPaths = false,
	});

	QString newCommand = cmd.executable % ' ' % cmd.arguments.join(' ');

	// Don't replace the line widget's content if there is no change. It would just annoy a user who is trying to select
	// and copy part of the line, by constantly reseting his selection.
	if (newCommand != currentCommand)
	{
		//static int updateCnt = 1;
		//logDebug() << "    updating " << updateCnt++;
		ui->commandLine->setPlainText( newCommand );
	}
}

bool MainWindow::makeSureDirExists( const QString & dirPath, QLineEdit * dirLine )
{
	if (dirPath.isEmpty())
		return true;  // nothing to create

	bool dirExists = fs::createDirIfDoesntExist( dirPath );
	if (!dirExists)
	{
		highlightPathLineAsInvalid( dirLine );
		reportRuntimeError(
			"Error creating directory", "Failed to create directory \""%dirPath%"\". Check permissions."
		);
	}
	else if (dirLine)
	{
		unhighlightPathLine( dirLine );
	}
	return dirExists;
}

int MainWindow::askForExtraPermissions( const EngineInfo & selectedEngine, const QStringList & permissions )
{
	auto engineName = fs::getFileNameFromPath( selectedEngine.executablePath );
	auto sandboxName = os::getSandboxName( selectedEngine.sandboxType() );

	QMessageBox messageBox( QMessageBox::Question, "Extra permissions needed",
		engineName%" requires extra permissions to be able to access files outside of its "%sandboxName%" environment. "
		"Are you ok with these permissions to be granted to "%engineName%"?",
		QMessageBox::Yes | QMessageBox::No,
		this
	);

	messageBox.setDetailedText( permissions.join('\n') );
	messageBox.setCheckBox( new QCheckBox( "don't ask again" ) );

	int answer = messageBox.exec();

	settings.askForSandboxPermissions = !messageBox.checkBox()->isChecked();

	return answer;
}

// Detached game-session integration -------------------------------------------------
//
// The launcher no longer wraps the engine in a shell that redirects output to a
// temp log. It starts its own executable as the hidden --run-game-session helper
// (see GameSession.hpp) and polls the status document the helper writes. The
// helper owns the engine as a direct child, so the launcher can distinguish a
// failed start, a quick exit and a session that actually got going without ever
// parsing a shell log.
//
// Each poll is bounded: one bounded read of the status document, at a fixed
// interval, while a session is active. A timeout alone is never treated as proof
// that a still-live engine exited. Helper liveness is checked only to release the
// duplicate guard when the helper itself is gone without a terminal status.
//
// Before the helper is spawned, a small attribution receipt (session UUID plus an
// optional library record id) is written into the session directory. A terminal
// session is credited from that receipt exactly once; a receipt whose library
// write fails is kept, and a bounded startup pass retries it. Only validated
// private directories directly under appDataDir are ever cleaned, and only the
// exact known artifact files are removed.

static constexpr int detachedStatusPollIntervalMs = 250;
static constexpr qint64 detachedStatusReadLimitBytes = 1024 * 1024;

void MainWindow::startDetachedGameSession( const QString & executable, const QStringList & arguments,
                                           const QString & workingDir, const EnvVars & envVars )
{
	// A fresh, private session directory per launch. QTemporaryDir creates it with
	// owner-only permissions on Unix. Auto-removal stays enabled until the helper
	// has actually been spawned, so a failed spawn leaves nothing behind.
	QTemporaryDir sessionDir( appDataDir.filePath( QStringLiteral( "game-session-XXXXXX" ) ) );
	if (!sessionDir.isValid())
	{
		reportRuntimeError( "Game session error",
			"Could not create a private session directory under \"" % appDataDir.path() % "\"." );
		endDetachedGameSession();
		return;
	}

	// Freeze attribution now, while the launch selection is still current. The
	// receipt is written before the helper exists, so a launcher crash cannot lose
	// the session UUID and a later selection change cannot re-target the credit.
	const PlayAttribution attribution{
		QUuid::createUuid().toString( QUuid::WithoutBraces ).toLower(),
		resolvePlayRecordId()
	};
	if (!writeDetachedAttributionSidecar( sessionDir.path(), attribution ))
	{
		// The session infrastructure is unusable; do not start an unaccounted game.
		endDetachedGameSession();
		return;
	}

	// Start this executable as the helper with the same working directory and
	// environment the engine would have received from a direct launch. The helper
	// inherits both and passes them on to the engine.
	QProcess helper;
	helper.setProgram( QCoreApplication::applicationFilePath() );
	helper.setArguments( GameSession::makeHelperArguments( sessionDir.path(), executable, arguments ) );
	helper.setWorkingDirectory( workingDir );

	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	for (const auto & envVar : envVars)
		env.insert( envVar.name, envVar.value );
	helper.setProcessEnvironment( env );

	qint64 helperPid = 0;
	const bool success = helper.startDetached( &helperPid );
	if (!success)
	{
		// The local QTemporaryDir still owns the directory and removes it.
		reportRuntimeError( "Process start error",
			"Failed to start the game session helper (" % helper.errorString() % ")." );
		endDetachedGameSession();
		return;
	}

	// The helper owns the session now. Keep the directory for status polling,
	// diagnostics and the receipt; finalizeDetachedSession() removes it once the
	// session is accounted for, or leaves it for startup reconciliation.
	sessionDir.setAutoRemove( false );
	detachedSessionDir_ = sessionDir.path();
	detachedHelperPid_ = helperPid;
	detachedCloseOnRunningDone_ = false;
	detachedSessionClock_.start();
	detachedStatusTimer_.start( detachedStatusPollIntervalMs );
}

void MainWindow::pollDetachedGameSession()
{
	if (detachedSessionDir_.isEmpty())
	{
		detachedStatusTimer_.stop();
		return;
	}

	GameSession::Status status;
	bool haveStatus = false;

	QFile file( QDir( detachedSessionDir_ ).filePath( QString::fromLatin1( GameSession::statusFileName ) ) );
	if (file.open( QIODevice::ReadOnly ))
	{
		const QByteArray document = file.read( detachedStatusReadLimitBytes );
		QJsonParseError parseError;
		const QJsonDocument json = QJsonDocument::fromJson( document, &parseError );
		if (parseError.error == QJsonParseError::NoError && json.isObject())
			haveStatus = GameSession::statusFromJson( json.object(), status );
	}

	if (haveStatus)
	{
		if (status.state == GameSession::State::Running)
		{
			// "running" is written before the child is actually started, so only
			// close once QProcess has confirmed the child is running. A failed start
			// or a quick terminal therefore never triggers close-on-launch.
			if (status.started && !detachedCloseOnRunningDone_)
			{
				detachedCloseOnRunningDone_ = true;
				if (settings.closeOnLaunch)
					this->close();
			}

			// A still-"running" document is never evidence of an exit. Keep polling
			// for the real terminal status so the duplicate guard is released only
			// on a confirmed terminal state.
			return;
		}

		onDetachedGameSessionTerminal( status );
		return;
	}

	// No readable status document yet. This is normal between the spawn and the
	// helper's first write. If the helper itself is gone without leaving a terminal
	// document, release the guard: that is a verified helper death, not a timeout
	// pretending a live engine exited. The engine may still be alive in that case, so
	// the directory (with its receipt) is left for startup reconciliation rather
	// than being credited or deleted from an unconfirmed state.
	if (detachedHelperPid_ > 0 && !isProcessAlive( detachedHelperPid_ ))
	{
		::logRuntimeError() << "game-session helper " << detachedHelperPid_
		                    << " exited without a readable terminal status in " << detachedSessionDir_;
		endDetachedGameSession();
	}
}

void MainWindow::showDetachedSessionDiagnostic( const GameSession::Status & status )
{
	QString title;
	QString text;
	QString detail = status.outputTail;

	if (status.state == GameSession::State::FailedToStart)
	{
		title = "Engine failed to start";
		text = "The game session helper could not start the engine.";
		if (!status.errorString.isEmpty())
			detail = status.errorString % (detail.isEmpty() ? QString() : "\n\n" % detail);
	}
	else
	{
		title = "Engine exited shortly after launch";
		text = "The engine exited within a few seconds of starting.";
		if (status.hasExit)
		{
			text += QStringLiteral( " (exit code %1%2)" )
			        .arg( status.exitCode )
			        .arg( status.exitStatus == QProcess::CrashExit ? QStringLiteral( ", crashed" ) : QString() );
		}
		if (detail.isEmpty() && !status.errorString.isEmpty())
			detail = status.errorString;
	}

	QMessageBox box( this );
	box.setIcon( QMessageBox::Warning );
	box.setWindowTitle( title );
	box.setText( text );
	if (!detail.trimmed().isEmpty())
		box.setDetailedText( detail );
	box.exec();
}

void MainWindow::onDetachedGameSessionTerminal( const GameSession::Status & status )
{
	// The session reached a terminal state. Show the quick start/exit diagnostic,
	// then credit the receipt (or deliberately drop a non-counted session) before
	// releasing the launch guard.
	detachedStatusTimer_.stop();

	const bool failedToStart = status.state == GameSession::State::FailedToStart;
	const bool quickExit = status.state == GameSession::State::Finished && !status.countable;

	// Do not pop a diagnostic after close-on-launch already dismissed the launcher:
	// that exit is a normal end of the now-detached session.
	if (failedToStart || (quickExit && !detachedCloseOnRunningDone_))
		showDetachedSessionDiagnostic( status );

	// finalizeDetachedSession() needs the directory, so run it before endDetachedGameSession()
	// clears the in-memory session state. A failed library write keeps the receipt and the
	// terminal status in place for the next startup's reconciliation.
	finalizeDetachedSession( detachedSessionDir_, status );

	endDetachedGameSession();
}

void MainWindow::endDetachedGameSession()
{
	detachedStatusTimer_.stop();
	detachedSessionDir_.clear();
	detachedHelperPid_ = 0;
	detachedSessionClock_.invalidate();
	launchInProgress_ = false;
	ui->launchBtn->setEnabled( true );
	syncLibraryLaunchState();
}

bool MainWindow::writeDetachedAttributionSidecar( const QString & sessionDir, const PlayAttribution & attribution )
{
	GameSession::Receipt::Attribution receipt;
	receipt.sessionId = attribution.sessionId;
	receipt.recordId = attribution.recordId;

	QString error;
	if (!GameSession::Receipt::write( sessionDir, receipt, &error ))
	{
		reportRuntimeError( "Game session error",
			"Could not persist the play-attribution receipt: " % error );
		return false;
	}
	return true;
}

bool MainWindow::readDetachedAttributionSidecar( const QString & sessionDir, PlayAttribution & attribution ) const
{
	GameSession::Receipt::Attribution receipt;
	QString error;
	if (!GameSession::Receipt::read( sessionDir, receipt, &error ))
	{
		::logRuntimeError() << "game-session attribution receipt: " << error;
		return false;
	}

	attribution.sessionId = receipt.sessionId;
	attribution.recordId = receipt.recordId;
	return true;
}

bool MainWindow::isSafeDetachedSessionDir( const QString & sessionDir ) const
{
	if (sessionDir.isEmpty() || appDataDir.path().isEmpty())
		return false;
	if (!QDir::isAbsolutePath( sessionDir ))
		return false;

	const QFileInfo info( sessionDir );
	if (info.isSymLink() || !info.isDir())
		return false;
	if (!info.fileName().startsWith( QStringLiteral( "game-session-" ) ))
		return false;

	// The directory must be a direct child of our application data directory. Compare
	// canonical parents so a symlinked app data dir still works while an unrelated
	// directory (or a symlink pointing outside) is rejected.
	const QString canonicalDir = info.canonicalFilePath();
	const QString canonicalBase = QFileInfo( appDataDir.path() ).canonicalFilePath();
	if (canonicalDir.isEmpty() || canonicalBase.isEmpty())
		return false;
	if (QFileInfo( canonicalDir ).absolutePath() != canonicalBase)
		return false;

 #ifdef Q_OS_UNIX
	// Use lstat so a symlink swapped in after the checks above cannot redirect the
	// cleanup. The helper creates its directory with owner-only permissions.
	struct stat st;
	const QByteArray nativePath = QFile::encodeName( sessionDir );
	if (::lstat( nativePath.constData(), &st ) != 0)
		return false;
	if (!S_ISDIR( st.st_mode ))
		return false;
	if (st.st_uid != ::geteuid())
		return false;
	if ((st.st_mode & 077) != 0)
		return false;
 #endif

	return true;
}

void MainWindow::cleanDetachedSessionArtifacts( const QString & sessionDir )
{
	if (!isSafeDetachedSessionDir( sessionDir ))
	{
		::logRuntimeError() << "refusing to clean an unvalidated game-session directory: " << sessionDir;
		return;
	}

	const QDir dir( sessionDir );
	const QStringList artifactNames{
		QString::fromLatin1( GameSession::statusFileName ),
		QString::fromLatin1( GameSession::Receipt::attributionFileName )
	};

	for (const QString & name : artifactNames)
	{
		const QString path = dir.filePath( name );
		const QFileInfo info( path );
		// Only the exact known regular files; never follow a symlink or remove a directory.
		if (info.isSymLink() || !info.exists() || !info.isFile())
			continue;
		if (!QFile::remove( path ))
			::logRuntimeError() << "could not remove game-session artifact " << path;
	}

	// Remove the directory only when it is now empty; this never deletes recursively.
	if (!QDir().rmdir( sessionDir ))
		::logDebug() << "game-session directory is not empty after cleanup: " << sessionDir;
}

void MainWindow::finalizeDetachedSession( const QString & sessionDir, const GameSession::Status & status )
{
	if (sessionDir.isEmpty())
		return;
	if (!isSafeDetachedSessionDir( sessionDir ))
	{
		::logRuntimeError() << "ignoring a game session in an unvalidated directory: " << sessionDir;
		return;
	}
	if (status.state == GameSession::State::Running)
		return;  // a running document is never a completion

	PlayAttribution attribution;
	if (!readDetachedAttributionSidecar( sessionDir, attribution ))
	{
		// Without a readable receipt we cannot prove what to credit or that removing the
		// directory would not drop unpaid history. Leave it for a later pass.
		return;
	}

	const bool countable = status.state == GameSession::State::Finished
	                       && status.countable && status.hasExit && status.finishUtc.isValid();

	if (!countable || attribution.recordId.isEmpty())
	{
		// Deliberately not counted: a quick exit, a failed start, or a launch with no
		// single catalogued target. The receipt is not needed any more.
		cleanDetachedSessionArtifacts( sessionDir );
		return;
	}

	if (!localLibrary_)
		return;

	QString error;
	if (!localLibrary_->recordPlayedOnce( attribution.sessionId, attribution.recordId,
	                                      static_cast< qint64 >( status.elapsedSeconds ),
	                                      status.finishUtc, &error ))
	{
		// Hold the receipt and the terminal status: the session is not durably counted,
		// so removing them would lose the play history. Startup reconciliation retries.
		reportLibraryError( QStringLiteral("Could not record the play session: ") % error );
		return;
	}

	// The library stores the session UUID as a receipt, so a retry after a crash between
	// this write and the cleanup is a no-op. The artifacts are now safe to drop.
	cleanDetachedSessionArtifacts( sessionDir );
}

void MainWindow::reconcileDetachedSessions()
{
	if (!localLibrary_ || localLibrary_->isReadOnly() || appDataDir.path().isEmpty())
		return;

	// Bounded: a startup pass must not become an unbounded directory scan.
	constexpr int maxSessionsPerStartup = 32;

	// Newest first. Session names carry random suffixes, so a name sort would let a
	// batch of stale receipt-only directories (left by a crash between the receipt
	// write and the first status write) permanently occupy the budget and starve
	// newer terminal sessions. Modification time puts the sessions most likely to
	// need reconciliation in this pass; the stale ones fall to the back.
	const QDir baseDir( appDataDir.path() );
	const QStringList sessionNames = baseDir.entryList(
		{ QStringLiteral( "game-session-*" ) }, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time );

	int examined = 0;
	for (const QString & name : sessionNames)
	{
		if (examined++ >= maxSessionsPerStartup)
			break;

		const QString sessionDir = baseDir.filePath( name );
		if (!isSafeDetachedSessionDir( sessionDir ))
			continue;  // not a directory we created, or a symlink/unsafe mode

		const QString statusPath = QDir( sessionDir ).filePath( QString::fromLatin1( GameSession::statusFileName ) );
		const QFileInfo statusInfo( statusPath );
		// Absent can mean another instance is between directory creation and the first
		// status write, so skip it. Never follow a symlinked status document.
		if (statusInfo.isSymLink() || !statusInfo.isFile())
			continue;
		if (statusInfo.size() < 0 || statusInfo.size() > detachedStatusReadLimitBytes)
			continue;

		QFile statusFile( statusPath );
		if (!statusFile.open( QIODevice::ReadOnly ))
			continue;
		const QByteArray document = statusFile.read( detachedStatusReadLimitBytes + 1 );
		if (document.size() > detachedStatusReadLimitBytes)
			continue;

		QJsonParseError parseError;
		const QJsonDocument json = QJsonDocument::fromJson( document, &parseError );
		GameSession::Status status;
		if (parseError.error != QJsonParseError::NoError || !json.isObject()
		 || !GameSession::statusFromJson( json.object(), status ))
			continue;  // malformed, leave it alone

		if (status.state == GameSession::State::Running)
			continue;  // a live session, possibly owned by another launcher instance

		// The document records its own directory; require it to match so a copied or
		// tampered status cannot make us finalize a different directory.
		if (!status.sessionDir.isEmpty()
		 && QFileInfo( status.sessionDir ).canonicalFilePath() != QFileInfo( sessionDir ).canonicalFilePath())
			continue;

		finalizeDetachedSession( sessionDir, status );
	}
}

bool MainWindow::isProcessAlive( qint64 pid )
{
	if (pid <= 0)
		return false;

 #ifdef Q_OS_UNIX
	// A detached helper is re-parented, so there is no zombie to reap here. Signal 0
	// only checks existence/permission.
	if (::kill( static_cast< pid_t >( pid ), 0 ) == 0)
		return true;
	return errno == EPERM;  // exists, but owned by someone else
 #else
	// Portable helper-liveness verification is intentionally left for the next
	// unit on this platform; keep the duplicate guard until a terminal status.
	Q_UNUSED( pid );
	return true;
 #endif
}

void MainWindow::releaseLaunchGuard()
{
	if (!launchInProgress_)
		return;

	launchInProgress_ = false;
	ui->launchBtn->setEnabled( true );
	syncLibraryLaunchState();
}

QString MainWindow::resolvePlayRecordId() const
{
	if (!localLibrary_)
		return {};

	// Global and preset custom argument strings are opaque: they may inject extra content
	// files, replace the engine's file list or otherwise change what is loaded. Crediting a
	// catalogued file from the selection would then be a guess, so never attribute them.
	if (!ui->globalCmdArgsLine->text().trimmed().isEmpty()
	 || !ui->presetCmdArgsLine->text().trimmed().isEmpty())
		return {};

	// Gather the distinct effective content files exactly as the launch command does, expanding
	// DMBs. A custom command-line argument is opaque content that cannot be attributed, and more
	// than one distinct content file is ambiguous, so either case disables attribution entirely.
	QMap< QString, QString > contentByKey;
	bool opaqueArgument = false;

	forEachSelectedMapPackWithExpandedDMBs( [ &contentByKey ]( const QString & filePath )
	{
		contentByKey.insert( LocalLibrary::pathKey( filePath ), filePath );
	});
	forEachCheckedModItemWithExpandedDMBs( [ &contentByKey, &opaqueArgument ]( const Mod & mod )
	{
		if (mod.isCmdArg)
			opaqueArgument = true;
		else
			contentByKey.insert( LocalLibrary::pathKey( mod.path ), mod.path );
	});

	if (opaqueArgument || contentByKey.size() > 1)
		return {};

	if (contentByKey.size() == 1)
	{
		const std::optional< LocalLibrary::Record > record = localLibrary_->recordByPath( contentByKey.constBegin().value() );
		return record ? record->id : QString();
	}

	// No map packs or mods: the IWAD is the only content and may be credited if it is catalogued.
	if (selectedIWAD)
	{
		const std::optional< LocalLibrary::Record > record = localLibrary_->recordByPath( selectedIWAD->path );
		if (record)
			return record->id;
	}

	return {};
}

void MainWindow::recordPlayedOutcome( const PlayAttribution & attribution, const ProcessOutcome & outcome )
{
	if (!outcome.countable || attribution.sessionId.isEmpty() || attribution.recordId.isEmpty())
		return;
	if (!localLibrary_)
		return;

	QString error;
	if (!localLibrary_->recordPlayedOnce( attribution.sessionId, attribution.recordId,
	                                      outcome.durationMs / 1000, outcome.finishedUtc, &error ))
	{
		// Non-modal: the shared library error path logs and appends to the downloader log.
		reportLibraryError( QStringLiteral("Could not record the play session: ") + error );
	}
}

void MainWindow::startEngineOutputWindow( const QString & executable, const QStringList & arguments,
                                          const QString & workingDir, const EnvVars & envVars )
{
	// Heap-allocated and non-modal: executeLaunchCommand() must return so the rest of
	// the UI stays responsive. The dialog owns the child process and displays its output.
	QPointer< ProcessOutputWindow > window = new ProcessOutputWindow( this, settings.closeOutputOnSuccess );
	window->setAttribute( Qt::WA_DeleteOnClose, true );
	outputWindow_ = window;

	// Connect before starting: a synchronous FailedToStart is reported from inside
	// startProcess(), before it returns. The dialog's own finished handler runs before
	// this one because it was connected first in the constructor, so closeOnSuccessChecked
	// is already up to date when we persist it.
	connect( window, &ProcessOutputWindow::started, this, &ThisClass::onEngineProcessStarted );

	// Freeze attribution now, while the launch selection is still current: the output window is
	// non-modal, so the user may change the selection before the process finishes. The UUID is
	// the idempotency receipt and the record id is what a countable outcome will be credited to.
	const PlayAttribution attribution{
		QUuid::createUuid().toString( QUuid::WithoutBraces ).toLower(),
		resolvePlayRecordId()
	};
	connect( window, &ProcessOutputWindow::completed, this, [ this, attribution ]( const ProcessOutcome & outcome )
	{
		onEngineProcessCompleted( outcome, attribution );
	});
	connect( window, &QDialog::finished, this, [ this, window ]( int )
	{
		if (window && outputWindow_ == window)
		{
			settings.closeOutputOnSuccess = window->closeOnSuccessChecked;
			scheduleSavingOptions( true );
			outputWindow_.clear();
		}
	});

	const bool started = window->startProcess( executable, arguments, workingDir, envVars );
	if (!started && window && !window->isCompleted())
	{
		// Defensive: the dialog rejected the launch without emitting completed() (for
		// example a second call on the same dialog). Do not leave the guard stuck.
		::logRuntimeError() << "engine output window rejected the launch";
		outputWindow_.clear();
		window->deleteLater();
		releaseLaunchGuard();
	}
}

void MainWindow::onEngineProcessStarted()
{
	::logDebug() << "engine process started";

	// Future playtime attribution can record the session start here.
}

void MainWindow::onEngineProcessCompleted( const ProcessOutcome & outcome, const PlayAttribution & attribution )
{
	// Release the duplicate guard as soon as the launch has a terminal result, even if
	// the viewer stays open so the user can read the output.
	releaseLaunchGuard();

	if (outcome.status == ProcessStatus::FailedToStart)
	{
		// The viewer already shows the failure in its status line; add a log-only
		// diagnostic instead of nesting an exec() loop or duplicating the window error.
		::logRuntimeError() << "engine failed to start: " << outcome.errorString;
	}
	else if (outcome.status == ProcessStatus::ExitedWithError || outcome.status == ProcessStatus::Crashed)
	{
		::logInfo() << "engine exited with " << toString( outcome.status ) << ", code " << outcome.exitCode;
	}

	// Credit the launch's frozen target only when the outcome is countable, exactly once per
	// session UUID. This never imports, relinks or changes a preset.
	recordPlayedOutcome( attribution, outcome );
}

void MainWindow::executeLaunchCommand()
{
	// Guard against launching the same engine twice (e.g. by rapidly double-clicking "Launch!"
	// or clicking again while the first copy is still loading). The detached launch returns
	// immediately, so without this a second click would spawn a second copy of the engine.
	if (launchInProgress_)
		return;

	if (!selectedPreset)
	{
		reportUserError( "No preset selected", "Select a preset from the preset list." );
		return;
	}
	if (!selectedEngine)
	{
		reportUserError( "No engine selected", "No Doom engine is selected." );
		return;  // no point in generating a command if we don't even know the engine, it determines everything
	}

	QString currentWorkingDir = pathConvertor.workingDir().path();
	QString engineExeDir = fs::getAbsoluteParentDir( selectedEngine->executablePath );

	// Make sure the alternative dirs exist, because engine may not create it if some of the file paths point there.
	if ((!ui->altConfigDirLine->text().isEmpty() && !makeSureDirExists( activeConfigDir, ui->altConfigDirLine ))
	 || (!ui->altSaveDirLine->text().isEmpty() && !makeSureDirExists( activeSaveDir, ui->altSaveDirLine ))
	 || (!ui->altDemoDirLine->text().isEmpty() && !makeSureDirExists( activeDemoDir, ui->altDemoDirLine ))
	 || (!ui->altScreenshotDirLine->text().isEmpty() && !makeSureDirExists( activeScreenshotDir, ui->altScreenshotDirLine )))
	{
		return;
	}

	// Re-run the command construction, but display error message and abort when there is invalid path.
	// - The engine must be launched using absolute path, because some engines cannot handle being started
	//   from another directory with relative executable path (looking at you Crispy Doom, fix your shit!).
	// - All paths will be relative to the engine's dir, because working dir will be set to the engine's dir when started.
	// - When sending arguments to the process directly and skipping the shell parsing, the quotes are undesired.
	auto cmd = generateLaunchCommand({
		.selectedEngine = *selectedEngine,
		.exePathStyle = PathStyle::Absolute,
		.runnersWorkingDir = currentWorkingDir,
		.quotePaths = false,
		.verifyPaths = true,
	});

	if (cmd.executable.isNull())
	{
		return;  // errors are already shown during the generation
	}

	// If extra permissions are needed to run the engine inside its sandbox environment, better ask the user.
	if (settings.askForSandboxPermissions && !cmd.extraPermissions.isEmpty())
	{
		int answer = askForExtraPermissions( *selectedEngine, cmd.extraPermissions );
		if (answer != QMessageBox::Yes)
		{
			return;
		}
	}

	logDebug().quote() << cmd.executable << ' ' << cmd.arguments;

	// We need to start the process with the working dir set to the engine's dir,
	// because some engines search for their own files in the working dir and would fail if started from elsewhere.
	// The command paths are always generated relative to the engine's dir.
	const QString & processWorkingDir = engineExeDir;

	// merge optional environment variables defined globally and defined for this preset
	EnvVars envVars = globalOpts.envVars;
	envVars += selectedPreset->envVars;

	// From this point on the engine is (about to be) launched - block re-clicks so a rapid
	// second "Launch!" press doesn't start another copy of the same engine.
	launchInProgress_ = true;
	ui->launchBtn->setEnabled( false );
	syncLibraryLaunchState();

	if (settings.showEngineOutput)
	{
		startEngineOutputWindow( cmd.executable, cmd.arguments, processWorkingDir, envVars );
	}
	else
	{
		// Launch this executable as a hidden game-session helper. The helper
		// supervises the engine as a direct child and publishes a bounded status
		// document; the launcher polls that document for the quick start/exit
		// diagnostic, to release the duplicate guard, and to close once the engine
		// has actually been observed running.
		startDetachedGameSession( cmd.executable, cmd.arguments, processWorkingDir, envVars );
	}
}
