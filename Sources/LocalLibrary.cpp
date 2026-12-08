//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: persistent library of local WAD/mod files, independent from options and presets
//======================================================================================================================

#include "LocalLibrary.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <cmath>


//======================================================================================================================
// constants and small helpers

namespace {

constexpr char StoreFormat [] = "doomrunnerplus-local-library";

constexpr int MaxPathLength = 32768;
constexpr int MaxTitleLength = 4096;
constexpr int MaxDescriptionLength = 128 * 1024;
constexpr int MaxDateLength = 128;
constexpr int MaxArtworkLength = 4096;
constexpr int MaxSourceLength = 512;
constexpr int MaxSourceIdLength = 512;
constexpr int MaxCollectionLength = 256;
constexpr int MaxCollections = 256;
constexpr int MaxTimestampLength = 64;
constexpr int MaxPersonalFieldLength = 32;

/// Largest integer that JSON's double-based numbers represent exactly.
constexpr qint64 MaxJsonInteger = qint64( 1 ) << 53;

const QString personalFieldNames [] = {
	QStringLiteral("title"),
	QStringLiteral("author"),
	QStringLiteral("description"),
	QStringLiteral("date"),
	QStringLiteral("artwork"),
	QStringLiteral("collections"),
};

QString nowIso()
{
	return QDateTime::currentDateTimeUtc().toString( Qt::ISODate );
}

/// Comparison key for an already canonical stored path.  Unlike pathKey(), this never touches the file system.
/** Record.path is canonical by construction, so cleaning the string is enough.  Batch imports use this to build
  * the lookup index once instead of canonicalizing every record for every incoming file. */
QString storedPathKey( const QString & canonicalPath )
{
	QString key = QDir::cleanPath( canonicalPath );
 #if defined( Q_OS_WIN )
	key = key.toLower();
 #endif
	return key;
}

QString recordContext( int index )
{
	return QStringLiteral("Record %1").arg( index );
}

bool validText( const QString & text, int maxLength, const QString & field, QString * error )
{
	if (text.size() > maxLength)
	{
		if (error)
			*error = field + QStringLiteral(" is too long (maximum %1 characters).").arg( maxLength );
		return false;
	}
	if (text.contains( QChar( 0 ) ))
	{
		if (error)
			*error = field + QStringLiteral(" contains a NUL character.");
		return false;
	}
	return true;
}

bool validCollections( const QStringList & collections, const QString & field, QString * error )
{
	if (collections.size() > MaxCollections)
	{
		if (error)
			*error = field + QStringLiteral(" has too many entries (maximum %1).").arg( MaxCollections );
		return false;
	}

	QSet< QString > seen;
	for (const QString & collection : collections)
	{
		if (collection.isEmpty())
		{
			if (error)
				*error = field + QStringLiteral(" contains an empty entry.");
			return false;
		}
		if (!validText( collection, MaxCollectionLength, field + QStringLiteral(" entry"), error ))
			return false;
		if (seen.contains( collection ))
		{
			if (error)
				*error = field + QStringLiteral(" contains a duplicate entry \"%1\".").arg( collection );
			return false;
		}
		seen.insert( collection );
	}
	return true;
}

bool optionalString(
	const QJsonObject & object, const QString & key, int maxLength,
	QString & destination, const QString & context, QString * error
){
	if (!object.contains( key ))
		return true;

	const QJsonValue value = object.value( key );
	if (!value.isString())
	{
		if (error)
			*error = context + QStringLiteral(".") + key + QStringLiteral(" must be a string.");
		return false;
	}

	QString text = value.toString();
	QString fieldError;
	if (!validText( text, maxLength, context + QStringLiteral(".") + key, &fieldError ))
	{
		if (error)
			*error = fieldError;
		return false;
	}

	destination = std::move( text );
	return true;
}

bool optionalBool(
	const QJsonObject & object, const QString & key,
	bool & destination, const QString & context, QString * error
){
	if (!object.contains( key ))
		return true;

	const QJsonValue value = object.value( key );
	if (!value.isBool())
	{
		if (error)
			*error = context + QStringLiteral(".") + key + QStringLiteral(" must be a bool.");
		return false;
	}

	destination = value.toBool();
	return true;
}

bool optionalInt64(
	const QJsonObject & object, const QString & key, qint64 minValue, qint64 maxValue,
	qint64 & destination, const QString & context, QString * error
){
	if (!object.contains( key ))
		return true;

	const QJsonValue value = object.value( key );
	if (!value.isDouble())
	{
		if (error)
			*error = context + QStringLiteral(".") + key + QStringLiteral(" must be an integer.");
		return false;
	}

	const double number = value.toDouble();
	if (!std::isfinite( number ) || number < double( minValue ) || number > double( maxValue )
		|| number != std::floor( number ))
	{
		if (error)
			*error = context + QStringLiteral(".") + key
				+ QStringLiteral(" is outside the allowed integer range.");
		return false;
	}

	destination = qint64( number );
	return true;
}

bool optionalStringArray(
	const QJsonObject & object, const QString & key, int maxCount, int maxLength, bool allowEmptyItems,
	QStringList & destination, const QString & context, QString * error
){
	if (!object.contains( key ))
		return true;

	const QJsonValue value = object.value( key );
	if (!value.isArray())
	{
		if (error)
			*error = context + QStringLiteral(".") + key + QStringLiteral(" must be an array.");
		return false;
	}

	const QJsonArray array = value.toArray();
	if (array.size() > maxCount)
	{
		if (error)
			*error = context + QStringLiteral(".") + key
				+ QStringLiteral(" has too many entries (maximum %1).").arg( maxCount );
		return false;
	}

	QStringList result;
	QSet< QString > seen;
	for (const QJsonValue & item : array)
	{
		if (!item.isString())
		{
			if (error)
				*error = context + QStringLiteral(".") + key + QStringLiteral(" must contain only strings.");
			return false;
		}
		const QString text = item.toString();
		if (!allowEmptyItems && text.isEmpty())
		{
			if (error)
				*error = context + QStringLiteral(".") + key + QStringLiteral(" must not contain empty strings.");
			return false;
		}
		QString fieldError;
		if (!validText( text, maxLength, context + QStringLiteral(".") + key, &fieldError ))
		{
			if (error)
				*error = fieldError;
			return false;
		}
		if (seen.contains( text ))
		{
			if (error)
				*error = context + QStringLiteral(".") + key
					+ QStringLiteral(" contains a duplicate entry \"%1\".").arg( text );
			return false;
		}
		seen.insert( text );
		result.append( text );
	}

	destination = std::move( result );
	return true;
}

QString normalizeRecordId( const QString & id )
{
	return QUuid::fromString( id ).toString( QUuid::WithoutBraces ).toLower();
}

bool parseRecord( const QJsonValue & value, int index, LocalLibrary::Record & record, QString * error )
{
	const QString context = recordContext( index );

	if (!value.isObject())
	{
		if (error)
			*error = context + QStringLiteral(" is not a JSON object.");
		return false;
	}

	const QJsonObject object = value.toObject();

	if (!object.contains( QStringLiteral("id") ) || !object.value( QStringLiteral("id") ).isString())
	{
		if (error)
			*error = context + QStringLiteral(".id is missing or is not a string.");
		return false;
	}
	const QString id = object.value( QStringLiteral("id") ).toString();
	if (!LocalLibrary::isValidRecordId( id ))
	{
		if (error)
			*error = context + QStringLiteral(".id \"%1\" is not a valid UUID.").arg( id );
		return false;
	}
	record.id = normalizeRecordId( id );

	if (!object.contains( QStringLiteral("path") ) || !object.value( QStringLiteral("path") ).isString())
	{
		if (error)
			*error = context + QStringLiteral(".path is missing or is not a string.");
		return false;
	}
	QString path = object.value( QStringLiteral("path") ).toString();
	if (path.isEmpty() || path.size() > MaxPathLength || path.contains( QChar( 0 ) )
		|| !QDir::isAbsolutePath( path ))
	{
		if (error)
			*error = context + QStringLiteral(".path must be a non-empty absolute path (maximum %1 characters).")
				.arg( MaxPathLength );
		return false;
	}
	record.path = std::move( path );

	if (!optionalBool( object, QStringLiteral("missing"), record.missing, context, error ))
		return false;
	if (!optionalInt64( object, QStringLiteral("size"), -1, MaxJsonInteger, record.fileSize, context, error ))
		return false;

	if (!optionalString( object, QStringLiteral("title"), MaxTitleLength, record.title, context, error )
		|| !optionalString( object, QStringLiteral("author"), MaxTitleLength, record.author, context, error )
		|| !optionalString( object, QStringLiteral("description"), MaxDescriptionLength, record.description, context, error )
		|| !optionalString( object, QStringLiteral("date"), MaxDateLength, record.date, context, error )
		|| !optionalString( object, QStringLiteral("artwork"), MaxArtworkLength, record.artwork, context, error )
		|| !optionalString( object, QStringLiteral("sourceTitle"), MaxTitleLength, record.sourceTitle, context, error )
		|| !optionalString( object, QStringLiteral("sourceAuthor"), MaxTitleLength, record.sourceAuthor, context, error )
		|| !optionalString( object, QStringLiteral("sourceDescription"), MaxDescriptionLength, record.sourceDescription, context, error )
		|| !optionalString( object, QStringLiteral("sourceDate"), MaxDateLength, record.sourceDate, context, error )
		|| !optionalString( object, QStringLiteral("sourceArtwork"), MaxArtworkLength, record.sourceArtwork, context, error )
		|| !optionalString( object, QStringLiteral("source"), MaxSourceLength, record.source, context, error )
		|| !optionalString( object, QStringLiteral("sourceId"), MaxSourceIdLength, record.sourceId, context, error )
		|| !optionalString( object, QStringLiteral("lastPlayed"), MaxTimestampLength, record.lastPlayed, context, error )
		|| !optionalString( object, QStringLiteral("importedAt"), MaxTimestampLength, record.importedAt, context, error )
		|| !optionalString( object, QStringLiteral("updatedAt"), MaxTimestampLength, record.updatedAt, context, error ))
	{
		return false;
	}

	if (!optionalStringArray(
		object, QStringLiteral("personalFields"), 6, MaxPersonalFieldLength, /*allowEmptyItems*/ false,
		record.personalFields, context, error
	)){
		return false;
	}
	for (const QString & field : record.personalFields)
	{
		bool known = false;
		for (const QString & name : personalFieldNames)
		{
			if (field == name)
			{
				known = true;
				break;
			}
		}
		if (!known)
		{
			if (error)
				*error = context + QStringLiteral(".personalFields contains unknown field \"%1\".").arg( field );
			return false;
		}
	}

	if (!optionalStringArray(
		object, QStringLiteral("collections"), MaxCollections, MaxCollectionLength, /*allowEmptyItems*/ false,
		record.collections, context, error
	)){
		return false;
	}

	if (!optionalInt64(
		object, QStringLiteral("elapsedSeconds"), 0, MaxJsonInteger, record.elapsedSeconds, context, error
	)){
		return false;
	}

	return true;
}

QJsonObject serializeRecord( const LocalLibrary::Record & record )
{
	QJsonObject object;
	object.insert( QStringLiteral("id"), record.id );
	object.insert( QStringLiteral("path"), record.path );
	object.insert( QStringLiteral("missing"), record.missing );
	if (record.fileSize >= 0)
		object.insert( QStringLiteral("size"), QJsonValue( double( record.fileSize ) ) );

	object.insert( QStringLiteral("title"), record.title );
	object.insert( QStringLiteral("author"), record.author );
	object.insert( QStringLiteral("description"), record.description );
	object.insert( QStringLiteral("date"), record.date );
	object.insert( QStringLiteral("artwork"), record.artwork );

	object.insert( QStringLiteral("sourceTitle"), record.sourceTitle );
	object.insert( QStringLiteral("sourceAuthor"), record.sourceAuthor );
	object.insert( QStringLiteral("sourceDescription"), record.sourceDescription );
	object.insert( QStringLiteral("sourceDate"), record.sourceDate );
	object.insert( QStringLiteral("sourceArtwork"), record.sourceArtwork );

	object.insert( QStringLiteral("personalFields"), QJsonArray::fromStringList( record.personalFields ) );
	object.insert( QStringLiteral("collections"), QJsonArray::fromStringList( record.collections ) );
	object.insert( QStringLiteral("source"), record.source );
	object.insert( QStringLiteral("sourceId"), record.sourceId );

	object.insert( QStringLiteral("elapsedSeconds"), QJsonValue( double( record.elapsedSeconds ) ) );
	object.insert( QStringLiteral("lastPlayed"), record.lastPlayed );
	object.insert( QStringLiteral("importedAt"), record.importedAt );
	object.insert( QStringLiteral("updatedAt"), record.updatedAt );

	return object;
}

bool parsePlayedReceipts( const QJsonObject & root, QStringList & destination, QString * error )
{
	const QString key = QStringLiteral("playedReceipts");

	// Stores written before receipts existed (and all v1 stores that never recorded a play) have no such field.
	if (!root.contains( key ))
		return true;

	const QJsonValue value = root.value( key );
	if (!value.isArray())
	{
		if (error)
			*error = key + QStringLiteral(" must be an array.");
		return false;
	}

	const QJsonArray array = value.toArray();
	if (array.size() > LocalLibrary::MaxPlayedReceipts)
	{
		if (error)
			*error = key + QStringLiteral(" has too many entries (maximum %1).")
				.arg( LocalLibrary::MaxPlayedReceipts );
		return false;
	}

	QStringList result;
	QSet< QString > seen;
	for (const QJsonValue & item : array)
	{
		if (!item.isString())
		{
			if (error)
				*error = key + QStringLiteral(" must contain only strings.");
			return false;
		}

		const QString text = item.toString();
		if (!LocalLibrary::isValidRecordId( text ))
		{
			if (error)
				*error = key + QStringLiteral(" contains an invalid UUID receipt \"%1\".").arg( text );
			return false;
		}

		const QString normalized = normalizeRecordId( text );
		if (seen.contains( normalized ))
		{
			if (error)
				*error = key + QStringLiteral(" contains duplicate receipt \"%1\".").arg( normalized );
			return false;
		}
		seen.insert( normalized );
		result.append( normalized );
	}

	destination = std::move( result );
	return true;
}

void applySourceInfo( LocalLibrary::Record & record, const LocalLibrary::ImportInfo & info )
{
	auto applyField = [ &record ](
		const QString & incoming, QString & sourceField, QString & effectiveField, const QString & fieldName
	){
		if (incoming.isEmpty())
			return;
		sourceField = incoming;
		if (!record.hasPersonalField( fieldName ))
			effectiveField = incoming;
	};

	applyField( info.title, record.sourceTitle, record.title, QStringLiteral("title") );
	applyField( info.author, record.sourceAuthor, record.author, QStringLiteral("author") );
	applyField( info.description, record.sourceDescription, record.description, QStringLiteral("description") );
	applyField( info.date, record.sourceDate, record.date, QStringLiteral("date") );
	applyField( info.artwork, record.sourceArtwork, record.artwork, QStringLiteral("artwork") );

	if (!info.collections.isEmpty() && !record.hasPersonalField( QStringLiteral("collections") ))
	{
		for (const QString & collection : info.collections)
		{
			if (!record.collections.contains( collection ))
				record.collections.append( collection );
		}
	}

	if (!info.source.isEmpty())
		record.source = info.source;
	if (!info.sourceId.isEmpty())
		record.sourceId = info.sourceId;
}

bool validateImportInfo( const LocalLibrary::ImportInfo & info, QString * error )
{
	if (!validText( info.title, MaxTitleLength, QStringLiteral("title"), error )
		|| !validText( info.author, MaxTitleLength, QStringLiteral("author"), error )
		|| !validText( info.description, MaxDescriptionLength, QStringLiteral("description"), error )
		|| !validText( info.date, MaxDateLength, QStringLiteral("date"), error )
		|| !validText( info.artwork, MaxArtworkLength, QStringLiteral("artwork"), error )
		|| !validText( info.source, MaxSourceLength, QStringLiteral("source"), error )
		|| !validText( info.sourceId, MaxSourceIdLength, QStringLiteral("sourceId"), error ))
	{
		return false;
	}

	return validCollections( info.collections, QStringLiteral("collections"), error );
}

} // namespace


//======================================================================================================================
// construction and disk lifecycle

LocalLibrary::LocalLibrary( QString filePath )
	: _filePath( canonicalPath( filePath ) )
{
}

LocalLibrary::~LocalLibrary() = default;

QString LocalLibrary::defaultFileName()
{
	return QStringLiteral("local-library.json");
}

QString LocalLibrary::lockFilePath() const
{
	return _filePath + QStringLiteral(".lock");
}

bool LocalLibrary::load( QString * error )
{
	_error.clear();

	if (_filePath.isEmpty())
	{
		_records.clear();
		_loaded = false;
		_readOnly = true;
		_error = QStringLiteral("The local library file path is empty.");
		if (error)
			*error = _error;
		return false;
	}

	Snapshot snapshot;
	QString readError;
	if (!readSnapshot( snapshot, &readError ))
	{
		_records.clear();
		_loaded = false;
		_readOnly = true;
		_error = std::move( readError );
		if (error)
			*error = _error;
		return false;
	}

	_records = std::move( snapshot.records );
	_loaded = true;
	_readOnly = false;
	if (error)
		error->clear();
	return true;
}

bool LocalLibrary::reload( QString * error )
{
	return load( error );
}

void LocalLibrary::refreshMissingStates()
{
	for (Record & record : _records)
	{
		refreshFileState( record );
	}
}

bool LocalLibrary::readSnapshot( Snapshot & out, QString * error ) const
{
	out.records.clear();

	const QFileInfo fileInfo( _filePath );
	if (!fileInfo.exists())
	{
		// A missing store is a valid empty library; it will be created by the first successful write.
		return true;
	}

	if (!fileInfo.isFile())
	{
		if (error)
			*error = QStringLiteral("The local library path \"%1\" is not a regular file.").arg( _filePath );
		return false;
	}

	QFile file( _filePath );
	if (!file.open( QIODevice::ReadOnly ))
	{
		if (error)
			*error = QStringLiteral("Could not open the local library \"%1\" for reading (%2).")
				.arg( _filePath, file.errorString() );
		return false;
	}

	// Read one byte more than the limit, so a file that grew after the QFileInfo check is still rejected.
	QByteArray bytes = file.read( MaxStoreBytes + 1 );
	if (file.error() != QFile::NoError)
	{
		if (error)
			*error = QStringLiteral("Could not read the local library \"%1\" (%2).")
				.arg( _filePath, file.errorString() );
		return false;
	}
	if (bytes.size() > MaxStoreBytes)
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" is too large (maximum %2 bytes).")
				.arg( _filePath ).arg( MaxStoreBytes );
		return false;
	}
	if (bytes.isEmpty())
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" is empty and cannot be parsed.").arg( _filePath );
		return false;
	}

	QJsonParseError parseError;
	const QJsonDocument document = QJsonDocument::fromJson( bytes, &parseError );
	if (document.isNull())
	{
		if (error)
			*error = QStringLiteral("Could not parse the local library \"%1\" (%2 at offset %3).")
				.arg( _filePath, parseError.errorString() ).arg( parseError.offset );
		return false;
	}
	if (!document.isObject())
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" has an invalid root element (expected an object).")
				.arg( _filePath );
		return false;
	}

	const QJsonObject root = document.object();

	if (!root.contains( QStringLiteral("format") )
		|| !root.value( QStringLiteral("format") ).isString()
		|| root.value( QStringLiteral("format") ).toString() != QLatin1String( StoreFormat ))
	{
		if (error)
			*error = QStringLiteral("\"%1\" is not a DoomRunnerPlus local library.").arg( _filePath );
		return false;
	}

	if (!root.contains( QStringLiteral("formatVersion") )
		|| !root.value( QStringLiteral("formatVersion") ).isDouble())
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" has no valid formatVersion.").arg( _filePath );
		return false;
	}

	const QJsonValue versionValue = root.value( QStringLiteral("formatVersion") );
	const double versionNumber = versionValue.toDouble();
	if (!std::isfinite( versionNumber ) || versionNumber != std::floor( versionNumber )
		|| versionNumber < 1 || versionNumber > double( MaxJsonInteger ))
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" has an invalid formatVersion.").arg( _filePath );
		return false;
	}
	const int version = int( versionNumber );
	if (version != FormatVersion)
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" uses unsupported format version %2 "
				"(this build supports version %3).").arg( _filePath ).arg( version ).arg( FormatVersion );
		return false;
	}

	if (!root.contains( QStringLiteral("records") )
		|| !root.value( QStringLiteral("records") ).isArray())
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" has no records array.").arg( _filePath );
		return false;
	}

	const QJsonArray records = root.value( QStringLiteral("records") ).toArray();
	if (records.size() > MaxRecords)
	{
		if (error)
			*error = QStringLiteral("The local library \"%1\" has too many records (maximum %2).")
				.arg( _filePath ).arg( MaxRecords );
		return false;
	}

	for (int i = 0; i < records.size(); ++i)
	{
		Record record;
		QString recordError;
		if (!parseRecord( records.at( i ), i, record, &recordError ))
		{
			if (error)
				*error = QStringLiteral("Invalid local library \"%1\": %2").arg( _filePath, recordError );
			return false;
		}
		out.records.append( std::move( record ) );
	}

	// Paths are the identity of a local file, so two records must never share one.  Source identifiers are only
	// provenance: the same (source, sourceId) may legitimately appear at several distinct paths, for example when
	// a download exists both as an archive extract and as a separate copy.  Older stores that rejected such
	// duplicates are still readable here.
	QSet< QString > ids;
	QSet< QString > pathKeys;
	for (int i = 0; i < out.records.size(); ++i)
	{
		const Record & record = out.records[ i ];

		if (ids.contains( record.id ))
		{
			if (error)
				*error = QStringLiteral("Invalid local library \"%1\": duplicate record id \"%2\".")
					.arg( _filePath, record.id );
			return false;
		}
		ids.insert( record.id );

		const QString key = pathKey( record.path );
		if (key.isEmpty())
		{
			if (error)
				*error = QStringLiteral("Invalid local library \"%1\": record %2 has an empty path key.")
					.arg( _filePath ).arg( i );
			return false;
		}
		if (pathKeys.contains( key ))
		{
			if (error)
				*error = QStringLiteral("Invalid local library \"%1\": duplicate record path \"%2\".")
					.arg( _filePath, record.path );
			return false;
		}
		pathKeys.insert( key );
	}

	QStringList playedReceipts;
	QString receiptsError;
	if (!parsePlayedReceipts( root, playedReceipts, &receiptsError ))
	{
		if (error)
			*error = QStringLiteral("Invalid local library \"%1\": %2").arg( _filePath, receiptsError );
		return false;
	}
	out.playedReceipts = std::move( playedReceipts );

	return true;
}

bool LocalLibrary::writeSnapshot( const Snapshot & snapshot, QString * error ) const
{
	// Enforce the same limits that readSnapshot() applies.  Without these checks a legal mutation could write a
	// store that this build then refuses to load, making the library read-only and effectively bricking it.
	if (snapshot.records.size() > MaxRecords)
	{
		if (error)
			*error = QStringLiteral("Cannot save the local library \"%1\": it would contain too many records "
				"(maximum %2). The change was not written.").arg( _filePath ).arg( MaxRecords );
		return false;
	}

	QJsonObject root;
	root.insert( QStringLiteral("format"), QString::fromLatin1( StoreFormat ) );
	root.insert( QStringLiteral("formatVersion"), FormatVersion );
	root.insert( QStringLiteral("playedReceipts"), QJsonArray::fromStringList( snapshot.playedReceipts ) );

	QJsonArray records;
	for (const Record & record : snapshot.records)
	{
		records.append( serializeRecord( record ) );
	}
	root.insert( QStringLiteral("records"), records );

	QByteArray bytes = QJsonDocument( root ).toJson( QJsonDocument::Indented );
	bytes.append( '\n' );

	if (bytes.size() > MaxStoreBytes)
	{
		if (error)
			*error = QStringLiteral("Cannot save the local library \"%1\": it would be too large "
				"(maximum %2 bytes, the change would write %3 bytes). The change was not written.")
				.arg( _filePath ).arg( MaxStoreBytes ).arg( static_cast< qint64 >( bytes.size() ) );
		return false;
	}

	const QFileInfo fileInfo( _filePath );
	QDir parentDir = fileInfo.dir();
	if (!parentDir.exists() && !parentDir.mkpath( QStringLiteral(".") ))
	{
		if (error)
			*error = QStringLiteral("Could not create the local library directory \"%1\".")
				.arg( parentDir.path() );
		return false;
	}

	QSaveFile file( _filePath );
	file.setDirectWriteFallback( false );  // never fall back to writing the target file directly
	if (!file.open( QIODevice::WriteOnly ))
	{
		if (error)
			*error = QStringLiteral("Could not open the local library \"%1\" for writing (%2).")
				.arg( _filePath, file.errorString() );
		return false;
	}

	const qint64 written = file.write( bytes );
	if (written != bytes.size())
	{
		if (error)
			*error = QStringLiteral("Could not write the local library \"%1\" (%2).")
				.arg( _filePath, file.errorString() );
		file.cancelWriting();
		return false;
	}

	if (!file.commit())
	{
		if (error)
			*error = QStringLiteral("Could not commit the local library \"%1\" (%2).")
				.arg( _filePath, file.errorString() );
		return false;
	}

	return true;
}

bool LocalLibrary::lockAndLoad( QLockFile & lock, Snapshot & latest, QString * error )
{
	if (!_loaded)
	{
		if (error)
			*error = QStringLiteral("The local library has not been loaded successfully.");
		return false;
	}
	if (_readOnly)
	{
		if (error)
			*error = _error.isEmpty()
				? QStringLiteral("The local library is read-only.")
				: _error;
		return false;
	}

	// QLockFile cannot create its lock file if the directory does not exist yet.
	const QFileInfo fileInfo( _filePath );
	QDir parentDir = fileInfo.dir();
	if (!parentDir.exists() && !parentDir.mkpath( QStringLiteral(".") ))
	{
		if (error)
			*error = QStringLiteral("Could not create the local library directory \"%1\".")
				.arg( parentDir.path() );
		return false;
	}

	if (!lock.tryLock( 0 ))
	{
		if (error)
		{
			switch (lock.error())
			{
				case QLockFile::PermissionError:
					*error = QStringLiteral("Could not create the local library lock file \"%1\" (permission denied).")
						.arg( lockFilePath() );
					break;
				case QLockFile::LockFailedError:
					*error = QStringLiteral("The local library is locked by another DoomRunnerPlus instance. "
						"Try again after saving finishes.");
					break;
				default:
					*error = QStringLiteral("Could not lock the local library \"%1\".").arg( _filePath );
					break;
			}
		}
		return false;
	}

	QString readError;
	if (!readSnapshot( latest, &readError ))
	{
		// The bytes on disk are not a supported store.  Refuse all future writes until reload() succeeds.
		_error = readError;
		_readOnly = true;
		if (error)
			*error = _error;
		return false;
	}

	return true;
}


//======================================================================================================================
// queries

QList< LocalLibrary::Record > LocalLibrary::records() const
{
	QList< Record > result = _records;
	for (Record & record : result)
	{
		refreshFileState( record );
	}
	return result;
}

std::optional< LocalLibrary::Record > LocalLibrary::recordById( const QString & id ) const
{
	const int index = findById( _records, id );
	if (index < 0)
		return std::nullopt;

	Record record = _records[ index ];
	refreshFileState( record );
	return record;
}

std::optional< LocalLibrary::Record > LocalLibrary::recordByPath( const QString & path ) const
{
	const QString key = pathKey( path );
	if (key.isEmpty())
		return std::nullopt;

	const int index = findByPathKey( _records, key );
	if (index < 0)
		return std::nullopt;

	Record record = _records[ index ];
	refreshFileState( record );
	return record;
}


//======================================================================================================================
// importing

QString LocalLibrary::importDownload( const ImportInfo & info, QString * error )
{
	return importInfo( info, error );
}

QString LocalLibrary::importLocalPath( const QString & path, QString * error )
{
	ImportInfo info;
	info.path = path;
	return importInfo( info, error );
}

bool LocalLibrary::importLocalPaths(
	const QList< LocalImport > & items, const QString & source, const QStringList & collections,
	QString * error
){
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	if (!validText( source, MaxSourceLength, QStringLiteral("source"), error ))
		return false;
	if (!validCollections( collections, QStringLiteral("collections"), error ))
		return false;

	// Canonicalize and validate the whole batch before taking the lock, so a bad item cannot persist anything.
	struct Prepared
	{
		QString path;
		QString canonical;
		QString title;
	};
	QList< Prepared > prepared;
	prepared.reserve( items.size() );
	for (const LocalImport & item : items)
	{
		if (!validText( item.title, MaxTitleLength, QStringLiteral("title"), error ))
			return false;

		const QString canonical = canonicalPath( item.path );
		if (canonical.isEmpty())
			return fail( QStringLiteral("Cannot import a file with an empty path.") );
		if (canonical.size() > MaxPathLength)
		{
			return fail( QStringLiteral("Cannot import a path longer than %1 characters.").arg( MaxPathLength ) );
		}
		prepared.append( Prepared{ item.path, canonical, item.title } );
	}

	if (prepared.isEmpty())
	{
		if (error)
			error->clear();
		return true;
	}

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return false;

	// Index the stored records by their canonical path once.  Repeated imports (and duplicates inside the batch)
	// then only need to hash the incoming paths instead of canonicalizing every record for every file.
	QHash< QString, int > pathIndex;
	pathIndex.reserve( latest.records.size() + prepared.size() );
	for (int i = 0; i < latest.records.size(); ++i)
		pathIndex.insert( storedPathKey( latest.records[ i ].path ), i );

	QSet< QString > usedIds;
	usedIds.reserve( latest.records.size() + prepared.size() );
	for (const Record & record : latest.records)
		usedIds.insert( record.id );

	for (const Prepared & item : prepared)
	{
		const QString key = storedPathKey( item.canonical );
		const int existingIndex = pathIndex.value( key, -1 );

		ImportInfo info;
		info.path = item.path;
		info.title = item.title;
		info.source = source;
		info.collections = collections;

		if (existingIndex < 0)
		{
			Record record;
			do
			{
				record.id = QUuid::createUuid().toString( QUuid::WithoutBraces ).toLower();
			}
			while (usedIds.contains( record.id ));
			usedIds.insert( record.id );

			record.path = item.canonical;
			record.importedAt = nowIso();
			applySourceInfo( record, info );
			record.updatedAt = record.importedAt;
			refreshFileState( record );
			latest.records.append( std::move( record ) );
			pathIndex.insert( key, latest.records.size() - 1 );
		}
		else
		{
			Record & record = latest.records[ existingIndex ];
			applySourceInfo( record, info );
			record.updatedAt = nowIso();
			refreshFileState( record );
		}
	}

	// One atomic commit for the whole batch.  On failure latest is discarded, so nothing is partially persisted.
	if (!writeSnapshot( latest, error ))
		return false;

	_records = std::move( latest.records );
	return true;
}

QString LocalLibrary::importInfo( const ImportInfo & info, QString * error )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return QString();
	};

	const QString canonical = canonicalPath( info.path );
	if (canonical.isEmpty())
		return fail( QStringLiteral("Cannot import a file with an empty path.") );
	if (canonical.size() > MaxPathLength)
		return fail( QStringLiteral("Cannot import a path longer than %1 characters.").arg( MaxPathLength ) );

	QString infoError;
	if (!validateImportInfo( info, &infoError ))
		return fail( infoError );

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return QString();

	// Only the canonical path identifies a local file.  A matching (source, sourceId) at another path is
	// provenance, not proof that the file moved: the other path may be a distinct live copy.  A real move is
	// recovered explicitly with relink(), so a missing record keeps its identity until the user does that.
	const QString key = pathKey( canonical );
	const int existingIndex = findByPathKey( latest.records, key );
	int resultIndex = existingIndex;

	if (existingIndex < 0)
	{
		Record record;
		record.id = newRecordId( latest.records );
		record.path = canonical;
		record.importedAt = nowIso();
		applySourceInfo( record, info );
		record.updatedAt = record.importedAt;
		refreshFileState( record );
		latest.records.append( record );
		resultIndex = latest.records.size() - 1;
	}
	else
	{
		Record & record = latest.records[ existingIndex ];
		applySourceInfo( record, info );
		record.updatedAt = nowIso();
		refreshFileState( record );
	}

	if (!writeSnapshot( latest, error ))
		return QString();

	_records = std::move( latest.records );
	return _records[ resultIndex ].id;
}


//======================================================================================================================
// editing

bool LocalLibrary::updateMetadata( const QString & id, const MetadataPatch & patch, QString * error )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	QString fieldError;
	if ((patch.title && !validText( *patch.title, MaxTitleLength, QStringLiteral("title"), &fieldError ))
		|| (patch.author && !validText( *patch.author, MaxTitleLength, QStringLiteral("author"), &fieldError ))
		|| (patch.description && !validText( *patch.description, MaxDescriptionLength, QStringLiteral("description"), &fieldError ))
		|| (patch.date && !validText( *patch.date, MaxDateLength, QStringLiteral("date"), &fieldError ))
		|| (patch.artwork && !validText( *patch.artwork, MaxArtworkLength, QStringLiteral("artwork"), &fieldError )))
	{
		return fail( fieldError );
	}
	if (patch.collections && !validCollections( *patch.collections, QStringLiteral("collections"), &fieldError ))
		return fail( fieldError );

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return false;

	const int index = findById( latest.records, id );
	if (index < 0)
		return fail( QStringLiteral("The local library record \"%1\" no longer exists.").arg( id ) );

	Record & record = latest.records[ index ];

	auto applyField = [ &record ](
		const std::optional< QString > & incoming, QString & effectiveField, const QString & fieldName
	){
		if (!incoming)
			return;
		effectiveField = *incoming;
		if (!record.hasPersonalField( fieldName ))
			record.personalFields.append( fieldName );
	};

	applyField( patch.title, record.title, QStringLiteral("title") );
	applyField( patch.author, record.author, QStringLiteral("author") );
	applyField( patch.description, record.description, QStringLiteral("description") );
	applyField( patch.date, record.date, QStringLiteral("date") );
	applyField( patch.artwork, record.artwork, QStringLiteral("artwork") );

	if (patch.collections)
	{
		record.collections = *patch.collections;
		if (!record.hasPersonalField( QStringLiteral("collections") ))
			record.personalFields.append( QStringLiteral("collections") );
	}

	record.updatedAt = nowIso();

	if (!writeSnapshot( latest, error ))
		return false;

	_records = std::move( latest.records );
	return true;
}

bool LocalLibrary::applyScannedMetadata(
	const QString & id, const QString & expectedPath, const MetadataPatch & patch, QString * error
){
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	// Only the inferred text fields are considered; artwork and collections are deliberately ignored here.
	QString fieldError;
	if ((patch.title && !validText( *patch.title, MaxTitleLength, QStringLiteral("title"), &fieldError ))
		|| (patch.author && !validText( *patch.author, MaxTitleLength, QStringLiteral("author"), &fieldError ))
		|| (patch.description && !validText( *patch.description, MaxDescriptionLength, QStringLiteral("description"), &fieldError ))
		|| (patch.date && !validText( *patch.date, MaxDateLength, QStringLiteral("date"), &fieldError )))
	{
		return fail( fieldError );
	}

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return false;

	const int index = findById( latest.records, id );
	if (index < 0)
		return fail( QStringLiteral("The local library record \"%1\" no longer exists.").arg( id ) );

	Record & record = latest.records[ index ];

	// A scan result is only valid for the path that was scanned.  If the record was relinked or moved in the
	// meantime, the inferred metadata may belong to a different file, so refuse instead of guessing.
	if (expectedPath.isEmpty() || pathKey( record.path ) != pathKey( expectedPath ))
	{
		return fail( QStringLiteral("The local library record \"%1\" no longer matches the scanned path \"%2\" "
			"(the record may have been relinked or moved).").arg( id, expectedPath ));
	}

	bool changed = false;

	// Inferred values become source metadata; the effective field follows only while it is not personal.
	auto applyField = [ &record, &changed ](
		const std::optional< QString > & incoming, QString & sourceField, QString & effectiveField,
		const QString & fieldName
	){
		if (!incoming || incoming->isEmpty())
			return;

		if (sourceField != *incoming)
		{
			sourceField = *incoming;
			changed = true;
		}
		if (!record.hasPersonalField( fieldName ) && effectiveField != *incoming)
		{
			effectiveField = *incoming;
			changed = true;
		}
	};

	applyField( patch.title, record.sourceTitle, record.title, QStringLiteral("title") );
	applyField( patch.author, record.sourceAuthor, record.author, QStringLiteral("author") );
	applyField( patch.description, record.sourceDescription, record.description, QStringLiteral("description") );
	applyField( patch.date, record.sourceDate, record.date, QStringLiteral("date") );

	if (!changed)
	{
		// Nothing to write; still take the freshly read snapshot so the in-memory state stays current.
		_records = std::move( latest.records );
		return true;
	}

	record.updatedAt = nowIso();

	if (!writeSnapshot( latest, error ))
		return false;

	_records = std::move( latest.records );
	return true;
}

bool LocalLibrary::recordPlayed( const QString & id, qint64 elapsedSeconds, QString * error )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	if (elapsedSeconds < 0)
		return fail( QStringLiteral("Elapsed play time cannot be negative.") );
	if (elapsedSeconds > MaxJsonInteger)
		return fail( QStringLiteral("Elapsed play time is too large.") );

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return false;

	const int index = findById( latest.records, id );
	if (index < 0)
		return fail( QStringLiteral("The local library record \"%1\" no longer exists.").arg( id ) );

	Record & record = latest.records[ index ];
	if (record.elapsedSeconds > MaxJsonInteger - elapsedSeconds)
		return fail( QStringLiteral("The total play time of record \"%1\" would overflow.").arg( id ) );

	record.elapsedSeconds += elapsedSeconds;
	record.lastPlayed = nowIso();
	record.updatedAt = record.lastPlayed;

	if (!writeSnapshot( latest, error ))
		return false;

	_records = std::move( latest.records );
	return true;
}

bool LocalLibrary::recordPlayedOnce(
	const QString & sessionId, const QString & recordId, qint64 elapsedSeconds,
	const QDateTime & finishedAt, QString * error
){
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	if (!isValidRecordId( sessionId ))
		return fail( QStringLiteral("The play session receipt \"%1\" is not a valid UUID.").arg( sessionId ) );
	if (!finishedAt.isValid())
		return fail( QStringLiteral("The play session finish time is not a valid date/time.") );
	if (elapsedSeconds < 0)
		return fail( QStringLiteral("Elapsed play time cannot be negative.") );
	if (elapsedSeconds > MaxJsonInteger)
		return fail( QStringLiteral("Elapsed play time is too large.") );

	const QString receiptId = normalizeRecordId( sessionId );
	const QDateTime finishedUtc = finishedAt.toUTC();

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return false;

	// A receipt written by an earlier run or by a concurrent instance makes this a no-op.  We still take the
	// freshly read records so the in-memory state reflects the writer that got there first.
	if (latest.playedReceipts.contains( receiptId ))
	{
		_records = std::move( latest.records );
		return true;
	}

	const int index = findById( latest.records, recordId );
	if (index < 0)
		return fail( QStringLiteral("The local library record \"%1\" no longer exists.").arg( recordId ) );

	if (latest.playedReceipts.size() >= MaxPlayedReceipts)
	{
		return fail( QStringLiteral("Cannot record the play session: the local library already stores the maximum "
			"of %1 play receipts. No receipts were discarded.").arg( MaxPlayedReceipts ) );
	}

	Record & record = latest.records[ index ];
	if (record.elapsedSeconds > MaxJsonInteger - elapsedSeconds)
		return fail( QStringLiteral("The total play time of record \"%1\" would overflow.").arg( recordId ) );

	record.elapsedSeconds += elapsedSeconds;

	// A delayed receipt for an older session still adds its play time, but lastPlayed must never move backwards.
	const QDateTime previousPlayed = QDateTime::fromString( record.lastPlayed, Qt::ISODate );
	if (!previousPlayed.isValid() || finishedUtc > previousPlayed)
		record.lastPlayed = finishedUtc.toString( Qt::ISODate );
	record.updatedAt = nowIso();

	latest.playedReceipts.append( receiptId );

	if (!writeSnapshot( latest, error ))
		return false;

	_records = std::move( latest.records );
	return true;
}


//======================================================================================================================
// relocation

bool LocalLibrary::relink( const QString & id, const QString & newPath, QString * error )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	const QString canonical = canonicalPath( newPath );
	if (canonical.isEmpty())
		return fail( QStringLiteral("Cannot relink to an empty path.") );
	if (canonical.size() > MaxPathLength)
		return fail( QStringLiteral("Cannot relink to a path longer than %1 characters.").arg( MaxPathLength ) );

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return false;

	const int index = findById( latest.records, id );
	if (index < 0)
		return fail( QStringLiteral("The local library record \"%1\" no longer exists.").arg( id ) );

	const QString key = pathKey( canonical );
	const int otherIndex = findByPathKey( latest.records, key );
	if (otherIndex >= 0 && otherIndex != index)
	{
		return fail( QStringLiteral("Cannot relink record \"%1\" to \"%2\": the path already belongs to record \"%3\".")
			.arg( id, canonical, latest.records[ otherIndex ].id ));
	}

	Record & record = latest.records[ index ];
	if (record.path == canonical)
	{
		refreshFileState( record );
		_records = std::move( latest.records );
		return true;
	}

	record.path = canonical;
	refreshFileState( record );
	record.updatedAt = nowIso();

	if (!writeSnapshot( latest, error ))
		return false;

	_records = std::move( latest.records );
	return true;
}

bool LocalLibrary::moveFile( const QString & id, const QString & newPath, QString * error )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	const QString canonical = canonicalPath( newPath );
	if (canonical.isEmpty())
		return fail( QStringLiteral("Cannot move to an empty path.") );
	if (canonical.size() > MaxPathLength)
		return fail( QStringLiteral("Cannot move to a path longer than %1 characters.").arg( MaxPathLength ) );

	QLockFile lock( lockFilePath() );
	Snapshot latest;
	if (!lockAndLoad( lock, latest, error ))
		return false;

	const int index = findById( latest.records, id );
	if (index < 0)
		return fail( QStringLiteral("The local library record \"%1\" no longer exists.").arg( id ) );

	const QString key = pathKey( canonical );
	const int otherIndex = findByPathKey( latest.records, key );
	if (otherIndex >= 0 && otherIndex != index)
	{
		return fail( QStringLiteral("Cannot move record \"%1\" to \"%2\": the path already belongs to record \"%3\".")
			.arg( id, canonical, latest.records[ otherIndex ].id ));
	}

	Record & record = latest.records[ index ];

	if (pathKey( record.path ) == key)
	{
		// Already at the requested destination (possibly spelled differently).
		refreshFileState( record );
		_records = std::move( latest.records );
		return true;
	}

	const QFileInfo destination( canonical );
	if (destination.exists())
		return fail( QStringLiteral("Cannot move record \"%1\" to \"%2\": the destination already exists.")
			.arg( id, canonical ) );

	const QFileInfo source( record.path );
	if (!source.isFile())
		return fail( QStringLiteral("Cannot move record \"%1\": the source file \"%2\" is missing. Use relink() instead.")
			.arg( id, record.path ) );

	const QString oldPath = record.path;
	QFile sourceFile( oldPath );
	if (!sourceFile.rename( canonical ))
	{
		return fail( QStringLiteral("Could not move \"%1\" to \"%2\" (%3).")
			.arg( oldPath, canonical, sourceFile.errorString() ));
	}

	record.path = canonical;
	refreshFileState( record );
	record.updatedAt = nowIso();

	QString writeError;
	if (!writeSnapshot( latest, &writeError ))
	{
		QFile movedFile( canonical );
		if (movedFile.rename( oldPath ))
		{
			if (error)
				*error = writeError + QStringLiteral(" The file move was rolled back.");
		}
		else
		{
			if (error)
				*error = writeError + QStringLiteral(" The file was moved to \"%1\" but rolling it back failed (%2).")
					.arg( canonical, movedFile.errorString() );
		}
		return false;
	}

	_records = std::move( latest.records );
	return true;
}


//======================================================================================================================
// helpers

QString LocalLibrary::canonicalPath( const QString & path )
{
	if (path.isEmpty())
		return QString();

	const QFileInfo fileInfo( path );
	const QString canonical = fileInfo.canonicalFilePath();
	if (!canonical.isEmpty())
		return QDir::cleanPath( canonical );

	// canonicalFilePath() is empty for a path that does not exist yet, but we still want an absolute cleaned path.
	// Resolve the parent directory too, so two instances using different symlinked spellings of the same future
	// store path still agree on the lock file name.
	const QString fileName = fileInfo.fileName();
	const QString canonicalParent = QFileInfo( fileInfo.absolutePath() ).canonicalFilePath();
	if (!canonicalParent.isEmpty() && !fileName.isEmpty())
		return QDir::cleanPath( QDir( canonicalParent ).filePath( fileName ) );

	return QDir::cleanPath( fileInfo.absoluteFilePath() );
}

QString LocalLibrary::pathKey( const QString & path )
{
	QString key = canonicalPath( path );
 #if defined( Q_OS_WIN )
	key = key.toLower();
 #endif
	return key;
}

bool LocalLibrary::isValidRecordId( const QString & id )
{
	if (id.isEmpty())
		return false;

	const QUuid uuid = QUuid::fromString( id );
	return !uuid.isNull();
}

int LocalLibrary::findById( const QList< Record > & records, const QString & id )
{
	for (int i = 0; i < records.size(); ++i)
	{
		if (records[ i ].id == id)
			return i;
	}
	return -1;
}

int LocalLibrary::findByPathKey( const QList< Record > & records, const QString & key )
{
	for (int i = 0; i < records.size(); ++i)
	{
		if (pathKey( records[ i ].path ) == key)
			return i;
	}
	return -1;
}

void LocalLibrary::refreshFileState( Record & record )
{
	const QFileInfo fileInfo( record.path );
	if (fileInfo.isFile())
	{
		record.missing = false;
		record.fileSize = fileInfo.size();
	}
	else
	{
		record.missing = true;
		record.fileSize = -1;
	}
}

QString LocalLibrary::newRecordId( const QList< Record > & records )
{
	for (;;)
	{
		const QString id = QUuid::createUuid().toString( QUuid::WithoutBraces ).toLower();
		if (findById( records, id ) < 0)
			return id;
	}
}
