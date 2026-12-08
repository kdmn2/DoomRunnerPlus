//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: bounded, read-only reader for GZDoom-family .zds save previews
//======================================================================================================================
//
// This module is intentionally header-only and depends only on QtCore plus the
// same minizip library that Sources/Utils/ZipReader.cpp already links.  It does
// not need a DoomRunner.pro change and it never extracts an archive to disk.
//
//
// What a .zds preview is
// ----------------------
// A ZDoom/GZDoom/UZDoom/VKDoom save is a ZIP archive.  The launcher only needs
// two optional members from it:
//
//   info.json     human-readable save metadata (Title, Current Map, Engine, ...)
//   savepic.png   the save thumbnail, always a PNG
//
// Both members are independently optional.  A save may carry only metadata,
// only a picture, both, or neither.  A malformed or missing info.json must not
// hide a valid savepic.png, and a malformed or missing savepic.png must not hide
// valid metadata.
//
//
// Public contract for the UI worker
// ---------------------------------
//   doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( savePath );
//
//   * `preview.status` is the overall result.  `ReadStatus::Success` means at
//     least one of `hasMetadata` / `hasImage` is true.  Other statuses never
//     accompany usable data:
//       - NotFound       the save path is not an existing regular file
//       - CantOpen       the file exists but is not a readable ZIP archive
//       - InvalidFormat  the ZIP directory is malformed, has more than
//                        MaxArchiveEntries entries, or a target member exceeds
//                        its size limits
//       - FailedToRead   a target member was truncated, corrupt, encrypted or
//                        otherwise unreadable (including a CRC mismatch)
//       - InfoNotPresent a readable ZIP with no usable info.json/savepic.png
//   * `preview.hasMetadata` is true only when info.json was present and parsed
//     as a JSON object.  The object may be empty or may contain only unknown
//     fields; inspect the individual strings for what was actually found.
//   * `preview.metadata.title`  comes from "Title", then "Description".
//     `preview.metadata.map`    comes from "Current Map", then "Map", then
//                               "Map Name".
//     `preview.metadata.engine` comes from "Engine", then "Software".
//     Key lookup is ASCII case-insensitive.  Missing keys, non-string values
//     and empty strings are ignored without invalidating the rest of the
//     metadata or the image.
//   * `preview.hasImage` is true only when savepic.png was present and its
//     header passed the PNG checks below.  `preview.png` then contains the raw
//     PNG bytes and `preview.pngWidth` / `preview.pngHeight` are the validated
//     IHDR dimensions.
//   * `doom::zdoomSaveDisplayTitle( preview, savePath )` returns the metadata
//     title when present, otherwise the save file's base name.  It is a small
//     convenience for the UI; it never touches the filesystem.
//
// The function is a pure, blocking file read.  Call it from a worker thread if
// the UI must stay responsive, and cache the result if the same save is shown
// repeatedly.  It has no global state and is safe to call concurrently for
// different paths.
//
// When `hasImage` is true the UI may decode `preview.png` with QImageReader, but
// it must force the PNG format (`setFormat("png")`, `setDecideFormatFromContent(
// false)`) and must not auto-detect other formats.  The dimensions are already
// bounded here, so the UI should still request a thumbnail size rather than
// decode a large image at full resolution.
//
//
// Safety bounds
// -------------
// Nothing is extracted to disk and no member is ever decompressed beyond the
// limits in namespace save_preview_limits.  The archive is opened directly with
// minizip; its central directory entry count is checked before iteration and
// the iteration itself is capped.  A target member is rejected before
// decompression if its declared compressed or uncompressed size is over the
// limit, and its CRC is verified by minizip before the bytes are accepted.
//
// savepic.png is accepted only when it starts with the PNG signature and its
// first chunk is a valid 13-byte IHDR whose width/height are non-zero, at most
// MaxPngDimension, and whose pixel count is at most MaxPngPixels.  The file must
// also end with an IEND chunk, so a header-only/truncated member is not handed
// to the UI as if it were decodable.  No image is decoded here and no other
// image format is guessed.
//
// Sources/Utils/ZipReader.cpp was reviewed for conventions, but it cannot be
// reused directly here: readOneOfFilesInsideZip() returns one member at a time,
// applies a single fixed cap and does not expose compressed sizes, so it cannot
// implement the independent, per-member budgets required above.

#ifndef ZDOOM_SAVE_PREVIEW_INCLUDED
#define ZDOOM_SAVE_PREVIEW_INCLUDED

#include "Essential.hpp"

#include "FileInfoCacheTypes.hpp"  // ReadStatus

#include <QByteArray>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QString>

#include <minizip/unzip.h>

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <limits>

namespace doom {

namespace save_preview_limits {

/// Largest accepted info.json after decompression (same cap as Doom Launcher).
inline constexpr quint64 MaxInfoJsonBytes = 2ull * 1024 * 1024;
/// Largest accepted compressed info.json member.
inline constexpr quint64 MaxInfoJsonCompressedBytes = 4ull * 1024 * 1024;

/// Largest accepted savepic.png after decompression (same cap as Doom Launcher).
inline constexpr quint64 MaxPngBytes = 4ull * 1024 * 1024;
/// Largest accepted compressed savepic.png member.
inline constexpr quint64 MaxPngCompressedBytes = 8ull * 1024 * 1024;

/// Largest accepted PNG width or height.
inline constexpr int MaxPngDimension = 8192;
/// Largest accepted PNG pixel count (width * height).  This rejects a claimed
/// 8192x8192 image even though each dimension is individually within the limit.
inline constexpr quint64 MaxPngPixels = 16ull * 1024 * 1024;

/// Largest accepted number of entries in the ZIP central directory.  A real
/// save archive contains a handful of entries; this only stops a hostile or
/// corrupt archive from making the iteration unbounded.
inline constexpr quint64 MaxArchiveEntries = 4096;

} // namespace save_preview_limits


/// Metadata extracted from a .zds info.json.  Empty means the field was absent,
/// had the wrong type, or was an empty string.
struct ZDoomSaveMetadata
{
	QString title;   ///< "Title", then "Description"
	QString map;     ///< "Current Map", then "Map", then "Map Name"
	QString engine;  ///< "Engine", then "Software"
};

/// Result of reading a .zds save preview.  See the file comment for the exact
/// contract.
struct ZDoomSavePreview
{
	ReadStatus status = ReadStatus::Uninitialized;

	bool hasMetadata = false;
	ZDoomSaveMetadata metadata;

	bool hasImage = false;
	QByteArray png;   ///< raw PNG bytes, valid only when hasImage is true
	int pngWidth = 0;
	int pngHeight = 0;
};


namespace detail {

/// Returns the last path component, accepting both ZIP separators.
inline QString entryBaseName( const QString & entryName )
{
	const int slash = entryName.lastIndexOf( QLatin1Char('/') );
	const int backslash = entryName.lastIndexOf( QLatin1Char('\\') );
	const int cut = std::max( slash, backslash );
	return cut >= 0 ? entryName.mid( cut + 1 ) : entryName;
}

/// ASCII case-insensitive comparison with a known member name.
inline bool entryNameEquals( const QString & name, const char * expected )
{
	return name.compare( QString::fromLatin1( expected ), Qt::CaseInsensitive ) == 0;
}

inline quint32 readBigEndian32( const char * data )
{
	const auto * bytes = reinterpret_cast< const unsigned char * >( data );
	return ( quint32( bytes[0] ) << 24 )
	     | ( quint32( bytes[1] ) << 16 )
	     | ( quint32( bytes[2] ) << 8 )
	     |   quint32( bytes[3] );
}

/// Validates only the PNG envelope needed before the UI decodes it.
/** Checks the signature, the IHDR length/type and the claimed dimensions/pixel
  * budget, then requires the IEND chunk at the end.  It does not decode image
  * data and does not accept any non-PNG format. */
inline bool validatePngEnvelope( const QByteArray & bytes, int & width, int & height )
{
	using namespace save_preview_limits;

	static const unsigned char signature[8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };

	if (bytes.size() < 24)
		return false;
	if (std::memcmp( bytes.constData(), signature, sizeof(signature) ) != 0)
		return false;
	if (readBigEndian32( bytes.constData() + 8 ) != 13)   // IHDR data length
		return false;
	if (std::memcmp( bytes.constData() + 12, "IHDR", 4 ) != 0)
		return false;

	const quint32 w = readBigEndian32( bytes.constData() + 16 );
	const quint32 h = readBigEndian32( bytes.constData() + 20 );
	if (w == 0 || h == 0)
		return false;
	if (w > static_cast< quint32 >( MaxPngDimension ) || h > static_cast< quint32 >( MaxPngDimension ))
		return false;
	if (static_cast< quint64 >( w ) * static_cast< quint64 >( h ) > MaxPngPixels)
		return false;

	// Reject a truncated/header-only member.  The last 12 bytes of a complete
	// PNG are the empty IEND chunk (length 0, "IEND", CRC); the CRC itself is
	// not needed because minizip already verified the whole member's CRC.
	if (bytes.size() < 8 + 25 + 12)
		return false;
	const int end = bytes.size();
	if (readBigEndian32( bytes.constData() + end - 12 ) != 0)
		return false;
	if (std::memcmp( bytes.constData() + end - 8, "IEND", 4 ) != 0)
		return false;

	width = static_cast< int >( w );
	height = static_cast< int >( h );
	return true;
}

/// Case-insensitively finds the first non-empty string value for one of the
/// given keys, in priority order.  Missing keys and non-string values fall
/// through to the next candidate without failing the whole parse.
inline bool findJsonString( const QJsonObject & object,
                            std::initializer_list< const char * > keys,
                            QString & out )
{
	for (const char * key : keys)
	{
		const QString wanted = QString::fromLatin1( key );
		for (auto it = object.constBegin(); it != object.constEnd(); ++it)
		{
			if (it.key().compare( wanted, Qt::CaseInsensitive ) != 0)
				continue;

			if (it.value().isString())
			{
				const QString value = it.value().toString();
				if (!value.isEmpty())
				{
					out = value;
					return true;
				}
			}
			break;  // key exists but is not a usable string; try the next key
		}
	}
	return false;
}

/// Parses info.json as leniently as possible.  `hasMetadata` is set only when
/// the bytes form a JSON object; individual fields stay empty when absent or
/// invalid.  On any failure the caller simply keeps no metadata.
inline void parseMetadata( const QByteArray & bytes, ZDoomSaveMetadata & metadata, bool & hasMetadata )
{
	QByteArray json = bytes;

	// QJsonDocument does not accept a UTF-8 BOM.
	if (json.startsWith( QByteArrayLiteral("\xEF\xBB\xBF") ))
		json.remove( 0, 3 );

	QJsonParseError error;
	const QJsonDocument document = QJsonDocument::fromJson( json, &error );
	if (error.error != QJsonParseError::NoError || !document.isObject())
		return;

	const QJsonObject object = document.object();
	hasMetadata = true;

	findJsonString( object, { "Title", "Description" }, metadata.title );
	findJsonString( object, { "Current Map", "Map", "Map Name" }, metadata.map );
	findJsonString( object, { "Engine", "Software" }, metadata.engine );
}

enum class MemberOutcome
{
	Ok,
	Oversized,
	ReadFailed,
};

/// Reads and CRC-checks the current ZIP member into `out`, enforcing both the
/// declared compressed size and the declared uncompressed size before opening
/// it.  The caller must have positioned the archive on the wanted entry.
inline MemberOutcome readCurrentMember( unzFile zip,
                                        const unz_file_info64 & info,
                                        quint64 maxUncompressedBytes,
                                        quint64 maxCompressedBytes,
                                        QByteArray & out )
{
	if (info.uncompressed_size > maxUncompressedBytes || info.compressed_size > maxCompressedBytes)
		return MemberOutcome::Oversized;
	if (info.uncompressed_size > 0 && info.compressed_size == 0)
		return MemberOutcome::ReadFailed;  // impossible size declaration
	if (info.uncompressed_size > static_cast< quint64 >( std::numeric_limits< int >::max() ))
		return MemberOutcome::Oversized;

	if (unzOpenCurrentFile( zip ) != UNZ_OK)
		return MemberOutcome::ReadFailed;

	QByteArray buffer;
	buffer.reserve( static_cast< int >( info.uncompressed_size ) );

	char chunk [64 * 1024];
	quint64 remaining = info.uncompressed_size;
	bool readError = false;

	while (remaining > 0)
	{
		const uLong wanted = static_cast< uLong >( std::min< quint64 >( remaining, sizeof(chunk) ) );
		const int got = unzReadCurrentFile( zip, chunk, wanted );
		if (got <= 0 || static_cast< uLong >( got ) > wanted)
		{
			readError = true;
			break;
		}

		buffer.append( chunk, got );
		remaining -= static_cast< quint64 >( got );
	}

	const int closeResult = unzCloseCurrentFile( zip );

	if (readError || remaining != 0 || closeResult != UNZ_OK)
		return MemberOutcome::ReadFailed;

	out = std::move( buffer );
	return MemberOutcome::Ok;
}

/// Owns the minizip archive handle.
struct ArchiveGuard
{
	unzFile zip;

	explicit ArchiveGuard( unzFile handle ) : zip( handle ) {}
	~ArchiveGuard() { if (zip) unzClose( zip ); }

	ArchiveGuard( const ArchiveGuard & ) = delete;
	ArchiveGuard & operator=( const ArchiveGuard & ) = delete;
};

} // namespace detail


/// Reads the optional metadata and thumbnail from a ZIP-based ZDoom save.
/** This is a blocking, read-only operation that never writes to disk.  See the
  * file comment for the exact status and field contract. */
inline ZDoomSavePreview readZDoomSavePreview( const QString & saveFilePath )
{
	using namespace save_preview_limits;

	ZDoomSavePreview result;

	const QFileInfo fileInfo( saveFilePath );
	if (!fileInfo.exists() || !fileInfo.isFile())
	{
		result.status = ReadStatus::NotFound;
		return result;
	}

	unzFile zip = unzOpen( saveFilePath.toUtf8().constData() );
	if (!zip)
	{
		result.status = ReadStatus::CantOpen;
		return result;
	}
	detail::ArchiveGuard archiveGuard( zip );

	unz_global_info64 globalInfo;
	if (unzGetGlobalInfo64( zip, &globalInfo ) != UNZ_OK)
	{
		result.status = ReadStatus::InvalidFormat;
		return result;
	}
	if (static_cast< quint64 >( globalInfo.number_entry ) > MaxArchiveEntries)
	{
		result.status = ReadStatus::InvalidFormat;
		return result;
	}
	if (globalInfo.number_entry == 0)
	{
		result.status = ReadStatus::InfoNotPresent;
		return result;
	}

	bool sawInfo = false;
	bool sawImage = false;
	bool invalidStructure = false;
	bool readFailure = false;
	quint64 entriesSeen = 0;

	int step = unzGoToFirstFile( zip );
	if (step != UNZ_OK)
	{
		result.status = (step == UNZ_END_OF_LIST_OF_FILE) ? ReadStatus::InfoNotPresent : ReadStatus::InvalidFormat;
		return result;
	}

	do
	{
		if (++entriesSeen > MaxArchiveEntries)
		{
			invalidStructure = true;
			break;
		}

		unz_file_info64 info;
		char nameBuffer [4096];
		if (unzGetCurrentFileInfo64( zip, &info, nameBuffer, sizeof(nameBuffer), nullptr, 0, nullptr, 0 ) != UNZ_OK)
		{
			invalidStructure = true;
			break;
		}

		// A filename longer than the buffer may be truncated; do not risk a
		// false match against a known member name.
		if (info.size_filename < sizeof(nameBuffer))
		{
			const QString entryName = QString::fromUtf8( nameBuffer, static_cast< int >( info.size_filename ) );
			const QString baseName = detail::entryBaseName( entryName );

			if (!sawInfo && detail::entryNameEquals( baseName, "info.json" ))
			{
				sawInfo = true;

				QByteArray bytes;
				const detail::MemberOutcome outcome = detail::readCurrentMember(
					zip, info, MaxInfoJsonBytes, MaxInfoJsonCompressedBytes, bytes );

				if (outcome == detail::MemberOutcome::Ok)
				{
					detail::parseMetadata( bytes, result.metadata, result.hasMetadata );
				}
				else if (outcome == detail::MemberOutcome::Oversized)
				{
					invalidStructure = true;
				}
				else
				{
					readFailure = true;
				}
			}
			else if (!sawImage && detail::entryNameEquals( baseName, "savepic.png" ))
			{
				sawImage = true;

				QByteArray bytes;
				const detail::MemberOutcome outcome = detail::readCurrentMember(
					zip, info, MaxPngBytes, MaxPngCompressedBytes, bytes );

				if (outcome == detail::MemberOutcome::Ok)
				{
					int width = 0;
					int height = 0;
					if (detail::validatePngEnvelope( bytes, width, height ))
					{
						result.png = std::move( bytes );
						result.pngWidth = width;
						result.pngHeight = height;
						result.hasImage = true;
					}
				}
				else if (outcome == detail::MemberOutcome::Oversized)
				{
					invalidStructure = true;
				}
				else
				{
					readFailure = true;
				}
			}
		}

		step = unzGoToNextFile( zip );
	}
	while (step == UNZ_OK);

	if (step != UNZ_END_OF_LIST_OF_FILE)
		invalidStructure = true;

	if (result.hasMetadata || result.hasImage)
		result.status = ReadStatus::Success;
	else if (invalidStructure)
		result.status = ReadStatus::InvalidFormat;
	else if (readFailure)
		result.status = ReadStatus::FailedToRead;
	else
		result.status = ReadStatus::InfoNotPresent;

	return result;
}

/// Returns the metadata title when available, otherwise the save file's base
/// name.  The UI can use this for a list label without a second filesystem call.
inline QString zdoomSaveDisplayTitle( const ZDoomSavePreview & preview, const QString & saveFilePath )
{
	if (preview.hasMetadata && !preview.metadata.title.isEmpty())
		return preview.metadata.title;

	const QFileInfo fileInfo( saveFilePath );
	const QString baseName = fileInfo.completeBaseName();
	return !baseName.isEmpty() ? baseName : fileInfo.fileName();
}

} // namespace doom

#endif // ZDOOM_SAVE_PREVIEW_INCLUDED
