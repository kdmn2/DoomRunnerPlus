//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: persistent library of local WAD/mod files, independent from options and presets
//======================================================================================================================

#ifndef LOCAL_LIBRARY_INCLUDED
#define LOCAL_LIBRARY_INCLUDED


#include "Essential.hpp"

#include <QString>
#include <QStringList>
#include <QList>
#include <QDateTime>

#include <optional>


class QLockFile;


//======================================================================================================================
/** A small, versioned JSON store of files that the user has downloaded or imported into the local library.
  *
  * The store is deliberately independent from options.json and from presets.  It is written atomically with
  * QSaveFile (no direct-write fallback), so a crash during save cannot leave a half-written file.  Each mutation
  * acquires a lock file next to the store, re-reads the latest on-disk content under that lock and only then writes,
  * so two running instances cannot silently overwrite each other's changes.
  *
  * A successfully loaded store is writable.  If the file exists but is corrupted, is larger than MaxStoreBytes or
  * uses an unsupported format/version, load() fails and the object becomes read-only: all mutations fail without
  * touching the existing bytes.  The caller can show the error and let the user repair or remove the file manually.
  *
  * Contract for UI integration:
  *  - Construct with an absolute path, normally <appDataDir>/local-library.json (see defaultFileName()).
  *  - Call load() once, then use records() / recordById() / recordByPath() for display.
  *  - After a successful download, call importDownload() with the metadata that is known at that time.
  *  - For a file that was added manually, call importLocalPath().
  *  - Both import functions de-duplicate by canonical path only.  A source id is provenance and may repeat at
  *    different paths; importing the same source id at a new path creates a separate record instead of moving
  *    the existing one.  Importing an already known file updates source metadata but never replaces text the
  *    user has edited.
  *  - updateMetadata() is the way to save user-edited title/author/description/date/artwork/collections.
  *  - relink() updates the stored path without moving anything on disk; moveFile() moves the file and updates the
  *    record in one operation.  Both preserve id and personal metadata and refuse path collisions.  relink() is
  *    also the explicit recovery when a file has moved, because imports never assume a move from a source id.
  *  - refreshMissingStates() / records() never delete records.  A missing file is only marked missing.
  */
class LocalLibrary {

 public:

	/// Version of the JSON schema written by this build.  A different on-disk version makes the store read-only.
	static constexpr int FormatVersion = 1;

	/// Refuse to parse unexpectedly large stores.
	static constexpr qint64 MaxStoreBytes = 16 * 1024 * 1024;

	/// Upper bound of records in one store.
	static constexpr int MaxRecords = 100000;

	/// Upper bound of remembered play receipts (see recordPlayedOnce()).
	/** A receipt is stored as its 36 character UUID plus JSON quoting, indentation and a separator, i.e. well
	  * below 64 bytes.  At this limit the receipt list stays under roughly 3 MiB, comfortably inside
	  * MaxStoreBytes.  Reaching the limit makes recordPlayedOnce() fail explicitly instead of discarding older
	  * receipts: a pruned receipt could be replayed after a restart and would double-count play time. */
	static constexpr int MaxPlayedReceipts = 65536;

	/// Recommended file name inside the application data dir.
	static QString defaultFileName();

	/// One known local file.
	struct Record
	{
		QString id;               ///< stable UUID, never changes when the file is moved or relinked
		QString path;             ///< canonical absolute path, unless the file is missing (still absolute and cleaned)
		bool missing = false;     ///< true when QFileInfo(path).isFile() is false; recomputed for every listing
		qint64 fileSize = -1;     ///< size in bytes of the last successful stat, -1 if unknown/missing

		// Effective text shown to the user.  These are source values unless the corresponding field is personal.
		QString title;
		QString author;
		QString description;
		QString date;             ///< free-form date, usually YYYY-MM-DD from the download source
		QString artwork;          ///< artwork reference (path, URL or another stable key), not loaded here

		// Last metadata supplied by an import/scan.  Kept so a future UI can display provenance or revert an edit.
		QString sourceTitle;
		QString sourceAuthor;
		QString sourceDescription;
		QString sourceDate;
		QString sourceArtwork;

		/// Names of effective fields that the user has edited: title, author, description, date, artwork, collections.
		/** These fields are not overwritten by a later import/scan. */
		QStringList personalFields;

		QStringList collections;  ///< user/source tags; unioned by imports unless "collections" is personal
		QString source;           ///< source identifier, e.g. "idgames"; empty for purely local imports
		QString sourceId;         ///< identifier within that source; provenance only, not unique across records

		qint64 elapsedSeconds = 0; ///< accumulated play time
		QString lastPlayed;        ///< ISO-8601 UTC timestamp of the last play session, empty if never played

		QString importedAt;        ///< ISO-8601 UTC timestamp when this record was first created
		QString updatedAt;         ///< ISO-8601 UTC timestamp of the last metadata/file-state change

		bool hasPersonalField( const QString & field ) const  { return personalFields.contains( field ); }
	};

	/// Metadata of a successful download or of a local file being added.
	struct ImportInfo
	{
		QString path;             ///< file path as reported by the downloader or file picker
		QString title;
		QString author;
		QString description;
		QString date;
		QString artwork;
		QStringList collections;
		QString source;           ///< e.g. "idgames"; may be empty for local files
		QString sourceId;         ///< e.g. the /idgames file id; may be empty if unknown
	};

	/// One local file in a batch import.  Batch imports carry no sourceId.
	struct LocalImport
	{
		QString path;   ///< file path as reported by the directory scan
		QString title;  ///< optional title; an empty string leaves the effective title unset
	};

	/// User-editable fields.  A field that is set becomes personal and will survive later imports/scans.
	struct MetadataPatch
	{
		std::optional< QString > title;
		std::optional< QString > author;
		std::optional< QString > description;
		std::optional< QString > date;
		std::optional< QString > artwork;
		std::optional< QStringList > collections;
	};

	explicit LocalLibrary( QString filePath );
	~LocalLibrary();

	LocalLibrary( const LocalLibrary & ) = delete;
	LocalLibrary & operator=( const LocalLibrary & ) = delete;

	//-- disk lifecycle -----------------------------------------------------------------------------------------------

	/// Loads the store.  A non-existent file is a valid empty library.
	/// @returns false and sets the object read-only if the file exists but cannot be read or parsed safely.
	bool load( QString * error = nullptr );

	/// Re-reads the store from disk.  Same semantics as load().
	bool reload( QString * error = nullptr );

	QString filePath() const                             { return _filePath; }
	QString lockFilePath() const;
	bool isLoaded() const                                { return _loaded; }
	bool isReadOnly() const                              { return _readOnly; }
	QString errorString() const                          { return _error; }

	/// Recomputes missing/fileSize from the current file system without writing anything.
	void refreshMissingStates();

	//-- queries ------------------------------------------------------------------------------------------------------

	/// Returns a snapshot with missing/fileSize refreshed from the current file system.
	QList< Record > records() const;

	/// Returns one record with missing/fileSize refreshed, or nullopt if the id is unknown.
	std::optional< Record > recordById( const QString & id ) const;

	/// Returns one record with missing/fileSize refreshed, or nullopt if the path is unknown.
	std::optional< Record > recordByPath( const QString & path ) const;

	//-- importing ----------------------------------------------------------------------------------------------------

	/// Imports or updates a successful download.
	/** De-duplicates by canonical path only; a source id is provenance and never moves an existing record.
	  * @returns the stable record id, or an empty string on failure. */
	QString importDownload( const ImportInfo & info, QString * error = nullptr );

	/// Imports or updates a local file with no remote metadata.
	/** De-duplicates by canonical path; preserves personal fields.
	  * @returns the stable record id, or an empty string on failure. */
	QString importLocalPath( const QString & path, QString * error = nullptr );

	/// Imports or updates several local files in one transaction.
	/** All items share source and collections and carry no sourceId (the source of extracted downloads).
	  * The whole batch is canonicalized, validated, de-duplicated by path identity and then written with a
	  * single lock/reload and one atomic commit.  Existing records keep their id and personal fields.
	  * The operation is all-or-nothing: if any item is invalid or the store cannot be written, no record is
	  * persisted and the in-memory state is left unchanged.
	  * @returns true when every item was imported or updated; false with error set otherwise. */
	bool importLocalPaths(
		const QList< LocalImport > & items, const QString & source, const QStringList & collections,
		QString * error = nullptr );

	//-- editing ------------------------------------------------------------------------------------------------------

	/// Applies user edits.  Every provided field is marked personal and will not be overwritten by later imports.
	bool updateMetadata( const QString & id, const MetadataPatch & patch, QString * error = nullptr );

	/// Applies metadata inferred by a scan to an existing record without making it personal.
	/** Only non-empty title, author, description and date values are applied.  They are stored as source metadata
	  * and replace the effective field only when that field is not personal.  Artwork and collections in the patch
	  * are ignored.  The record's path, missing state, file size, source identity, collections and play history are
	  * never changed.
	  *
	  * expectedPath guards against applying stale scan results to a record that was relinked or moved after the
	  * scan: the call fails unless it still identifies the record's stored path.  The call also fails when the
	  * record id is unknown; it never registers a new record.
	  *
	  * @returns true when the metadata was applied or no field needed changing; false with error set otherwise. */
	bool applyScannedMetadata(
		const QString & id, const QString & expectedPath, const MetadataPatch & patch, QString * error = nullptr );

	/// Adds elapsedSeconds to the play counter and sets lastPlayed to the current UTC time.
	bool recordPlayed( const QString & id, qint64 elapsedSeconds, QString * error = nullptr );

	/// Records one finished play session exactly once, keyed by a UUID receipt.
	/** sessionId identifies the play session (normally the launch/session UUID) and must be a valid UUID.  The
	  * store remembers accepted receipts, so replaying the same sessionId - in the same process, after a restart
	  * or through a concurrent writer - is acknowledged with true and never adds elapsedSeconds twice.  Receipts
	  * are global to the store, not per record.
	  *
	  * elapsedSeconds is added even when finishedAt is older than the stored lastPlayed; lastPlayed only ever
	  * moves forward, so out-of-order receipts cannot rewind it.  finishedAt must be a valid date/time and is
	  * stored in UTC.
	  *
	  * The receipt list is bounded by MaxPlayedReceipts.  When it is full the call fails explicitly and writes
	  * nothing instead of pruning receipts that could still be replayed.
	  *
	  * @returns true when the play was recorded or the receipt was already known; false on error. */
	bool recordPlayedOnce( const QString & sessionId, const QString & recordId, qint64 elapsedSeconds,
		const QDateTime & finishedAt, QString * error = nullptr );

	//-- relocation ---------------------------------------------------------------------------------------------------

	/// Changes the stored path only.  Does not touch the file on disk.  Preserves id and metadata.
	/** Refuses a path that is already used by another record. */
	bool relink( const QString & id, const QString & newPath, QString * error = nullptr );

	/// Moves the file on disk to newPath and updates the record.  Preserves id and metadata.
	/** Refuses a destination that exists or is already used by another record, and refuses to move a missing file
	  * (use relink() for that).  If the database write fails after the move, the file is moved back. */
	bool moveFile( const QString & id, const QString & newPath, QString * error = nullptr );

	//-- helpers ------------------------------------------------------------------------------------------------------

	/// Absolute cleaned path, with symlinks resolved when the file exists.
	static QString canonicalPath( const QString & path );

	/// Comparison key for canonicalPath(): case-folded on Windows, exact elsewhere.
	static QString pathKey( const QString & path );

	/// True for a syntactically valid UUID.
	static bool isValidRecordId( const QString & id );

 private:

	struct Snapshot
	{
		QList< Record > records;
		QStringList playedReceipts;
	};

	bool readSnapshot( Snapshot & out, QString * error ) const;
	bool writeSnapshot( const Snapshot & snapshot, QString * error ) const;
	bool lockAndLoad( QLockFile & lock, Snapshot & latest, QString * error );

	QString importInfo( const ImportInfo & info, QString * error );

	static int findById( const QList< Record > & records, const QString & id );
	static int findByPathKey( const QList< Record > & records, const QString & key );
	static void refreshFileState( Record & record );
	static QString newRecordId( const QList< Record > & records );

	QString _filePath;
	QList< Record > _records;
	QString _error;
	bool _loaded = false;
	bool _readOnly = false;
};


//======================================================================================================================


#endif // LOCAL_LIBRARY_INCLUDED
