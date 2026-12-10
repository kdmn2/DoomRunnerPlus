//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      (cacowards catalog feature)
// Description: pinned, checksum-verified reference data for Cacowards archives
//======================================================================================================================

#ifndef CACOWARDS_CATALOG_INCLUDED
#define CACOWARDS_CATALOG_INCLUDED

// This module is intentionally header-only: integrating it does not require a
// change to DoomRunner.pro.  It only needs QtCore and the resource file
// ":/cacowards-catalog.json" registered in Resources/Resources.qrc.

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>


namespace CacowardsCatalog {


/// Path of the pinned catalog inside the Qt resource system.
inline constexpr char CatalogResourcePath [] = ":/cacowards-catalog.json";

/// Refuse to parse an unexpectedly large resource.  The checked-in catalog is
/// about 180 KiB; anything near this limit is a corrupted or hostile file.
inline constexpr qint64 MaxCatalogBytes = 8 * 1024 * 1024;

inline constexpr int MaxArchivePathLength = 1024;

/// Upper bound that can be represented exactly by JSON's double-based numbers.
inline constexpr qint64 MaxJsonInteger = qint64( 1 ) << 53;


/// Returns true if `path` is a safe archive path relative to the /idgames root.
/**
  * Rules:
  *  - non-empty, at most MaxArchivePathLength characters,
  *  - printable ASCII only (no locale-dependent or control characters),
  *  - forward slashes only, no empty, "." or ".." path segment,
  *  - not absolute (a leading slash must be removed by the caller),
  *  - ends in ".zip" (case-insensitive; catalog data uses lowercase).
  *
  * This is a validation function, not a normalizer: it deliberately does not
  * trim a leading slash, because silently accepting both forms would hide
  * caller bugs and could make a path mean different things at different layers.
  */
inline bool validArchivePath( const QString & path )
{
	if (path.isEmpty() || path.size() > MaxArchivePathLength)
		return false;
	if (path.startsWith( QLatin1Char('/') ))
		return false;
	if (!path.endsWith( QLatin1String(".zip"), Qt::CaseInsensitive ))
		return false;

	for (const QChar ch : path)
	{
		const ushort code = ch.unicode();
		if (code < 0x20 || code > 0x7E)
			return false;
		if (code == '<' || code == '>' || code == ':'
			|| code == '"' || code == '|' || code == '?'
			|| code == '*' || code == '\\')
			return false;
	}

	const QStringList parts = path.split( QLatin1Char('/'), Qt::KeepEmptyParts );
	for (const QString & part : parts)
	{
		if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
			return false;
	}

	return true;
}

/// Placeholder category for entries whose award section is unknown.
inline constexpr char UncategorizedCategory [] = "Uncategorized";

/// Returns true for the placeholder used when an entry's award section is unknown.
/** Both the explicit placeholder label and an empty category are treated as
  * unknown, so no fabricated award category is ever used in a destination path. */
inline bool isUncategorizedCategory( const QString & category )
{
	return category.isEmpty() || category == QLatin1String( UncategorizedCategory );
}

/// Autosort destination subdirectory for a downloaded archive.
/** Returns an empty string when autosort is off (archives stay directly in the
  * target directory).  Known categories use "Cacowards/<year>/<category>".
  * Unknown categories are stored directly under "Cacowards/<year>/" rather than
  * in a "Uncategorized" folder.  `category` must already be sanitized for use as
  * a single path component (empty means unknown). */
inline QString autosortArchiveSubDir( int year, const QString & category, bool autosort )
{
	if (!autosort)
		return QString();
	if (isUncategorizedCategory( category ))
		return QStringLiteral( "Cacowards/%1" ).arg( year );
	return QStringLiteral( "Cacowards/%1/%2" ).arg( year ).arg( category );
}

/// Pre-adjustment autosort location for an unknown-category archive.
/** Older versions saved unknown-category archives under
  * "Cacowards/<year>/Uncategorized/".  This path is used only to recognize an
  * archive that is already present; new downloads are never placed or extracted
  * there.  Returns an empty string for known categories. */
inline QString legacyUncategorizedSubDir( int year, const QString & category )
{
	if (!isUncategorizedCategory( category ))
		return QString();
	return QStringLiteral( "Cacowards/%1/%2" ).arg( year ).arg( QLatin1String( UncategorizedCategory ) );
}


/// One verified archive in the /idgames tree.
struct Reference
{
	int id = 0;               ///< Numeric /idgames archive ID.
	QString archivePath;      ///< Case-sensitive path relative to the /idgames mirror root.
	qint64 size = 0;          ///< Exact archive length in bytes.
	QByteArray sha256;        ///< Raw 32-byte SHA-256 digest (not hex).
	quint32 crc32 = 0;        ///< Recorded CRC-32 of the entire archive.
	bool hasCrc32 = false;    ///< False when the catalog did not record a CRC.

	bool isValid() const
	{
		return id > 0 && size > 0 && sha256.size() == 32 && validArchivePath( archivePath );
	}

	bool operator==( const Reference & other ) const
	{
		return id == other.id
			&& archivePath == other.archivePath
			&& size == other.size
			&& sha256 == other.sha256
			&& hasCrc32 == other.hasCrc32
			&& (!hasCrc32 || crc32 == other.crc32);
	}

	bool operator!=( const Reference & other ) const { return !operator==( other ); }
};


/// One title inside a Cacowards collection.
struct CollectionEntry
{
	QString title;
	QString author;
	Reference reference;
};


/// One yearly Cacowards collection.
struct Collection
{
	QString id;          ///< Stable source ID, e.g. "cacowards-2004".
	QString name;        ///< Display name, e.g. "Cacowards 2004".
	int year = 0;
	QList< CollectionEntry > entries;
};


/// Fully parsed catalog.  `references` is the id-indexed verification table.
struct Catalog
{
	QHash< int, Reference > references;
	QList< Collection > collections;
	QString sourceRevision;

	bool isValid() const { return !references.isEmpty(); }

	const Reference * find( int id ) const
	{
		const auto it = references.constFind( id );
		return it != references.constEnd() ? &it.value() : nullptr;
	}
};


namespace detail {


inline bool fail( QString * error, const QString & message )
{
	if (error)
		*error = message;
	return false;
}

/// Reads a JSON number only if it is an exact integer in [minimum, maximum].
inline bool readJsonInteger( const QJsonValue & value, qint64 minimum, qint64 maximum, qint64 & out )
{
	if (!value.isDouble())
		return false;
	const double number = value.toDouble();
	if (!std::isfinite( number ) || number < double( minimum ) || number > double( maximum ))
		return false;
	if (number != std::floor( number ))
		return false;
	out = qint64( number );
	return true;
}

inline bool isHexDigit( char ch )
{
	return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

} // namespace detail


/// Converts a raw digest to the canonical lowercase hex representation.
inline QString sha256Hex( const QByteArray & digest )
{
	return QString::fromLatin1( digest.toHex() );
}

/// Parses exactly 64 hex characters into a raw 32-byte digest.
inline bool parseSha256Hex( const QString & hex, QByteArray & out )
{
	if (hex.size() != 64)
		return false;
	for (const QChar ch : hex)
	{
		if (ch.unicode() > 0x7F || !detail::isHexDigit( char( ch.unicode() ) ))
			return false;
	}
	const QByteArray digest = QByteArray::fromHex( hex.toLatin1() );
	if (digest.size() != 32)
		return false;
	out = digest;
	return true;
}


/// Parses catalog JSON.  On success `out` is fully replaced.
/**
  * The parser is deliberately strict about structural errors and conflicting
  * duplicate IDs.  A duplicate reference is accepted only when every field is
  * identical, because that is how an archive shared by two collections is
  * represented after reading the source collections.  Conflicting duplicates
  * are rejected instead of silently choosing one.
  */
inline bool parseCatalog( const QByteArray & json, Catalog & out, QString * error = nullptr )
{
	if (json.isEmpty())
		return detail::fail( error, QStringLiteral("catalog is empty") );
	if (json.size() > MaxCatalogBytes)
		return detail::fail( error, QStringLiteral("catalog is larger than %1 bytes").arg( MaxCatalogBytes ) );

	QJsonParseError parseError;
	const QJsonDocument document = QJsonDocument::fromJson( json, &parseError );
	if (parseError.error != QJsonParseError::NoError)
		return detail::fail( error, QStringLiteral("invalid catalog JSON at offset %1: %2")
			.arg( parseError.offset ).arg( parseError.errorString() ) );
	if (!document.isObject())
		return detail::fail( error, QStringLiteral("catalog root must be a JSON object") );

	const QJsonObject root = document.object();

	qint64 formatVersion = 0;
	if (!detail::readJsonInteger( root.value( QStringLiteral("formatVersion") ), 0, 1000000, formatVersion ))
		return detail::fail( error, QStringLiteral("catalog formatVersion is missing or not an integer") );
	if (formatVersion != 1)
		return detail::fail( error, QStringLiteral("unsupported catalog formatVersion %1").arg( formatVersion ) );

	const QJsonValue referencesValue = root.value( QStringLiteral("references") );
	if (!referencesValue.isArray())
		return detail::fail( error, QStringLiteral("catalog references must be an array") );

	const QJsonArray referencesArray = referencesValue.toArray();
	if (referencesArray.isEmpty())
		return detail::fail( error, QStringLiteral("catalog contains no references") );

	QHash< int, Reference > references;
	references.reserve( referencesArray.size() );

	for (int i = 0; i < referencesArray.size(); ++i)
	{
		const QJsonValue value = referencesArray.at( i );
		const QString where = QStringLiteral("references[%1]").arg( i );
		if (!value.isObject())
			return detail::fail( error, where + QStringLiteral(" must be an object") );
		const QJsonObject object = value.toObject();

		qint64 id = 0;
		if (!detail::readJsonInteger( object.value( QStringLiteral("id") ), 1, std::numeric_limits< int >::max(), id ))
			return detail::fail( error, where + QStringLiteral(".id is missing or invalid") );

		Reference reference;
		reference.id = int( id );

		const QJsonValue archivePathValue = object.value( QStringLiteral("archivePath") );
		if (!archivePathValue.isString())
			return detail::fail( error, where + QStringLiteral(".archivePath must be a string") );
		reference.archivePath = archivePathValue.toString();
		if (!validArchivePath( reference.archivePath ))
			return detail::fail( error, where + QStringLiteral(".archivePath is not a safe relative .zip path") );

		qint64 size = 0;
		if (!detail::readJsonInteger( object.value( QStringLiteral("size") ), 1, MaxJsonInteger, size ))
			return detail::fail( error, where + QStringLiteral(".size is missing, non-positive or too large") );
		reference.size = size;

		const QJsonValue shaValue = object.value( QStringLiteral("sha256") );
		if (!shaValue.isString() || !parseSha256Hex( shaValue.toString(), reference.sha256 ))
			return detail::fail( error, where + QStringLiteral(".sha256 must be exactly 64 hex characters") );

		if (object.contains( QStringLiteral("crc32") ))
		{
			qint64 crc = 0;
			if (!detail::readJsonInteger( object.value( QStringLiteral("crc32") ), 0, 0xFFFFFFFF, crc ))
				return detail::fail( error, where + QStringLiteral(".crc32 must be an unsigned 32-bit integer") );
			reference.crc32 = quint32( crc );
			reference.hasCrc32 = true;
		}

		if (!reference.isValid())
			return detail::fail( error, where + QStringLiteral(" is not a valid reference") );

		const auto existing = references.constFind( reference.id );
		if (existing != references.constEnd())
		{
			if (existing.value() != reference)
				return detail::fail( error, QStringLiteral("conflicting duplicate reference for archive ID %1").arg( reference.id ) );
			// An identical duplicate (an archive shared by two collections) is harmless.
			continue;
		}
		references.insert( reference.id, reference );
	}

	QList< Collection > collections;
	const QJsonValue collectionsValue = root.value( QStringLiteral("collections") );
	if (!collectionsValue.isUndefined() && !collectionsValue.isNull())
	{
		if (!collectionsValue.isArray())
			return detail::fail( error, QStringLiteral("catalog collections must be an array") );

		const QJsonArray collectionsArray = collectionsValue.toArray();
		QHash< QString, bool > seenCollectionIds;
		for (int i = 0; i < collectionsArray.size(); ++i)
		{
			const QJsonValue value = collectionsArray.at( i );
			const QString where = QStringLiteral("collections[%1]").arg( i );
			if (!value.isObject())
				return detail::fail( error, where + QStringLiteral(" must be an object") );
			const QJsonObject object = value.toObject();

			Collection collection;
			const QJsonValue idValue = object.value( QStringLiteral("id") );
			if (!idValue.isString() || idValue.toString().isEmpty())
				return detail::fail( error, where + QStringLiteral(".id must be a non-empty string") );
			collection.id = idValue.toString();
			if (seenCollectionIds.contains( collection.id ))
				return detail::fail( error, QStringLiteral("duplicate collection ID %1").arg( collection.id ) );
			seenCollectionIds.insert( collection.id, true );

			const QJsonValue nameValue = object.value( QStringLiteral("name") );
			if (!nameValue.isString() || nameValue.toString().isEmpty())
				return detail::fail( error, where + QStringLiteral(".name must be a non-empty string") );
			collection.name = nameValue.toString();

			qint64 year = 0;
			if (!detail::readJsonInteger( object.value( QStringLiteral("year") ), 0, 9999, year ))
				return detail::fail( error, where + QStringLiteral(".year is missing or invalid") );
			collection.year = int( year );

			const QJsonValue entriesValue = object.value( QStringLiteral("entries") );
			if (!entriesValue.isArray())
				return detail::fail( error, where + QStringLiteral(".entries must be an array") );
			const QJsonArray entriesArray = entriesValue.toArray();

			QHash< int, bool > seenIds;
			for (int j = 0; j < entriesArray.size(); ++j)
			{
				const QString entryWhere = QStringLiteral("collections[%1].entries[%2]").arg( i ).arg( j );
				const QJsonValue entryValue = entriesArray.at( j );
				if (!entryValue.isObject())
					return detail::fail( error, entryWhere + QStringLiteral(" must be an object") );
				const QJsonObject entryObject = entryValue.toObject();

				CollectionEntry entry;
				const QJsonValue titleValue = entryObject.value( QStringLiteral("title") );
				if (!titleValue.isString() || titleValue.toString().isEmpty())
					return detail::fail( error, entryWhere + QStringLiteral(".title must be a non-empty string") );
				entry.title = titleValue.toString();

				const QJsonValue authorValue = entryObject.value( QStringLiteral("author") );
				if (!authorValue.isString())
					return detail::fail( error, entryWhere + QStringLiteral(".author must be a string") );
				entry.author = authorValue.toString();

				qint64 entryId = 0;
				if (!detail::readJsonInteger( entryObject.value( QStringLiteral("id") ), 1, std::numeric_limits< int >::max(), entryId ))
					return detail::fail( error, entryWhere + QStringLiteral(".id is missing or invalid") );
				const int archiveId = int( entryId );
				if (seenIds.contains( archiveId ))
					return detail::fail( error, entryWhere + QStringLiteral(" repeats archive ID %1 in one collection").arg( archiveId ) );

				const auto referenceIt = references.constFind( archiveId );
				if (referenceIt == references.constEnd())
					return detail::fail( error, entryWhere + QStringLiteral(" refers to unknown archive ID %1").arg( archiveId ) );

				seenIds.insert( archiveId, true );
				entry.reference = referenceIt.value();
				collection.entries.append( entry );
			}

			collections.append( collection );
		}
	}

	const QJsonObject sourceObject = root.value( QStringLiteral("source") ).toObject();
	QString revision = sourceObject.value( QStringLiteral("revision") ).toString();

	Catalog parsed;
	parsed.references = references;
	parsed.collections = collections;
	parsed.sourceRevision = revision;
	out = std::move( parsed );
	return true;
}


/// Loads and parses a catalog file (by default the pinned Qt resource).
inline Catalog loadCatalog( const QString & resourcePath = QString::fromLatin1( CatalogResourcePath ),
                            QString * error = nullptr )
{
	Catalog catalog;

	QFile file( resourcePath );
	if (!file.open( QIODevice::ReadOnly ))
	{
		detail::fail( error, QStringLiteral("cannot open catalog \"%1\": %2")
			.arg( resourcePath, file.errorString() ) );
		return catalog;
	}

	const qint64 reportedSize = file.size();
	if (reportedSize > MaxCatalogBytes)
	{
		detail::fail( error, QStringLiteral("catalog \"%1\" is too large (%2 bytes)").arg( resourcePath ).arg( reportedSize ) );
		return catalog;
	}

	// Read at most one byte past the limit, in case the reported size is unknown
	// or the file grows while it is being read.
	const QByteArray json = file.read( MaxCatalogBytes + 1 );
	if (json.size() > MaxCatalogBytes)
	{
		detail::fail( error, QStringLiteral("catalog \"%1\" is too large").arg( resourcePath ) );
		return catalog;
	}
	if (file.error() != QFileDevice::NoError)
	{
		detail::fail( error, QStringLiteral("cannot read catalog \"%1\": %2").arg( resourcePath, file.errorString() ) );
		return catalog;
	}

	Catalog parsed;
	if (!parseCatalog( json, parsed, error ))
		return catalog;
	return parsed;
}


/// Contract convenience overload: load only the id -> reference verification table.
inline QHash< int, Reference > load()
{
	const Catalog catalog = loadCatalog();
	return catalog.references;
}


/// Computes the SHA-256 of a whole file.  Returns false and sets `error` on failure.
inline bool sha256OfFile( const QString & filePath, QByteArray & digest, QString * error = nullptr )
{
	QFile file( filePath );
	if (!file.open( QIODevice::ReadOnly ))
		return detail::fail( error, QStringLiteral("cannot open \"%1\": %2").arg( filePath, file.errorString() ) );

	QCryptographicHash hash( QCryptographicHash::Sha256 );
	while (!file.atEnd())
	{
		const QByteArray chunk = file.read( 1024 * 1024 );
		if (chunk.isEmpty())
		{
			if (file.error() != QFileDevice::NoError)
				return detail::fail( error, QStringLiteral("cannot read \"%1\": %2").arg( filePath, file.errorString() ) );
			break;
		}
		hash.addData( chunk );
	}

	digest = hash.result();
	return true;
}


namespace detail {

inline const std::array< quint32, 256 > & crc32Table()
{
	static const std::array< quint32, 256 > table = []()
	{
		std::array< quint32, 256 > values{};
		for (quint32 i = 0; i < 256; ++i)
		{
			quint32 crc = i;
			for (int bit = 0; bit < 8; ++bit)
				crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
			values[i] = crc;
		}
		return values;
	}();
	return table;
}

} // namespace detail


/// Computes the standard CRC-32 (zlib polynomial) of a whole file.
inline bool crc32OfFile( const QString & filePath, quint32 & crc, QString * error = nullptr )
{
	QFile file( filePath );
	if (!file.open( QIODevice::ReadOnly ))
		return detail::fail( error, QStringLiteral("cannot open \"%1\": %2").arg( filePath, file.errorString() ) );

	const auto & table = detail::crc32Table();
	quint32 value = 0xFFFFFFFFu;
	while (!file.atEnd())
	{
		const QByteArray chunk = file.read( 1024 * 1024 );
		if (chunk.isEmpty())
		{
			if (file.error() != QFileDevice::NoError)
				return detail::fail( error, QStringLiteral("cannot read \"%1\": %2").arg( filePath, file.errorString() ) );
			break;
		}
		for (const char byte : chunk)
			value = table[ (value ^ static_cast< unsigned char >( byte )) & 0xFFu ] ^ (value >> 8);
	}

	crc = value ^ 0xFFFFFFFFu;
	return true;
}


/// Options for Reference::matches.  Checking CRC is optional because SHA-256
/// and the exact size are already sufficient for the download integrity check.
struct MatchOptions
{
	bool verifyCrc32 = false;
};


/// Checks that a local file matches the catalog's exact size and SHA-256.
/** On mismatch, `error` contains a human-readable description and false is returned.
  * Use the MatchOptions overload to also verify the recorded CRC-32. */
inline bool matches( const Reference & reference, const QString & filePath,
                     MatchOptions options, QString * error = nullptr )
{
	if (!reference.isValid())
		return detail::fail( error, QStringLiteral("catalog reference for ID %1 is invalid").arg( reference.id ) );

	const QFileInfo info( filePath );
	if (!info.exists() || !info.isFile())
		return detail::fail( error, QStringLiteral("\"%1\" does not exist or is not a regular file").arg( filePath ) );

	if (info.size() != reference.size)
		return detail::fail( error, QStringLiteral("size mismatch for \"%1\": expected %2, got %3")
			.arg( filePath ).arg( reference.size ).arg( info.size() ) );

	QByteArray digest;
	if (!sha256OfFile( filePath, digest, error ))
		return false;
	if (digest != reference.sha256)
		return detail::fail( error, QStringLiteral("SHA-256 mismatch for \"%1\": expected %2, got %3")
			.arg( filePath, sha256Hex( reference.sha256 ), sha256Hex( digest ) ) );

	if (options.verifyCrc32)
	{
		if (!reference.hasCrc32)
			return detail::fail( error, QStringLiteral("catalog has no CRC-32 for archive ID %1").arg( reference.id ) );

		quint32 crc = 0;
		if (!crc32OfFile( filePath, crc, error ))
			return false;
		if (crc != reference.crc32)
			return detail::fail( error, QStringLiteral("CRC-32 mismatch for \"%1\": expected %2, got %3")
				.arg( filePath ).arg( reference.crc32 ).arg( crc ) );
	}

	return true;
}


/// Convenience overload that checks size and SHA-256 only.
inline bool matches( const Reference & reference, const QString & filePath, QString * error = nullptr )
{
	return matches( reference, filePath, MatchOptions{}, error );
}


} // namespace CacowardsCatalog


#endif // CACOWARDS_CATALOG_INCLUDED