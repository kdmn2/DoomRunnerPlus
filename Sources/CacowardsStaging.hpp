//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      (cacowards browser feature)
// Description: checksum-verified staging and no-replace publication of downloaded archives
//======================================================================================================================

#ifndef CACOWARDS_STAGING_INCLUDED
#define CACOWARDS_STAGING_INCLUDED

// This module is intentionally header-only: the download code and its QtCore
// unit test share the exact same staging/publication primitives, and
// integrating it does not require a change to DoomRunner.pro.

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryFile>

#include <memory>

#ifdef Q_OS_WIN
# include <windows.h>
#elif defined(Q_OS_UNIX)
# include <cerrno>
# include <cstring>
# include <unistd.h>
#endif


namespace CacowardsStaging {


/// Atomically publishes `sourcePath` as `destinationPath` without ever replacing
/// an existing file or symlink at the destination.
/**
  * The source is always a staging file in the destination directory, so linking
  * cannot cross filesystems.  There is deliberately no copy fallback: if the
  * platform or filesystem cannot provide a no-replace primitive, the publication
  * fails safely and the caller keeps the destination untouched.
  */
inline bool publishNoReplace( const QString & sourcePath, const QString & destinationPath, QString & error )
{
#ifdef Q_OS_WIN
	const std::wstring source = QDir::toNativeSeparators( sourcePath ).toStdWString();
	const std::wstring destination = QDir::toNativeSeparators( destinationPath ).toStdWString();

	if (MoveFileExW( source.c_str(), destination.c_str(), 0 ))
		return true;

	const DWORD code = GetLastError();
	if (code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS)
		error = QStringLiteral( "destination already exists" );
	else
		error = QString( "MoveFileExW failed with error %1" ).arg( code );
	return false;

#elif defined(Q_OS_UNIX)
	const QByteArray source = QFile::encodeName( sourcePath );
	const QByteArray destination = QFile::encodeName( destinationPath );

	if (::link( source.constData(), destination.constData() ) != 0)
	{
		const int code = errno;
		if (code == EEXIST)
			error = QStringLiteral( "destination already exists" );
		else
			error = QString( "link() failed: %1" ).arg( QString::fromLocal8Bit( std::strerror( code ) ) );
		return false;
	}

	// The destination now has the complete archive.  Remove the staging link;
	// if this cleanup fails the destination is still correct and the leftover
	// staging file is hidden and self-removing when its owner is destroyed.
	if (::unlink( source.constData() ) != 0)
		QFile::remove( sourcePath );

	return true;

#else
	Q_UNUSED( sourcePath );
	Q_UNUSED( destinationPath );
	error = QStringLiteral( "atomic no-replace publication is not supported on this platform" );
	return false;
#endif
}


/// Describes how a staged archive was or was not committed to its final path.
enum class CommitResult
{
	Published,          ///< The archive was verified and published exactly once.
	VerificationFailed, ///< Size/digest/cap check failed; nothing was published.
	PublishFailed,      ///< The archive was valid but the destination could not be written.
};


/// A staging file in the destination directory that enforces a transfer cap,
/// computes the SHA-256 of the streamed bytes, verifies the exact size/digest,
/// and publishes the archive without ever replacing an existing destination.
/**
  * All work happens on a hidden temporary file next to the destination, so the
  * final path only ever appears complete.  Reusing this class (rather than
  * duplicating its logic in the download tab and in tests) keeps the tested
  * code identical to the shipped publication path.
  */
class StagedArchive
{
 public:

	StagedArchive() = default;
	~StagedArchive() { discard(); }

	StagedArchive( const StagedArchive & ) = delete;
	StagedArchive & operator=( const StagedArchive & ) = delete;

	/// Creates a fresh staging file in the destination directory.
	/** `maxBytes` is the hard cap: a write that would exceed it fails. */
	bool begin( const QString & destinationPath, qint64 maxBytes, QString & error )
	{
		discard();

		if (destinationPath.isEmpty())
		{
			error = QStringLiteral( "no destination path" );
			return false;
		}

		const QString destinationDir = QFileInfo( destinationPath ).absolutePath();
		auto file = std::make_unique< QTemporaryFile >( QDir( destinationDir ).filePath( ".cacowards-XXXXXX.zip" ) );
		file->setAutoRemove( true );
		if (!file->open())
		{
			error = file->errorString();
			return false;
		}

		file_ = std::move( file );
		hash_ = std::make_unique< QCryptographicHash >( QCryptographicHash::Sha256 );
		bytesReceived_ = 0;
		maxBytes_ = maxBytes;
		transferError_.clear();
		return true;
	}

	/// Streams one chunk into the staging file while tallying bytes and SHA-256.
	/** Returns false when the chunk would exceed the cap, when the file write
	  * fails, or after a previous transfer error.  Empty chunks are ignored. */
	bool write( const QByteArray & data )
	{
		if (data.isEmpty() || !file_ || !hash_)
			return true;
		if (!transferError_.isEmpty())
			return false;

		const qint64 remaining = maxBytes_ - bytesReceived_;
		if (remaining <= 0 || qint64( data.size() ) > remaining)
		{
			transferError_ = QString( "download exceeds the allowed size (%1 bytes)" )
				.arg( maxBytes_ );
			return false;
		}

		if (file_->write( data ) != data.size())
		{
			transferError_ = QString( "could not write the staging file \"%1\": %2" )
				.arg( file_->fileName(), file_->errorString() );
			return false;
		}

		hash_->addData( data );
		bytesReceived_ += data.size();
		return true;
	}

	/// Verifies the exact byte count and SHA-256 recorded for the stream.
	bool verifyExact( const QString & filePath, qint64 expectedSize,
	                  const QByteArray & expectedSha256, QString & error ) const
	{
		if (bytesReceived_ != expectedSize)
		{
			error = QString( "size mismatch for \"%1\": expected %2 bytes, got %3" )
				.arg( filePath ).arg( expectedSize ).arg( bytesReceived_ );
			return false;
		}

		const QByteArray actualSha = sha256();
		if (actualSha != expectedSha256)
		{
			error = QString( "SHA-256 mismatch for \"%1\": expected %2, got %3" )
				.arg( filePath,
					QString::fromLatin1( expectedSha256.toHex() ),
					QString::fromLatin1( actualSha.toHex() ) );
			return false;
		}

		return true;
	}

	/// Verifies against a pinned reference and publishes; never leaves a partial
	/// or replaced destination behind.
	CommitResult commit( qint64 expectedSize, const QByteArray & expectedSha256,
	                     const QString & destinationPath, QString & error )
	{
		if (!transferError_.isEmpty())
		{
			error = transferError_;
			discard();
			return CommitResult::VerificationFailed;
		}

		if (!verifyExact( destinationPath, expectedSize, expectedSha256, error ))
		{
			discard();
			return CommitResult::VerificationFailed;
		}

		const QString publishError = publish( destinationPath );
		if (!publishError.isEmpty())
		{
			error = publishError;
			return CommitResult::PublishFailed;
		}

		return CommitResult::Published;
	}

	/// Publishes an entry that has no pinned reference (legacy path), rejecting
	/// an empty transfer or one that already failed locally.
	CommitResult commitUnverified( const QString & destinationPath, QString & error )
	{
		if (!transferError_.isEmpty())
		{
			error = transferError_;
			discard();
			return CommitResult::VerificationFailed;
		}

		if (bytesReceived_ <= 0)
		{
			error = QStringLiteral( "downloaded file is empty" );
			discard();
			return CommitResult::VerificationFailed;
		}

		const QString publishError = publish( destinationPath );
		if (!publishError.isEmpty())
		{
			error = publishError;
			return CommitResult::PublishFailed;
		}

		return CommitResult::Published;
	}

	/// Flushes and atomically publishes the staging file, then releases it.
	/** Returns an empty string on success, or a human-readable error.  The
	  * staging file is removed in every outcome. */
	QString publish( const QString & destinationPath )
	{
		if (!file_)
			return QStringLiteral( "no staging file" );

		const QString stagingPath = file_->fileName();
		if (!file_->flush())
		{
			const QString error = file_->errorString();
			discard();
			return QString( "could not flush the staging file: %1" ).arg( error );
		}

		// Close before publishing, but keep the QTemporaryFile alive so a failed
		// publication still removes the staging file via its auto-remove flag.
		file_->close();

		// Friendly early failure; the no-replace primitive below is the actual race-safe gate.
		if (QFileInfo::exists( destinationPath ))
		{
			discard();
			return QString( "refusing to replace the existing file \"%1\"" ).arg( destinationPath );
		}

		QString error;
		if (!publishNoReplace( stagingPath, destinationPath, error ))
		{
			discard();
			return QString( "could not publish the archive to \"%1\": %2" )
				.arg( destinationPath, error );
		}

		discard();  // the staging path is already gone; just release the object
		return QString();
	}

	/// Returns the staging path, materializing it if the platform created an
	/// unnamed temporary file (Linux O_TMPFILE) and no path exists yet.
	/** This is diagnostic/test support; publish() materializes the path itself
	  * when it needs it.  It does not change the transfer or its integrity
	  * checks, and an empty string simply means no staging file is active. */
	QString stagingPath() const
	{
		return file_ ? file_->fileName() : QString();
	}

	/// Closes and deletes the staging file, if any.  Idempotent.
	void discard()
	{
		if (file_)
		{
			file_->close();
			file_.reset();  // auto-remove is on, so a partial staging file is deleted
		}
		hash_.reset();
	}

	bool isOpen() const { return file_ != nullptr; }
	qint64 bytesReceived() const { return bytesReceived_; }
	qint64 maxBytes() const { return maxBytes_; }
	QString transferError() const { return transferError_; }

	/// SHA-256 of the bytes streamed so far (empty when no hash is active).
	QByteArray sha256() const { return hash_ ? hash_->result() : QByteArray(); }


 private:

	std::unique_ptr< QTemporaryFile > file_;
	std::unique_ptr< QCryptographicHash > hash_;
	qint64 bytesReceived_ = 0;
	qint64 maxBytes_ = 0;
	QString transferError_;
};


} // namespace CacowardsStaging


#endif // CACOWARDS_STAGING_INCLUDED