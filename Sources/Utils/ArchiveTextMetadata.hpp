//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: bounded reader for classic archive/README text metadata
//
// This module is intentionally header-only: integrating it does not require a
// change to DoomRunner.pro.  It depends on QtCore only.  When minizip is
// available (detected via __has_include(<minizip/unzip.h>)) it can also read a
// bounded text member directly from a ZIP/PK3 archive without extracting it to
// disk.  If minizip is unavailable the archive entry point reports
// Status::NotSupported and the sidecar/raw parsers keep working.
//
// The parser intentionally follows the conventions of classic /idgames TXT
// headers ("Title : ...", "Author : ...", "Description :" followed by an
// indented block, terminated by a "===" rule or another known label).  It never
// writes anything; callers decide whether the returned optional metadata should
// be used.  Personal/library metadata is left untouched.
//======================================================================================================================

#ifndef ARCHIVE_TEXT_METADATA_INCLUDED
#define ARCHIVE_TEXT_METADATA_INCLUDED


#include <QByteArray>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QList>
#include <QLocale>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <initializer_list>
#include <utility>


// Optional minizip support.  A build may force this off by defining
// ARCHIVE_TEXT_METADATA_NO_MINIZIP before including the header.
#if !defined(ARCHIVE_TEXT_METADATA_NO_MINIZIP) && !defined(ARCHIVE_TEXT_METADATA_HAS_MINIZIP)
	#if defined(__has_include)
		#if __has_include(<minizip/unzip.h>)
			#define ARCHIVE_TEXT_METADATA_HAS_MINIZIP 1
		#endif
	#endif
#endif

#if defined(ARCHIVE_TEXT_METADATA_HAS_MINIZIP) && !defined(ARCHIVE_TEXT_METADATA_NO_MINIZIP)
	#include <minizip/unzip.h>
#endif


namespace ArchiveTextMetadata {


//======================================================================================================================
// limits

/// Maximum size of a single text payload (sidecar file or archive member).
/// Classic /idgames TXT files are a few KiB; 2 MiB is already pathological.
inline constexpr qint64 MaxTextBytes = 2 * 1024 * 1024;

/// Maximum number of archive entries inspected before giving up.
inline constexpr quint64 MaxArchiveEntries = 65536;

/// Maximum number of text members parsed from one archive.
inline constexpr int MaxArchiveTextCandidates = 64;

/// Maximum total uncompressed text bytes read from one archive.
inline constexpr qint64 MaxArchiveTextBytesTotal = 4 * 1024 * 1024;

/// Maximum archive member name length accepted.
inline constexpr int MaxArchiveEntryNameBytes = 4096;

/// Field/description sanitization limits.
inline constexpr int MaxFieldChars = 1024;
inline constexpr int MaxDateChars = 128;
inline constexpr int MaxDescriptionLines = 512;
inline constexpr int MaxDescriptionChars = 32 * 1024;


//======================================================================================================================
// results

enum class Status
{
	Success,        ///< Metadata with at least one useful field was parsed.
	NoMetadata,     ///< Text was read but contained no recognizable header fields.
	NotFound,       ///< No sidecar file or no matching archive entry exists.
	InvalidInput,   ///< Empty or otherwise unusable path.
	NotArchive,     ///< The path is not a ZIP/PK3 container.
	NotSupported,   ///< minizip was not available at compile time.
	CantOpen,       ///< The file/archive could not be opened.
	FailedToRead,   ///< The file/archive member could not be read.
	TooLarge,       ///< The payload or archive exceeded a hard limit.
};

inline const char * statusName( Status status )
{
	switch (status)
	{
		case Status::Success:      return "Success";
		case Status::NoMetadata:   return "NoMetadata";
		case Status::NotFound:     return "NotFound";
		case Status::InvalidInput: return "InvalidInput";
		case Status::NotArchive:   return "NotArchive";
		case Status::NotSupported: return "NotSupported";
		case Status::CantOpen:     return "CantOpen";
		case Status::FailedToRead: return "FailedToRead";
		case Status::TooLarge:     return "TooLarge";
	}
	return "Unknown";
}


/// Parsed metadata.  Every field is optional and empty when not present.
struct Metadata
{
	QString title;
	QString author;
	QString description;
	QString dateText;   ///< Date value exactly as written (after sanitization).
	QDate date;         ///< Parsed date, invalid when the text is not recognized.
	QString fileName;   ///< "Filename:" header, used for archive identity matching.

	/// Weighted usefulness, mirroring the reference reader's quality score.
	int quality() const
	{
		return (title.isEmpty() ? 0 : 4)
			+ (author.isEmpty() ? 0 : 2)
			+ (description.isEmpty() ? 0 : 1)
			+ (dateText.isEmpty() ? 0 : 1);
	}

	bool hasAnyField() const { return quality() > 0; }
};


/// Outcome of a read operation.  `source` is the sidecar path or archive member
/// name that produced the metadata (empty for raw parse calls).
struct Result
{
	Status status = Status::NoMetadata;
	Metadata metadata;
	QString source;

	bool ok() const { return status == Status::Success; }
};


namespace detail {

inline Result makeResult( Status status, Metadata metadata = {}, QString source = {} )
{
	Result result;
	result.status = status;
	result.metadata = std::move( metadata );
	result.source = std::move( source );
	return result;
}

} // namespace detail


//======================================================================================================================
// text decoding and sanitization

namespace detail {

inline bool isValidUtf8( const QByteArray & bytes, QString & out )
{
	const auto * data = reinterpret_cast< const unsigned char * >( bytes.constData() );
	const int size = int( bytes.size() );
	QString decoded;
	decoded.reserve( size );

	int i = 0;
	while (i < size)
	{
		const unsigned char first = data[ i ];
		if (first < 0x80)
		{
			decoded.append( QChar( ushort( first ) ) );
			++i;
			continue;
		}

		int length = 0;
		uint codePoint = 0;
		if ((first & 0xE0) == 0xC0)
		{
			length = 2;
			codePoint = first & 0x1F;
		}
		else if ((first & 0xF0) == 0xE0)
		{
			length = 3;
			codePoint = first & 0x0F;
		}
		else if ((first & 0xF8) == 0xF0)
		{
			length = 4;
			codePoint = first & 0x07;
		}
		else
		{
			return false;
		}

		if (i + length > size)
			return false;

		for (int k = 1; k < length; ++k)
		{
			const unsigned char next = data[ i + k ];
			if ((next & 0xC0) != 0x80)
				return false;
			codePoint = (codePoint << 6) | (next & 0x3F);
		}

		// Reject overlong encodings, UTF-16 surrogates and out-of-range code points.
		if ((length == 2 && codePoint < 0x80)
			|| (length == 3 && codePoint < 0x800)
			|| (length == 4 && codePoint < 0x10000)
			|| codePoint > 0x10FFFF
			|| (codePoint >= 0xD800 && codePoint <= 0xDFFF))
		{
			return false;
		}

		if (codePoint <= 0xFFFF)
		{
			decoded.append( QChar( ushort( codePoint ) ) );
		}
		else
		{
			codePoint -= 0x10000;
			decoded.append( QChar( ushort( 0xD800 + (codePoint >> 10) ) ) );
			decoded.append( QChar( ushort( 0xDC00 + (codePoint & 0x3FF) ) ) );
		}
		i += length;
	}

	out = std::move( decoded );
	return true;
}

/// Windows-1252 fallback used by classic pre-Unicode /idgames files.
inline QString decodeCp1252( const QByteArray & bytes )
{
	// 0x80..0x9F differ from ISO-8859-1.  0xFFFD marks the five undefined slots.
	static constexpr ushort highMap[ 32 ] = {
		0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
		0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
		0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
		0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
	};

	const auto * data = reinterpret_cast< const unsigned char * >( bytes.constData() );
	const int size = int( bytes.size() );
	QString decoded;
	decoded.reserve( size );

	for (int i = 0; i < size; ++i)
	{
		const unsigned char byte = data[ i ];
		if (byte >= 0x80 && byte <= 0x9F)
			decoded.append( QChar( highMap[ byte - 0x80 ] ) );
		else
			decoded.append( QChar( ushort( byte ) ) );
	}

	return decoded;
}

inline QString decodeUtf16( const QByteArray & bytes, bool littleEndian )
{
	const int size = int( bytes.size() );
	QString decoded;
	decoded.reserve( size / 2 );

	auto readUnit = [ & ]( int offset ) -> ushort
	{
		const unsigned char a = static_cast< unsigned char >( bytes[ offset ] );
		const unsigned char b = static_cast< unsigned char >( bytes[ offset + 1 ] );
		return littleEndian ? ushort( a | (b << 8) ) : ushort( (a << 8) | b );
	};

	for (int i = 0; i + 1 < size; i += 2)
	{
		const ushort unit = readUnit( i );
		if (unit >= 0xD800 && unit <= 0xDBFF && i + 3 < size)
		{
			const ushort low = readUnit( i + 2 );
			if (low >= 0xDC00 && low <= 0xDFFF)
			{
				decoded.append( QChar( unit ) );
				decoded.append( QChar( low ) );
				i += 2;
				continue;
			}
		}
		decoded.append( QChar( unit ) );
	}

	return decoded;
}

} // namespace detail


/// Decodes bounded text bytes with BOM/UTF-8/Windows-1252 fallback.
/**
  * Input is truncated to `maxBytes` first.  UTF-8 BOMs are removed, UTF-16
  * LE/BE BOMs switch endianness, valid UTF-8 is decoded as such, and anything
  * else falls back to Windows-1252 so classic names such as "Jägermörder"
  * survive instead of becoming replacement characters.
  */
inline QString decodeText( const QByteArray & bytes, qint64 maxBytes = MaxTextBytes )
{
	if (maxBytes <= 0 || bytes.isEmpty())
		return QString();

	QByteArray bounded = bytes.size() > maxBytes ? bytes.left( int( maxBytes ) ) : bytes;

	if (bounded.startsWith( QByteArrayLiteral( "\xEF\xBB\xBF" ) ))
		return QString::fromUtf8( bounded.constData() + 3, int( bounded.size() ) - 3 );
	if (bounded.startsWith( QByteArrayLiteral( "\xFF\xFE" ) ))
		return detail::decodeUtf16( bounded.mid( 2 ), true );
	if (bounded.startsWith( QByteArrayLiteral( "\xFE\xFF" ) ))
		return detail::decodeUtf16( bounded.mid( 2 ), false );

	QString utf8;
	if (detail::isValidUtf8( bounded, utf8 ))
		return utf8;

	return detail::decodeCp1252( bounded );
}


/// Collapses a value to a single, control-free line.
inline QString sanitizeSingleLine( const QString & value, int maxChars = MaxFieldChars )
{
	QString out;
	out.reserve( std::min( int( value.size() ), maxChars ) );

	bool pendingSpace = false;
	for (const QChar ch : value)
	{
		if (out.size() >= maxChars)
			break;

		const ushort code = ch.unicode();
		if (code == 0xFEFF && out.isEmpty())
			continue;  // stray BOM
		if (code < 0x20 || code == 0x7F || ch.isSpace())
		{
			if (!out.isEmpty())
				pendingSpace = true;
			continue;
		}

		if (pendingSpace)
		{
			out.append( QLatin1Char( ' ' ) );
			pendingSpace = false;
		}
		out.append( ch );
	}

	return out;
}


/// Normalizes a multiline block: CRLF/CR -> LF, controls dropped, trailing
/// whitespace removed, and line/character counts bounded.
inline QString sanitizeMultiline(
	const QString & value,
	int maxLines = MaxDescriptionLines,
	int maxChars = MaxDescriptionChars )
{
	QString normalized = value;
	normalized.replace( QLatin1String( "\r\n" ), QLatin1String( "\n" ) );
	normalized.replace( QLatin1Char( '\r' ), QLatin1Char( '\n' ) );

	const QStringList lines = normalized.split( QLatin1Char( '\n' ), Qt::KeepEmptyParts );
	QStringList kept;
	kept.reserve( std::min( int( lines.size() ), maxLines ) );

	int totalChars = 0;
	for (int i = 0; i < lines.size() && kept.size() < maxLines; ++i)
	{
		QString line = lines[ i ];
		if (i == 0 && line.startsWith( QChar( 0xFEFF ) ))
			line.remove( 0, 1 );

		QString clean;
		clean.reserve( line.size() );
		for (const QChar ch : line)
		{
			const ushort code = ch.unicode();
			if (code == 0x7F || (code < 0x20 && code != 0x09))
				continue;
			clean.append( ch );
		}

		while (!clean.isEmpty() && clean.back().isSpace())
			clean.chop( 1 );

		if (totalChars + clean.size() + 1 > maxChars)
		{
			const int allowed = maxChars - totalChars - 1;
			if (allowed > 0)
			{
				clean = clean.left( allowed );
				kept.append( clean );
			}
			break;
		}

		kept.append( clean );
		totalChars += clean.size() + 1;
	}

	while (!kept.isEmpty() && kept.first().trimmed().isEmpty())
		kept.removeFirst();
	while (!kept.isEmpty() && kept.last().trimmed().isEmpty())
		kept.removeLast();

	return kept.join( QLatin1Char( '\n' ) ).trimmed();
}


//======================================================================================================================
// header parsing

namespace detail {

inline bool trySplitField( const QString & line, QString & label, QString & value )
{
	const int separator = line.indexOf( QLatin1Char( ':' ) );
	if (separator <= 0)
	{
		label.clear();
		value.clear();
		return false;
	}
	label = line.left( separator ).trimmed();
	value = line.mid( separator + 1 ).trimmed();
	return !label.isEmpty();
}

inline bool isKnownLabel( const QString & label )
{
	static const QStringList knownLabels = {
		QStringLiteral( "title" ),
		QStringLiteral( "author" ),
		QStringLiteral( "authors" ),
		QStringLiteral( "description" ),
		QStringLiteral( "date finished" ),
		QStringLiteral( "release date" ),
		QStringLiteral( "date" ),
		QStringLiteral( "filename" ),
		QStringLiteral( "game" ),
		QStringLiteral( "advanced engine needed" ),
		QStringLiteral( "primary purpose" ),
		QStringLiteral( "additional credits to" ),
		QStringLiteral( "email address" ),
		QStringLiteral( "misc. author info" ),
		QStringLiteral( "base" ),
		QStringLiteral( "build time" ),
		QStringLiteral( "editors used" ),
		QStringLiteral( "known bugs" ),
		QStringLiteral( "may not run with" ),
		QStringLiteral( "tested with" ),
		QStringLiteral( "iwad" ),
		QStringLiteral( "required files" ),
		QStringLiteral( "dependencies" ),
		QStringLiteral( "requires" ),
	};

	for (const QString & known : knownLabels)
	{
		if (label.compare( known, Qt::CaseInsensitive ) == 0)
			return true;
	}
	return false;
}

inline QString findSingleLine( const QStringList & lines, std::initializer_list< const char * > labels )
{
	for (const QString & line : lines)
	{
		QString label;
		QString value;
		if (!trySplitField( line, label, value ) || value.isEmpty())
			continue;

		for (const char * wanted : labels)
		{
			if (label.compare( QLatin1String( wanted ), Qt::CaseInsensitive ) == 0 )
				return value;
		}
	}
	return QString();
}

inline QString trimRight( QString line )
{
	while (!line.isEmpty() && line.back().isSpace())
		line.chop( 1 );
	return line;
}

inline QString findDescription( const QStringList & lines )
{
	for (int i = 0; i < lines.size(); ++i)
	{
		QString label;
		QString value;
		if (!trySplitField( lines[ i ], label, value )
			|| label.compare( QLatin1String( "description" ), Qt::CaseInsensitive ) != 0)
		{
			continue;
		}

		QStringList collected;
		if (!value.isEmpty())
			collected.append( value );

		for (++i; i < lines.size(); ++i)
		{
			const QString & line = lines[ i ];
			if (line.trimmed().startsWith( QLatin1String( "===" ) ))
				break;

			QString nextLabel;
			QString ignored;
			if (trySplitField( line, nextLabel, ignored ) && isKnownLabel( nextLabel ))
				break;

			collected.append( trimRight( line ) );
		}

		return collected.join( QLatin1Char( '\n' ) ).trimmed();
	}
	return QString();
}

inline QDate parseReadableDate( const QString & value )
{
	QString text = value.trimmed();
	if (text.isEmpty())
		return QDate();

	static const QRegularExpression ordinalSuffix(
		QStringLiteral( "\\b([0-9]{1,2})(?:st|nd|rd|th)\\b" ),
		QRegularExpression::CaseInsensitiveOption );
	text.replace( ordinalSuffix, QStringLiteral( "\\1" ) );
	text = text.simplified();

	QDate iso = QDate::fromString( text, Qt::ISODate );
	if (iso.isValid())
		return iso;

	static const QLocale cLocale = QLocale::c();
	static const char * const formats [] = {
		"yyyy-MM-dd", "yyyy/MM/dd", "yyyy.MM.dd",
		"MM/dd/yyyy", "M/d/yyyy", "MM/dd/yy", "M/d/yy",
		"MMMM d, yyyy", "MMMM d yyyy", "MMM d, yyyy", "MMM d yyyy",
		"d MMMM yyyy", "d MMM yyyy", "d MMMM, yyyy", "d MMM, yyyy",
		"MMMM d, yy", "MMM d, yy",
		"yyyyMMdd",
	};

	for (const char * format : formats)
	{
		const QDate date = cLocale.toDate( text, QString::fromLatin1( format ) );
		if (date.isValid())
			return date;
	}

	return QDate();
}

} // namespace detail


/// Parses already-decoded TXT content.  Missing/malformed fields stay empty.
inline Metadata parseText( const QString & text )
{
	Metadata metadata;

	QString normalized = text;
	normalized.replace( QLatin1String( "\r\n" ), QLatin1String( "\n" ) );
	normalized.replace( QLatin1Char( '\r' ), QLatin1Char( '\n' ) );
	if (normalized.startsWith( QChar( 0xFEFF ) ))
		normalized.remove( 0, 1 );

	const QStringList lines = normalized.split( QLatin1Char( '\n' ), Qt::KeepEmptyParts );

	metadata.title = sanitizeSingleLine(
		detail::findSingleLine( lines, { "title" } ) );
	metadata.author = sanitizeSingleLine(
		detail::findSingleLine( lines, { "author", "authors" } ) );
	metadata.description = sanitizeMultiline(
		detail::findDescription( lines ) );

	const QString dateText = detail::findSingleLine(
		lines, { "date finished", "release date", "date" } );
	metadata.dateText = sanitizeSingleLine( dateText, MaxDateChars );
	metadata.date = detail::parseReadableDate( dateText );

	metadata.fileName = sanitizeSingleLine(
		detail::findSingleLine( lines, { "filename" } ), MaxFieldChars );

	return metadata;
}


/// Decodes and parses bounded TXT bytes.  Oversized input is rejected before
/// parsing; malformed/empty input yields Status::NoMetadata.
inline Result parseBytes( const QByteArray & bytes, QString source = {} )
{
	if (bytes.size() > MaxTextBytes)
		return detail::makeResult( Status::TooLarge, {}, std::move( source ) );

	Metadata metadata = parseText( decodeText( bytes ) );
	const Status status = metadata.hasAnyField() ? Status::Success : Status::NoMetadata;
	return detail::makeResult( status, std::move( metadata ), std::move( source ) );
}


//======================================================================================================================
// local sidecar TXT

/// Candidate sidecar paths for a game file, in deterministic preference order:
/// "<stem>.txt", "<stem>.TXT", then "<full filename>.txt".
inline QStringList sidecarTextPaths( const QString & targetFilePath )
{
	QStringList paths;
	if (targetFilePath.trimmed().isEmpty())
		return paths;

	const QFileInfo info( targetFilePath );
	const QDir directory = info.absoluteDir();

	auto add = [ & ]( const QString & name )
	{
		if (name.isEmpty())
			return;
		const QString path = directory.filePath( name );
		if (!paths.contains( path ))
			paths.append( path );
	};

	const QString stem = info.completeBaseName();
	if (!stem.isEmpty())
	{
		add( stem + QStringLiteral( ".txt" ) );
		add( stem + QStringLiteral( ".TXT" ) );
	}

	const QString fileName = info.fileName();
	if (!fileName.isEmpty())
		add( fileName + QStringLiteral( ".txt" ) );

	return paths;
}


/// Reads the first matching bounded sidecar TXT next to `targetFilePath`.
/**
  * The function only reads; it never creates, renames or overwrites anything.
  * If no sidecar exists the result is Status::NotFound, so callers can fall
  * back to archive metadata or to their existing library data.
  */
inline Result readSidecarTextMetadata( const QString & targetFilePath )
{
	if (targetFilePath.trimmed().isEmpty())
		return detail::makeResult( Status::InvalidInput );

	const QStringList candidates = sidecarTextPaths( targetFilePath );
	for (const QString & path : candidates)
	{
		const QFileInfo info( path );
		if (!info.exists() || !info.isFile())
			continue;
		if (info.size() > MaxTextBytes)
			return detail::makeResult( Status::TooLarge, {}, path );

		QFile file( path );
		if (!file.open( QIODevice::ReadOnly ))
			return detail::makeResult( Status::CantOpen, {}, path );

		const QByteArray bytes = file.read( MaxTextBytes + 1 );
		if (file.error() != QFileDevice::NoError)
			return detail::makeResult( Status::FailedToRead, {}, path );
		if (bytes.size() > MaxTextBytes)
			return detail::makeResult( Status::TooLarge, {}, path );

		return parseBytes( bytes, path );
	}

	return detail::makeResult( Status::NotFound );
}


//======================================================================================================================
// ZIP/PK3 member TXT (minizip, no disk extraction)

/// True for container suffixes minizip can read.
inline bool isZipContainerPath( const QString & path )
{
	const QString suffix = QFileInfo( path ).suffix().toLower();
	return suffix == QLatin1String( "zip" ) || suffix == QLatin1String( "pk3" );
}


/// True for archive members that may contain classic text metadata.
inline bool isMetadataTextName( const QString & entryName )
{
	QString name = entryName;
	name.replace( QLatin1Char( '\\' ), QLatin1Char( '/' ) );
	const int slash = name.lastIndexOf( QLatin1Char( '/' ) );
	if (slash >= 0)
		name = name.mid( slash + 1 );
	if (name.isEmpty())
		return false;

	if (name.endsWith( QLatin1String( ".txt" ), Qt::CaseInsensitive ))
		return true;
	return name.compare( QLatin1String( "WADINFO" ), Qt::CaseInsensitive ) == 0
		|| name.compare( QLatin1String( "GAMEINFO" ), Qt::CaseInsensitive ) == 0;
}


/// True for archive members that look like playable game data.
inline bool isPlayableFileName( const QString & entryName )
{
	QString name = entryName;
	name.replace( QLatin1Char( '\\' ), QLatin1Char( '/' ) );
	const int slash = name.lastIndexOf( QLatin1Char( '/' ) );
	if (slash >= 0)
		name = name.mid( slash + 1 );

	const QString suffix = QFileInfo( name ).suffix().toLower();
	return suffix == QLatin1String( "wad" )
		|| suffix == QLatin1String( "pk3" )
		|| suffix == QLatin1String( "ipk3" )
		|| suffix == QLatin1String( "pk7" )
		|| suffix == QLatin1String( "pke" );
}


/// Normalizes a file name to a stable identity used to match "Filename:" fields.
inline QString archiveIdentity( const QString & fileName )
{
	QString base = fileName.trimmed();
	if (base.size() >= 2 && base.startsWith( QLatin1Char( '"' ) ) && base.endsWith( QLatin1Char( '"' ) ))
		base = base.mid( 1, base.size() - 2 );
	base.replace( QLatin1Char( '\\' ), QLatin1Char( '/' ) );

	const int slash = base.lastIndexOf( QLatin1Char( '/' ) );
	if (slash >= 0)
		base = base.mid( slash + 1 );
	const int dot = base.lastIndexOf( QLatin1Char( '.' ) );
	if (dot > 0)
		base = base.left( dot );

	static const QRegularExpression versionSuffix(
		QStringLiteral( "[\\s_.-]+(?:(?:v|rc|rev|beta)\\s*)?\\d+(?:[._-]\\d+)*[a-z]?$" ),
		QRegularExpression::CaseInsensitiveOption );
	base.remove( versionSuffix );

	QString identity;
	identity.reserve( base.size() );
	for (const QChar ch : base)
	{
		if (ch.isLetterOrNumber())
			identity.append( ch.toUpper() );
	}
	return identity;
}


namespace detail {

struct Candidate
{
	Metadata metadata;
	QString entryName;
};

inline int identityScore( const Candidate & candidate, const QString & expectedName, const QString & expectedTitle )
{
	int score = 0;
	const QString title = expectedTitle.trimmed();
	if (!title.isEmpty()
		&& candidate.metadata.title.compare( title, Qt::CaseInsensitive ) == 0)
	{
		score += 4;
	}

	if (!candidate.metadata.fileName.isEmpty() && !expectedName.trimmed().isEmpty())
	{
		const QString candidateIdentity = archiveIdentity( candidate.metadata.fileName );
		const QString expectedIdentity = archiveIdentity( expectedName );
		if (!candidateIdentity.isEmpty() && candidateIdentity == expectedIdentity)
			score += 2;
	}

	return score;
}

} // namespace detail


/// Reads a bounded TXT member from a ZIP/PK3 archive without extracting it.
/**
  * Selection mirrors the reference reader:
  *  - a candidate whose Title equals `expectedTitle` scores highest,
  *  - a candidate whose "Filename:" identity equals `expectedFileName` scores
  *    next (when `expectedFileName` is empty the archive's own name is used),
  *  - when the archive name differs from a single playable member, the document
  *    is matched against that member's identity,
  *  - when no identity matches, a single candidate without a "Filename:" field
  *    is accepted, while ambiguous candidates are rejected.
  *
  * Hard limits: MaxArchiveEntries, MaxTextBytes per member,
  * MaxArchiveTextCandidates parsed members and MaxArchiveTextBytesTotal.
  * Returns Status::NotSupported when built without minizip.
  */
inline Result readArchiveTextMetadata(
	const QString & archivePath,
	const QString & expectedFileName = QString(),
	const QString & expectedTitle = QString() )
{
	if (archivePath.trimmed().isEmpty())
		return detail::makeResult( Status::InvalidInput );
	if (!isZipContainerPath( archivePath ))
		return detail::makeResult( Status::NotArchive );

#if defined(ARCHIVE_TEXT_METADATA_HAS_MINIZIP) && !defined(ARCHIVE_TEXT_METADATA_NO_MINIZIP)

	const QFileInfo archiveInfo( archivePath );
	if (!archiveInfo.exists() || !archiveInfo.isFile())
		return detail::makeResult( Status::NotFound );

	unzFile zip = unzOpen( archivePath.toUtf8().constData() );
	if (!zip)
		return detail::makeResult( Status::CantOpen, {}, archivePath );

	struct ZipCloser
	{
		unzFile file;
		~ZipCloser() { if (file) unzClose( file ); }
	} zipCloser{ zip };

	unz_global_info64 globalInfo = {};
	if (unzGetGlobalInfo64( zip, &globalInfo ) != UNZ_OK)
		return detail::makeResult( Status::FailedToRead, {}, archivePath );
	if (globalInfo.number_entry > MaxArchiveEntries)
		return detail::makeResult( Status::TooLarge, {}, archivePath );

	const QString expectedName = expectedFileName.trimmed().isEmpty()
		? archiveInfo.fileName()
		: expectedFileName;

	QList< detail::Candidate > candidates;
	QStringList playableIdentities;
	qint64 totalTextBytes = 0;

	if (unzGoToFirstFile( zip ) == UNZ_OK)
	{
		do
		{
			if (candidates.size() >= MaxArchiveTextCandidates)
				break;

			unz_file_info64 fileInfo = {};
			char nameBuffer[ MaxArchiveEntryNameBytes ];
			nameBuffer[ 0 ] = '\0';
			nameBuffer[ MaxArchiveEntryNameBytes - 1 ] = '\0';

			if (unzGetCurrentFileInfo64(
					zip, &fileInfo, nameBuffer, uLong( MaxArchiveEntryNameBytes ),
					nullptr, 0, nullptr, 0 ) != UNZ_OK)
			{
				return detail::makeResult( Status::FailedToRead, {}, archivePath );
			}
			if (fileInfo.size_filename >= uLong( MaxArchiveEntryNameBytes ))
				continue;  // unreasonably long member name

			const QString entryName = QString::fromUtf8( nameBuffer );
			if (entryName.isEmpty() || entryName.endsWith( QLatin1Char( '/' ) )
				|| entryName.endsWith( QLatin1Char( '\\' ) ))
			{
				continue;
			}

			// Remember up to two playable identities for the distribution-archive
			// fallback below (a zip whose name differs from the game file).
			if (playableIdentities.size() < 2 && isPlayableFileName( entryName ))
			{
				const QString identity = archiveIdentity( entryName );
				if (!identity.isEmpty() && !playableIdentities.contains( identity ))
					playableIdentities.append( identity );
			}

			if (!isMetadataTextName( entryName ))
				continue;

			const qint64 entrySize = qint64( fileInfo.uncompressed_size );
			if (entrySize <= 0 || entrySize > MaxTextBytes)
				continue;  // per-member size cap
			if (totalTextBytes + entrySize > MaxArchiveTextBytesTotal)
				break;     // aggregate cap

			if (unzOpenCurrentFile( zip ) != UNZ_OK)
				continue;

			QByteArray bytes;
			bytes.reserve( int( entrySize ) );
			bool readOk = true;
			qint64 remaining = entrySize;
			char readBuffer[ 64 * 1024 ];
			while (remaining > 0)
			{
				const unsigned int chunk = static_cast< unsigned int >(
					std::min< qint64 >( remaining, qint64( sizeof( readBuffer ) ) ) );
				const int got = unzReadCurrentFile( zip, readBuffer, chunk );
				if (got <= 0 || qint64( got ) > remaining)
				{
					readOk = false;
					break;
				}
				bytes.append( readBuffer, got );
				remaining -= got;
			}
			if (unzCloseCurrentFile( zip ) != UNZ_OK)
				readOk = false;
			if (!readOk)
				continue;

			totalTextBytes += bytes.size();

			Result parsed = parseBytes( bytes, entryName );
			if (parsed.metadata.hasAnyField())
			{
				detail::Candidate candidate;
				candidate.metadata = std::move( parsed.metadata );
				candidate.entryName = entryName;
				candidates.append( std::move( candidate ) );
			}
		}
		while (unzGoToNextFile( zip ) == UNZ_OK);
	}

	int bestIndex = -1;
	int bestScore = -1;
	int bestQuality = -1;
	for (int i = 0; i < candidates.size(); ++i)
	{
		const int score = detail::identityScore( candidates[ i ], expectedName, expectedTitle );
		const int quality = candidates[ i ].metadata.quality();
		if (score > bestScore || (score == bestScore && quality > bestQuality))
		{
			bestIndex = i;
			bestScore = score;
			bestQuality = quality;
		}
	}

	if (bestIndex >= 0 && bestScore > 0)
	{
		return detail::makeResult(
			Status::Success,
			std::move( candidates[ bestIndex ].metadata ),
			std::move( candidates[ bestIndex ].entryName ) );
	}

	// A distribution archive can have a different name from its game file.
	// When exactly one playable member exists, match the document's Filename
	// field against that member's identity.
	if (playableIdentities.size() == 1)
	{
		int playableIndex = -1;
		int playableQuality = -1;
		for (int i = 0; i < candidates.size(); ++i)
		{
			if (candidates[ i ].metadata.fileName.isEmpty()
				|| archiveIdentity( candidates[ i ].metadata.fileName ) != playableIdentities.first())
			{
				continue;
			}
			const int quality = candidates[ i ].metadata.quality();
			if (quality > playableQuality)
			{
				playableIndex = i;
				playableQuality = quality;
			}
		}
		if (playableIndex >= 0)
		{
			return detail::makeResult(
				Status::Success,
				std::move( candidates[ playableIndex ].metadata ),
				std::move( candidates[ playableIndex ].entryName ) );
		}
	}

	// A document that does not identify a different file belongs to the archive.
	int unidentifiedIndex = -1;
	int unidentifiedCount = 0;
	for (int i = 0; i < candidates.size(); ++i)
	{
		if (candidates[ i ].metadata.fileName.isEmpty())
		{
			unidentifiedIndex = i;
			++unidentifiedCount;
		}
	}
	if (unidentifiedCount == 1)
	{
		return detail::makeResult(
			Status::Success,
			std::move( candidates[ unidentifiedIndex ].metadata ),
			std::move( candidates[ unidentifiedIndex ].entryName ) );
	}

	return detail::makeResult( Status::NoMetadata, {}, archivePath );

#else

	Q_UNUSED( expectedFileName )
	Q_UNUSED( expectedTitle )
	return detail::makeResult( Status::NotSupported, {}, archivePath );

#endif
}


} // namespace ArchiveTextMetadata


#endif // ARCHIVE_TEXT_METADATA_INCLUDED
