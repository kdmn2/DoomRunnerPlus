//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Author:      Jan Broz (Youda008)
// Description: extraction of embedded TITLEPIC artwork from WAD and PK3/ZIP archives
//======================================================================================================================

#ifndef TITLE_ARTWORK_INCLUDED
#define TITLE_ARTWORK_INCLUDED

#include <QByteArray>
#include <QFile>
#include <QImage>
#include <QString>

#include <minizip/unzip.h>

#include <cstring>

namespace doom {

/// Extracts embedded title artwork from a WAD or PK3/ZIP archive.
/** The WAD container is tried first, then the ZIP/PK3 container. Only PNG data is accepted.
  * Classic paletted Doom patches, JPEG, BMP and any other image formats are intentionally not
  * decoded. Returns a null QImage when the artwork is absent, the archive is malformed, or the
  * image exceeds the safety limits below.
  *
  * Everything is read in place; nothing is ever extracted to disk. All offsets, sizes, member
  * counts and image dimensions are validated before any allocation or decode attempt. */
inline QImage extractTitleArtwork( const QString & archivePath );

namespace titleArtworkDetail {

/// Maximum size of a single artwork lump or archive member that will be buffered.
constexpr qint64 MaxArtworkBytes = 32LL * 1024 * 1024;
/// Maximum number of lumps accepted in a WAD directory.
constexpr quint32 MaxWadLumps = 65536;
/// Maximum number of archive members visited in a ZIP.
constexpr int MaxZipEntries = 100000;
/// Maximum width or height of an accepted PNG.
constexpr quint32 MaxImageDimension = 8192;
/// Maximum number of pixels of an accepted PNG (bounds the decoded allocation).
constexpr quint64 MaxImagePixels = 16ULL * 1024 * 1024;

inline quint32 readLittleEndian32( const uchar * data )
{
	return quint32( data[0] )
		| (quint32( data[1] ) << 8)
		| (quint32( data[2] ) << 16)
		| (quint32( data[3] ) << 24);
}

inline quint32 readBigEndian32( const uchar * data )
{
	return (quint32( data[0] ) << 24)
		| (quint32( data[1] ) << 16)
		| (quint32( data[2] ) << 8)
		| quint32( data[3] );
}

/// Checks the PNG signature and the IHDR chunk before QImage is allowed to allocate anything.
inline bool isAcceptablePngHeader( const QByteArray & data )
{
	static const uchar signature [8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };

	// signature + IHDR length + IHDR type + 13 bytes of IHDR payload
	if (data.size() < 29)
		return false;

	const uchar * bytes = reinterpret_cast< const uchar * >( data.constData() );
	if (memcmp( bytes, signature, sizeof(signature) ) != 0)
		return false;
	if (readBigEndian32( bytes + 8 ) != 13)  // IHDR payload must be exactly 13 bytes
		return false;
	if (memcmp( bytes + 12, "IHDR", 4 ) != 0)
		return false;

	const quint32 width = readBigEndian32( bytes + 16 );
	const quint32 height = readBigEndian32( bytes + 20 );
	if (width == 0 || height == 0)
		return false;
	if (width > MaxImageDimension || height > MaxImageDimension)
		return false;
	if (quint64( width ) * quint64( height ) > MaxImagePixels)
		return false;

	const uchar compressionMethod = bytes[ 26 ];
	const uchar filterMethod = bytes[ 27 ];
	const uchar interlaceMethod = bytes[ 28 ];
	if (compressionMethod != 0 || filterMethod != 0 || interlaceMethod > 1)
		return false;

	return true;
}

inline QImage decodePng( const QByteArray & data )
{
	if (data.isEmpty() || data.size() > MaxArtworkBytes)
		return QImage();
	if (!isAcceptablePngHeader( data ))
		return QImage();

	// Force the PNG decoder even if the data somehow contains another image format.
	QImage image = QImage::fromData( data, "PNG" );
	if (image.isNull() || image.width() <= 0 || image.height() <= 0)
		return QImage();
	if (quint64( image.width() ) * quint64( image.height() ) > MaxImagePixels)
		return QImage();

	return image;
}

/// Case-insensitive match for the 8-byte "TITLEPIC" WAD lump name.
inline bool isTitlePicLump( const uchar * name )
{
	static const char expected [8] = { 'T', 'I', 'T', 'L', 'E', 'P', 'I', 'C' };
	for (int i = 0; i < 8; ++i)
	{
		uchar c = name[ i ];
		if (c >= 'a' && c <= 'z')
			c = uchar( c - 'a' + 'A' );
		if (c != uchar( expected[ i ] ))
			return false;
	}
	return true;
}

inline QImage extractFromWad( const QString & archivePath )
{
	QFile file( archivePath );
	if (!file.open( QIODevice::ReadOnly ))
		return QImage();

	const qint64 fileSize = file.size();
	if (fileSize < 12)
		return QImage();

	QByteArray header = file.read( 12 );
	if (header.size() != 12)
		return QImage();

	const uchar * headerBytes = reinterpret_cast< const uchar * >( header.constData() );
	if (memcmp( headerBytes, "IWAD", 4 ) != 0 && memcmp( headerBytes, "PWAD", 4 ) != 0)
		return QImage();

	const quint32 numLumps = readLittleEndian32( headerBytes + 4 );
	const quint32 directoryOffset = readLittleEndian32( headerBytes + 8 );

	if (numLumps == 0 || numLumps > MaxWadLumps)
		return QImage();

	const quint64 directorySize = quint64( numLumps ) * 16;
	// Wide arithmetic: both fields are 32-bit and must not be allowed to wrap.
	if (quint64( directoryOffset ) + directorySize > quint64( fileSize ))
		return QImage();

	if (!file.seek( qint64( directoryOffset ) ))
		return QImage();

	QByteArray directory = file.read( qint64( directorySize ) );
	if (quint64( directory.size() ) != directorySize)
		return QImage();

	const uchar * entries = reinterpret_cast< const uchar * >( directory.constData() );

	// Last matching lump wins, mirroring the usual WAD override semantics.
	qint64 titleEntry = -1;
	for (quint32 i = 0; i < numLumps; ++i)
	{
		const uchar * entry = entries + qsizetype( i ) * 16;
		if (isTitlePicLump( entry + 8 ))
			titleEntry = qint64( i );
	}
	if (titleEntry < 0)
		return QImage();

	const uchar * entry = entries + qsizetype( titleEntry ) * 16;
	const quint64 dataOffset = readLittleEndian32( entry );
	const quint64 dataSize = readLittleEndian32( entry + 4 );

	if (dataSize == 0 || dataSize > quint64( MaxArtworkBytes ))
		return QImage();
	if (dataOffset + dataSize > quint64( fileSize ))
		return QImage();

	if (!file.seek( qint64( dataOffset ) ))
		return QImage();

	QByteArray data = file.read( qint64( dataSize ) );
	if (quint64( data.size() ) != dataSize)
		return QImage();

	return decodePng( data );
}

/// Small RAII wrapper so the ZIP handle is always closed on every return path.
struct ZipHandle
{
	unzFile file = nullptr;

	ZipHandle() = default;
	ZipHandle( const ZipHandle & ) = delete;
	ZipHandle & operator=( const ZipHandle & ) = delete;

	~ZipHandle()
	{
		if (file)
			unzClose( file );
	}
};

/// Matches TITLEPIC.png (or an extensionless TITLEPIC) in any archive directory.
inline bool isTitlePicEntry( const char * name, quint64 nameLength )
{
	QString path = QString::fromUtf8( name, int( nameLength ) );
	path.replace( '\\', '/' );
	const QString baseName = path.section( '/', -1 );

	return baseName.compare( QStringLiteral("TITLEPIC.png"), Qt::CaseInsensitive ) == 0
		|| baseName.compare( QStringLiteral("TITLEPIC"), Qt::CaseInsensitive ) == 0;
}

inline QImage extractFromZip( const QString & archivePath )
{
	ZipHandle zip;
	zip.file = unzOpen64( archivePath.toUtf8().constData() );
	if (!zip.file)
		return QImage();

	if (unzGoToFirstFile( zip.file ) != UNZ_OK)
		return QImage();

	int visitedEntries = 0;
	do
	{
		if (++visitedEntries > MaxZipEntries)
			return QImage();

		unz_file_info64 fileInfo;
		char nameBuffer [1024];
		if (unzGetCurrentFileInfo64( zip.file, &fileInfo, nameBuffer, sizeof(nameBuffer),
		                             nullptr, 0, nullptr, 0 ) != UNZ_OK)
			return QImage();

		// A truncated name could match by accident, so skip it.
		if (fileInfo.size_filename >= sizeof(nameBuffer))
			continue;
		if (fileInfo.flag & 1)  // encrypted member
			continue;
		if (!isTitlePicEntry( nameBuffer, fileInfo.size_filename ))
			continue;
		if (fileInfo.uncompressed_size == 0
			|| fileInfo.uncompressed_size > quint64( MaxArtworkBytes ))
			continue;
		if (fileInfo.compressed_size > quint64( MaxArtworkBytes ))
			continue;

		if (unzOpenCurrentFile( zip.file ) != UNZ_OK)
			continue;

		QByteArray data;
		data.resize( int( fileInfo.uncompressed_size ) );
		int totalRead = 0;
		bool readOk = true;
		while (totalRead < data.size())
		{
			const int bytesRead = unzReadCurrentFile( zip.file, data.data() + totalRead,
			                                          unsigned( data.size() - totalRead ) );
			if (bytesRead <= 0)
			{
				readOk = false;
				break;
			}
			totalRead += bytesRead;
		}
		unzCloseCurrentFile( zip.file );

		if (!readOk || totalRead != data.size())
			continue;

		QImage image = decodePng( data );
		if (!image.isNull())
			return image;
	}
	while (unzGoToNextFile( zip.file ) == UNZ_OK);

	return QImage();
}

} // namespace titleArtworkDetail

inline QImage extractTitleArtwork( const QString & archivePath )
{
	if (archivePath.isEmpty())
		return QImage();

	QImage image = titleArtworkDetail::extractFromWad( archivePath );
	if (!image.isNull())
		return image;

	return titleArtworkDetail::extractFromZip( archivePath );
}

} // namespace doom

#endif // TITLE_ARTWORK_INCLUDED
