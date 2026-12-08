# Step 2 local library dialog

`Sources/LocalLibraryDialog.hpp` is a header-only Qt Widgets browser for the
persistent `LocalLibrary` store. It stays independent of the downloader and of
preset storage: another component can include it and supply its own
"add to preset" callback. `MainWindow` does exactly that, as described in
[Main-window integration](#main-window-integration) below.

The file has no `Q_OBJECT`, so it needs no moc step and does not have to be
listed in `DoomRunner.pro` unless a source file includes it.

## Contract

```cpp
inline void showLocalLibraryDialog(
    QWidget * parent,
    LocalLibrary & library,
    const QString & loadError,
    const std::function< void( const QString & ) > & addToPreset
);
```

`loadError` is the error string returned by `LocalLibrary::load()`; pass an
empty string after a successful load. The dialog uses `library.isReadOnly()` and
that error to explain a failed or read-only store.

`addToPreset` is invoked **only** when the user explicitly clicks **Add to
preset** on a selected record that is present on disk and engine-loadable. The
dialog passes the stored path; the caller must validate it again and is the
only component that changes preset state.

## Main-window integration

`MainWindow` adds a **Local library...** action to the existing application menu in
code (the `.ui` file is unchanged). The action opens this dialog with the
store initialized by `initLocalLibrary()` and passes
`localLibrary_->errorString()` when `load()` failed, so a broken or read-only
store is explained in the dialog banner.

The supplied callback revalidates the path in `MainWindow` before touching any
state:

1. the path must still be a present file whose suffix is engine-loadable
   (generic `.zip`/`.7z`/`.pk7` archives are rejected);
2. a non-separator preset must currently be selected.

On success the file follows the same append path as **Add mod** (`modAdd()`): it
is appended to the visible mod list and the selected preset, map names are
refreshed when relevant, options are scheduled for saving and the launch command
is updated. Existing mods are never replaced or reordered, and adding a library
file never creates, selects or otherwise changes presets.

## What the dialog does

| Action | Behaviour |
| --- | --- |
| List | Title, author, date, present/missing state, play history and stored path. Metadata is rendered as plain text. |
| Import files... | Opens a file picker and calls `importLocalPath()` for each chosen file. Disabled on a read-only store. |
| Edit... | Edits title, author and description through `updateMetadata()`. Only changed fields are marked personal. Disabled on a read-only store. |
| Relink... | Enabled only for a selected missing record. Calls `relink(id, newPath)`, so the UUID and personal metadata are preserved. Disabled on a read-only store. |
| Reveal folder | Opens the containing directory with `QUrl::fromLocalFile()` and `QDesktopServices::openUrl()`. |
| Show artwork | Extracts and previews embedded title artwork in a worker thread; the preview is never written to the store. |
| Scan metadata | Reads a bounded TXT sidecar (or a TXT member inside a ZIP/PK3) on a worker thread and applies non-personal title/author/description/date values through `applyScannedMetadata()`. Enabled only for a present record in a writable store; at most one scan runs at a time. |
| Refresh | Re-stats the known records (`refreshMissingStates()`); it never scans directories. |
| Add to preset | Calls the supplied callback with the stored path. Enabled only for a present engine-loadable file. Generic `.zip`, `.7z` and `.pk7` archives are rejected; `.pk3`/`.pkz` mods are accepted. |

The dialog never downloads or scans directories. It reads the store snapshot,
stats the recorded paths, and only touches the file system when the user
explicitly asks for artwork or a metadata scan. A scan copies the record UUID
and stored path into an immutable request context, runs the read-only
`LibraryMetadataScan::scan()` off the GUI thread and applies the result only
after the same record, at the same path, is still selected. A selection change,
a relink or closing the dialog drops a late result. The parsed date is shown in
the list's **Date** column.

## Read-only store

When `LocalLibrary::load()` fails, the library becomes read-only. The dialog
still shows the error banner and the (empty) list, and reveal/refresh remain
available where a selection exists. Import, relink and edit are disabled with
tooltips explaining why. The store bytes are never modified by this component.

## Dependency note

The engine-loadable check uses `doom::getModSuffixes()` from `DoomFiles.hpp`.
As everywhere else in the application, `doom::initFileNameSuffixes()` must have
been called first; `main.cpp` already does this before any window is created.

## Verification

A disposable Qt Widgets probe compiled this header against the staged Qt 6 at
`/var/tmp/drp-qt6-build/stage` and exercised the list, the explicit
add-to-preset contract (WAD accepted, ZIP rejected), missing-state refresh and
read-only mode offscreen. The probe is not part of the repository.
