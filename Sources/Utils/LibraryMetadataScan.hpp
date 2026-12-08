//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: read-only adapter that turns sidecar/archive text into a LocalLibrary::MetadataPatch
//
// This module is intentionally header-only and optional: integrating it does not require a change to DoomRunner.pro.
// It is a thin layer on top of Utils/ArchiveTextMetadata.hpp.  The reader already knows how to parse a bounded TXT
// sidecar next to a file and a bounded TXT member inside a ZIP/PK3 archive.  What is missing for the local library
// is the deterministic policy around it:
//
//  - a WAD (or any non-ZIP/PK3 file) is never read as text; only a sidecar TXT is considered for it,
//  - a sidecar is preferred over archive text, and archive text fills only fields the sidecar did not supply,
//  - only non-empty title/author/description/date values are returned, in a form LocalLibrary accepts,
//  - values are clamped to the store limits and a truncation is reported through Result::warning.
//
// The helper only reads files.  It does not write the library, start jobs, mutate a record or touch artwork.  It is
// safe to call from a worker thread (for example QtConcurrent::run) and the result can then be handed to
// LocalLibrary::applyScannedMetadata() on the UI thread.
//======================================================================================================================

#ifndef LIBRARY_METADATA_SCAN_INCLUDED
#define LIBRARY_METADATA_SCAN_INCLUDED


#include "LocalLibrary.hpp"
#include "Utils/ArchiveTextMetadata.hpp"

#include <QString>

#include <optional>
#include <utility>


namespace LibraryMetadataScan {


//======================================================================================================================
// limits

/// Storage limits mirrored from LocalLibrary.  They are deliberately duplicated instead of exposing the private
/// constants of LocalLibrary.cpp, so this adapter stays a pure reader.  The defaults match the current store.
struct Limits
{
	int maxTitleChars = 4096;
	int maxAuthorChars = 4096;
	int maxDescriptionChars = 128 * 1024;
	int maxDateChars = 128;
};


/// Result of one scan.  `patch` contains only title/author/description/date; artwork and collections stay unset.
struct Result
{
	ArchiveTextMetadata::Status status = ArchiveTextMetadata::Status::NoMetadata;

	/// Metadata that can be passed to LocalLibrary::applyScannedMetadata().
	LocalLibrary::MetadataPatch patch;

	/// Sidecar path or archive member name that supplied the first used field.
	/** When both a sidecar and an archive contribute, the sidecar is the primary source. */
	QString source;

	/// Human-readable explanation when status is not Success.
	QString error;

	/// Non-fatal note, e.g. when a value had to be shortened to fit the store.
	QString warning;

	/// True when at least one value was shortened to a configured limit.
	bool trimmed = false;

	/// True when the scan produced at least one usable field.
	bool ok() const
	{
		return status == ArchiveTextMetadata::Status::Success
			&& ((patch.title && !patch.title->isEmpty())
				|| (patch.author && !patch.author->isEmpty())
				|| (patch.description && !patch.description->isEmpty())
				|| (patch.date && !patch.date->isEmpty()));
	}
};


namespace detail {

inline bool hasAnyField( const LocalLibrary::MetadataPatch & patch )
{
	return (patch.title && !patch.title->isEmpty())
		|| (patch.author && !patch.author->isEmpty())
		|| (patch.description && !patch.description->isEmpty())
		|| (patch.date && !patch.date->isEmpty());
}

/// Clamps an already sanitized single-line value to a store limit.
inline QString clampSingleLine( QString value, int maxChars, bool & trimmed )
{
	value = value.trimmed();
	if (value.isEmpty())
		return QString();

	if (maxChars <= 0)
	{
		trimmed = true;
		return QString();
	}

	if (value.size() > maxChars)
	{
		value = value.left( maxChars ).trimmed();
		trimmed = true;
	}
	return value;
}

/// Clamps an already sanitized multiline value while keeping the existing line structure.
inline QString clampDescription( QString value, int maxChars, bool & trimmed )
{
	if (value.isEmpty())
		return QString();

	if (maxChars <= 0)
	{
		trimmed = true;
		return QString();
	}

	if (value.size() > maxChars)
	{
		trimmed = true;
		return ArchiveTextMetadata::sanitizeMultiline(
			value.left( maxChars ), ArchiveTextMetadata::MaxDescriptionLines, maxChars );
	}
	return value;
}

/// Canonical date value: ISO for a recognized date, otherwise the original free-form text.
inline QString dateValue( const ArchiveTextMetadata::Metadata & metadata )
{
	if (metadata.date.isValid())
		return metadata.date.toString( Qt::ISODate );
	return metadata.dateText;
}

/// Merges fields that the result does not have yet.  The first source (sidecar) therefore wins per field.
inline void mergeMetadata(
	const ArchiveTextMetadata::Metadata & metadata, const QString & source, const Limits & limits, Result & result )
{
	bool used = false;
	bool trimmedHere = false;

	auto mergeSingleLine = [ & ]( std::optional< QString > & target, const QString & value, int maxChars )
	{
		if (target || value.isEmpty())
			return;

		bool trimmed = false;
		QString clamped = clampSingleLine( value, maxChars, trimmed );
		if (clamped.isEmpty())
			return;

		target = std::move( clamped );
		used = true;
		trimmedHere = trimmedHere || trimmed;
	};

	mergeSingleLine( result.patch.title, metadata.title, limits.maxTitleChars );
	mergeSingleLine( result.patch.author, metadata.author, limits.maxAuthorChars );

	if (!result.patch.description && !metadata.description.isEmpty())
	{
		bool trimmed = false;
		QString clamped = clampDescription( metadata.description, limits.maxDescriptionChars, trimmed );
		if (!clamped.isEmpty())
		{
			result.patch.description = std::move( clamped );
			used = true;
			trimmedHere = trimmedHere || trimmed;
		}
	}

	if (!result.patch.date)
	{
		bool trimmed = false;
		QString clamped = clampSingleLine(
			dateValue( metadata ), limits.maxDateChars, trimmed );
		if (!clamped.isEmpty())
		{
			result.patch.date = std::move( clamped );
			used = true;
			trimmedHere = trimmedHere || trimmed;
		}
	}

	if (used && result.source.isEmpty())
		result.source = source;
	if (trimmedHere)
		result.trimmed = true;
}

} // namespace detail


//======================================================================================================================
/// Reads text metadata for one local file and converts it to a LocalLibrary metadata patch.
/**
  * `path` is the stored path of a library record.  Only a TXT sidecar next to it and, when the suffix is `.zip` or
  * `.pk3`, a bounded TXT member inside the archive are inspected.  A `.wad` (or any other non-container file) is
  * never decoded as text; for such a file only the sidecar is considered.
  *
  * `expectedFileName` and `expectedTitle` are forwarded to ArchiveTextMetadata::readArchiveTextMetadata() and may
  * be left empty to use the archive's own name and no title match.  The scan is deterministic: the sidecar is
  * read first, the archive second, and an archive field is used only when the sidecar did not provide that field.
  *
  * The returned patch is limited to non-empty title, author, description and date values and is clamped to
  * `limits`.  `Result::trimmed` / `Result::warning` report a truncation, `Result::error` explains a failed scan.
  * The function performs no writes and can run on a worker thread.
  */
inline Result scan(
	const QString & path,
	const QString & expectedFileName = QString(),
	const QString & expectedTitle = QString(),
	const Limits & limits = Limits() )
{
	Result result;

	if (path.trimmed().isEmpty())
	{
		result.status = ArchiveTextMetadata::Status::InvalidInput;
		result.error = QStringLiteral("The library file path is empty.");
		return result;
	}

	const ArchiveTextMetadata::Result sidecar =
		ArchiveTextMetadata::readSidecarTextMetadata( path );
	detail::mergeMetadata( sidecar.metadata, sidecar.source, limits, result );

	const bool archiveAttempted = ArchiveTextMetadata::isZipContainerPath( path );
	ArchiveTextMetadata::Result archive;
	if (archiveAttempted)
	{
		archive = ArchiveTextMetadata::readArchiveTextMetadata(
			path, expectedFileName, expectedTitle );
		detail::mergeMetadata( archive.metadata, archive.source, limits, result );
	}

	if (detail::hasAnyField( result.patch ))
	{
		result.status = ArchiveTextMetadata::Status::Success;
		if (result.trimmed)
		{
			result.warning = QStringLiteral(
				"Some metadata was shortened to fit the local library storage limits." );
		}
		return result;
	}

	// Nothing usable.  Pick the most informative status deterministically so the caller can explain it.
	const auto anyStatus = [ & ]( ArchiveTextMetadata::Status status )
	{
		return sidecar.status == status || (archiveAttempted && archive.status == status);
	};
	const auto anyReadable = [ & ]()
	{
		const auto readable = []( ArchiveTextMetadata::Status status )
		{
			return status == ArchiveTextMetadata::Status::Success
				|| status == ArchiveTextMetadata::Status::NoMetadata;
		};
		return readable( sidecar.status ) || (archiveAttempted && readable( archive.status ));
	};

	if (anyStatus( ArchiveTextMetadata::Status::TooLarge ))
	{
		result.status = ArchiveTextMetadata::Status::TooLarge;
		result.error = QStringLiteral(
			"A sidecar or archive text payload exceeded the size limit and was not read." );
	}
	else if (anyStatus( ArchiveTextMetadata::Status::FailedToRead ))
	{
		result.status = ArchiveTextMetadata::Status::FailedToRead;
		result.error = QStringLiteral(
			"The sidecar or archive text metadata could not be read completely." );
	}
	else if (anyStatus( ArchiveTextMetadata::Status::CantOpen ))
	{
		result.status = ArchiveTextMetadata::Status::CantOpen;
		result.error = QStringLiteral(
			"The sidecar or archive could not be opened (it may be unreadable or not a valid ZIP/PK3)." );
	}
	else if (archiveAttempted
		&& archive.status == ArchiveTextMetadata::Status::NotSupported
		&& sidecar.status == ArchiveTextMetadata::Status::NotFound)
	{
		result.status = ArchiveTextMetadata::Status::NotSupported;
		result.error = QStringLiteral(
			"Reading text metadata from ZIP/PK3 archives is not supported in this build "
			"(minizip was unavailable at compile time)." );
	}
	else if (anyStatus( ArchiveTextMetadata::Status::NoMetadata ))
	{
		result.status = ArchiveTextMetadata::Status::NoMetadata;
		result.error = QStringLiteral(
			"The sidecar or archive text contained no recognizable title, author, description or date field." );
	}
	else if (anyReadable())
	{
		// A field was found but the configured limits dropped it (e.g. a zero-length limit).
		result.status = ArchiveTextMetadata::Status::NoMetadata;
		result.error = QStringLiteral(
			"The metadata fields found were empty after applying the configured storage limits." );
	}
	else
	{
		result.status = ArchiveTextMetadata::Status::NotFound;
		result.error = archiveAttempted
			? QStringLiteral(
				"No TXT sidecar or readable ZIP/PK3 text metadata was found next to this file." )
			: QStringLiteral(
				"No TXT sidecar was found next to this file, and the file is not a ZIP/PK3 archive." );
	}

	return result;
}


} // namespace LibraryMetadataScan


#endif // LIBRARY_METADATA_SCAN_INCLUDED
