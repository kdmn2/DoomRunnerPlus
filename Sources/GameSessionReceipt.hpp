//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: QtCore-only on-disk play-attribution receipt for a detached game session
//======================================================================================================================
//
// The launcher freezes one play-attribution target per launch and persists it in
// the session directory before the session helper is spawned. The receipt is the
// durable input to completion accounting: if the launcher exits or crashes while
// the engine runs, startup reconciliation can still credit the session exactly
// once (the library de-duplicates by the session UUID).
//
// The document is deliberately minimal and versioned:
//
//     { "schema": 1, "sessionId": "<uuid>", "recordId": "<uuid>" }
//
// `recordId` is omitted when nothing could be resolved (no catalogued target,
// an ambiguous multi-file launch or an opaque custom argument). No executable
// path, argument, working directory, environment variable or other launch
// detail is ever written here; those may contain credentials. The receipt is
// not an instruction to execute anything, only an idempotency key plus a
// library record id.
//
// Writes use QSaveFile with the direct-write fallback disabled, so a reader
// only ever sees a complete old or complete new document. Reads are bounded and
// refuse symlinks, non-regular files and oversized documents; a malformed
// receipt is reported to the caller rather than guessed at.
//
// This header has no Q_OBJECT and no compiled unit, so it can be shared by the
// launcher and its tests without changing DoomRunner.pro.
//
//======================================================================================================================

#ifndef GAME_SESSION_RECEIPT_INCLUDED
#define GAME_SESSION_RECEIPT_INCLUDED

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>
#include <QString>
#include <QUuid>

namespace GameSession {
namespace Receipt {

/// Version of the on-disk attribution receipt layout.
constexpr int attributionSchemaVersion = 1;

/// Name of the attribution receipt inside the session directory.
constexpr const char attributionFileName [] = "attribution.json";

/// Hard upper bound of a receipt document. The real document is a few hundred bytes.
constexpr qint64 maxAttributionDocumentBytes = 16 * 1024;

/// One launch's frozen play-attribution target.
struct Attribution
{
	QString sessionId;  ///< UUID of the launch; the library's idempotency receipt
	QString recordId;   ///< LocalLibrary record to credit, empty when nothing was resolved
};

/// Canonical lower-case UUID without braces, or an empty string when `value` is not a UUID.
inline QString normalizedUuid( const QString & value )
{
	const QUuid uuid = QUuid::fromString( value );
	if (uuid.isNull())
		return {};
	return uuid.toString( QUuid::WithoutBraces ).toLower();
}

/// True when `value` is a syntactically valid UUID.
inline bool isValidUuid( const QString & value )
{
	return !normalizedUuid( value ).isEmpty();
}

/// Serializes one attribution into the receipt layout.
inline QJsonObject toJson( const Attribution & attribution )
{
	QJsonObject obj;
	obj.insert( "schema", attributionSchemaVersion );
	obj.insert( "sessionId", normalizedUuid( attribution.sessionId ) );
	const QString recordId = normalizedUuid( attribution.recordId );
	if (!recordId.isEmpty())
		obj.insert( "recordId", recordId );
	return obj;
}

/// Parses a receipt document. Returns false (and sets *error when non-null) when it is not one.
/**
  * Only the three documented keys are accepted. Any other key means the document is
  * not a receipt this build understands, so it is rejected instead of being trusted.
  */
inline bool fromJson( const QJsonObject & obj, Attribution & attribution, QString * error = nullptr )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	if (obj.value( "schema" ).toInt() != attributionSchemaVersion)
		return fail( QStringLiteral( "the attribution receipt has an unsupported schema version" ) );

	for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
	{
		const QString & key = it.key();
		if (key != QLatin1String( "schema" ) && key != QLatin1String( "sessionId" ) && key != QLatin1String( "recordId" ))
			return fail( QStringLiteral( "the attribution receipt contains an unexpected field \"%1\"" ).arg( key ) );
	}

	const QString sessionId = normalizedUuid( obj.value( "sessionId" ).toString() );
	if (sessionId.isEmpty())
		return fail( QStringLiteral( "the attribution receipt has a missing or invalid session id" ) );

	const QString rawRecordId = obj.value( "recordId" ).toString();
	QString recordId;
	if (!rawRecordId.isEmpty())
	{
		recordId = normalizedUuid( rawRecordId );
		if (recordId.isEmpty())
			return fail( QStringLiteral( "the attribution receipt has an invalid record id" ) );
	}

	attribution.sessionId = sessionId;
	attribution.recordId = recordId;
	return true;
}

/// Path of the receipt inside `sessionDir`.
inline QString pathIn( const QString & sessionDir )
{
	return QDir( sessionDir ).filePath( QString::fromLatin1( attributionFileName ) );
}

/// Writes `attribution` into `sessionDir` atomically (QSaveFile, no direct-write fallback).
inline bool write( const QString & sessionDir, const Attribution & attribution, QString * error = nullptr )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	if (sessionDir.isEmpty())
		return fail( QStringLiteral( "no session directory specified" ) );
	if (!isValidUuid( attribution.sessionId ))
		return fail( QStringLiteral( "the session id is not a valid UUID" ) );
	if (!attribution.recordId.isEmpty() && !isValidUuid( attribution.recordId ))
		return fail( QStringLiteral( "the record id is not a valid UUID" ) );

	QSaveFile file( pathIn( sessionDir ) );
	file.setDirectWriteFallback( false );  // require the atomic temp-file + rename path

	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
		return fail( file.errorString() );

	const QByteArray document = QJsonDocument( toJson( attribution ) ).toJson( QJsonDocument::Indented );
	if (file.write( document ) != document.size() || !file.commit())
		return fail( file.errorString() );

	return true;
}

/// Reads and validates the receipt inside `sessionDir`.
/**
  * Refuses symlinks, non-regular files and documents larger than
  * maxAttributionDocumentBytes. An absent file is an error, not an empty
  * attribution: callers must distinguish "no receipt" from "receipt with no
  * record id".
  */
inline bool read( const QString & sessionDir, Attribution & attribution, QString * error = nullptr )
{
	auto fail = [ error ]( const QString & message )
	{
		if (error)
			*error = message;
		return false;
	};

	if (sessionDir.isEmpty())
		return fail( QStringLiteral( "no session directory specified" ) );

	const QString path = pathIn( sessionDir );
	const QFileInfo info( path );
	if (info.isSymLink())
		return fail( QStringLiteral( "the attribution receipt is a symbolic link: %1" ).arg( path ) );
	if (!info.exists())
		return fail( QStringLiteral( "the attribution receipt is missing: %1" ).arg( path ) );
	if (!info.isFile())
		return fail( QStringLiteral( "the attribution receipt is not a regular file: %1" ).arg( path ) );
	if (info.size() < 0 || info.size() > maxAttributionDocumentBytes)
		return fail( QStringLiteral( "the attribution receipt has an unexpected size: %1" ).arg( path ) );

	QFile file( path );
	if (!file.open( QIODevice::ReadOnly ))
		return fail( file.errorString() );

	const QByteArray document = file.read( maxAttributionDocumentBytes + 1 );
	if (document.size() > maxAttributionDocumentBytes)
		return fail( QStringLiteral( "the attribution receipt is too large: %1" ).arg( path ) );

	QJsonParseError parseError;
	const QJsonDocument json = QJsonDocument::fromJson( document, &parseError );
	if (parseError.error != QJsonParseError::NoError || !json.isObject())
		return fail( QStringLiteral( "the attribution receipt is not a JSON object: %1" ).arg( path ) );

	return fromJson( json.object(), attribution, error );
}

} // namespace Receipt
} // namespace GameSession

#endif // GAME_SESSION_RECEIPT_INCLUDED
