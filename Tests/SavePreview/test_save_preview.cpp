//======================================================================================================================
// Project: DoomRunner
//----------------------------------------------------------------------------------------------------------------------
// Description: QtCore-only tests for Sources/Utils/ZDoomSavePreview.hpp
//
// Build and run:
//   ./Tests/SavePreview/run_tests.sh
//
// Every fixture is synthesized here: no save files, images or archives are
// copied from a user directory or downloaded.  The test creates real ZIP
// archives with minizip and real PNGs with zlib, then mutates them to cover
// malformed/oversized/truncated inputs.
//======================================================================================================================

#include "Utils/ZDoomSavePreview.hpp"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <minizip/zip.h>
#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int failures = 0;

#define CHECK( condition ) \
	do \
	{ \
		if (!(condition)) \
		{ \
			std::fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
			++failures; \
		} \
	} while (false)

#define CHECK_STATUS( actual, expected ) \
	do \
	{ \
		const ReadStatus actualStatus_ = (actual); \
		const ReadStatus expectedStatus_ = (expected); \
		if (actualStatus_ != expectedStatus_) \
		{ \
			std::fprintf( stderr, "FAIL %s:%d: status %s, expected %s\n", \
			              __FILE__, __LINE__, statusName( actualStatus_ ), statusName( expectedStatus_ ) ); \
			++failures; \
		} \
	} while (false)

const char * statusName( ReadStatus status )
{
	switch (status)
	{
		case ReadStatus::Success:       return "Success";
		case ReadStatus::NotSupported:  return "NotSupported";
		case ReadStatus::NotFound:      return "NotFound";
		case ReadStatus::CantOpen:      return "CantOpen";
		case ReadStatus::FailedToRead:  return "FailedToRead";
		case ReadStatus::InvalidFormat: return "InvalidFormat";
		case ReadStatus::InfoNotPresent:return "InfoNotPresent";
		case ReadStatus::Uninitialized: return "Uninitialized";
	}
	return "?";
}

//----------------------------------------------------------------------------------------------------------------------
// byte helpers

bool writeBytes( const QString & path, const QByteArray & bytes )
{
	QFile file( path );
	if (!file.open( QIODevice::WriteOnly | QIODevice::Truncate ))
		return false;
	return file.write( bytes ) == bytes.size();
}

QByteArray readBytes( const QString & path )
{
	QFile file( path );
	if (!file.open( QIODevice::ReadOnly ))
		return {};
	return file.readAll();
}

QByteArray bigEndian32( quint32 value )
{
	QByteArray bytes( 4, '\0' );
	bytes[0] = char( ( value >> 24 ) & 0xFF );
	bytes[1] = char( ( value >> 16 ) & 0xFF );
	bytes[2] = char( ( value >> 8 ) & 0xFF );
	bytes[3] = char( value & 0xFF );
	return bytes;
}

quint16 readLittleEndian16( const char * data )
{
	const auto * bytes = reinterpret_cast< const unsigned char * >( data );
	return quint16( bytes[0] ) | ( quint16( bytes[1] ) << 8 );
}

quint32 readLittleEndian32( const char * data )
{
	const auto * bytes = reinterpret_cast< const unsigned char * >( data );
	return quint32( bytes[0] )
	     | ( quint32( bytes[1] ) << 8 )
	     | ( quint32( bytes[2] ) << 16 )
	     | ( quint32( bytes[3] ) << 24 );
}

void writeLittleEndian32( QByteArray & bytes, int offset, quint32 value )
{
	bytes[offset + 0] = char( value & 0xFF );
	bytes[offset + 1] = char( ( value >> 8 ) & 0xFF );
	bytes[offset + 2] = char( ( value >> 16 ) & 0xFF );
	bytes[offset + 3] = char( ( value >> 24 ) & 0xFF );
}

//----------------------------------------------------------------------------------------------------------------------
// ZIP fixture helpers

struct ZipEntry
{
	QByteArray name;
	QByteArray data;
	bool store = true;   // store keeps the payload directly addressable for corruption tests
};

bool createZip( const QString & path, const std::vector< ZipEntry > & entries )
{
	zipFile zip = zipOpen( path.toUtf8().constData(), APPEND_STATUS_CREATE );
	if (!zip)
		return false;

	for (const ZipEntry & entry : entries)
	{
		const int method = entry.store ? 0 : Z_DEFLATED;
		if (zipOpenNewFileInZip( zip, entry.name.constData(), nullptr,
		                         nullptr, 0, nullptr, 0, nullptr,
		                         method, Z_DEFAULT_COMPRESSION ) != ZIP_OK)
		{
			zipClose( zip, nullptr );
			return false;
		}

		if (!entry.data.isEmpty()
		    && zipWriteInFileInZip( zip, entry.data.constData(), static_cast< unsigned >( entry.data.size() ) ) != ZIP_OK)
		{
			zipCloseFileInZip( zip );
			zipClose( zip, nullptr );
			return false;
		}

		if (zipCloseFileInZip( zip ) != ZIP_OK)
		{
			zipClose( zip, nullptr );
			return false;
		}
	}

	return zipClose( zip, nullptr ) == ZIP_OK;
}

QString writeSave( const QTemporaryDir & dir, const std::vector< ZipEntry > & entries )
{
	const QString path = dir.filePath( QStringLiteral("save.zds") );
	CHECK( createZip( path, entries ) );
	return path;
}

/// Flips one byte of the first entry's stored payload.  The ZIP structure stays
/// intact, so the reader reaches the member and minizip reports a CRC error.
bool corruptFirstEntryPayload( const QString & path )
{
	QByteArray bytes = readBytes( path );
	if (bytes.size() < 30 || readLittleEndian32( bytes.constData() ) != 0x04034b50)
		return false;

	const quint16 nameLength = readLittleEndian16( bytes.constData() + 26 );
	const quint16 extraLength = readLittleEndian16( bytes.constData() + 28 );
	const int dataOffset = 30 + int( nameLength ) + int( extraLength );
	if (dataOffset >= bytes.size())
		return false;

	bytes[dataOffset] = char( bytes[dataOffset] ^ 0x5A );
	return writeBytes( path, bytes );
}

/// Overwrites the first entry's declared compressed size in both the local and
/// central headers.  The reader must reject it before decompressing.
bool patchFirstEntryCompressedSize( const QString & path, quint32 fakeSize )
{
	QByteArray bytes = readBytes( path );
	if (bytes.size() < 30 || readLittleEndian32( bytes.constData() ) != 0x04034b50)
		return false;

	writeLittleEndian32( bytes, 18, fakeSize );

	const QByteArray eocdSignature( "\x50\x4b\x05\x06", 4 );
	const int eocd = bytes.lastIndexOf( eocdSignature );
	if (eocd < 0 || eocd + 22 > bytes.size())
		return false;

	const quint32 centralOffset = readLittleEndian32( bytes.constData() + eocd + 16 );
	if (centralOffset + 46 > static_cast< quint32 >( bytes.size() ))
		return false;
	if (readLittleEndian32( bytes.constData() + int( centralOffset ) ) != 0x02014b50)
		return false;

	writeLittleEndian32( bytes, int( centralOffset ) + 20, fakeSize );
	return writeBytes( path, bytes );
}

/// Overwrites the first entry's declared uncompressed size in both headers.
/// The payload itself is left intact, so the reader must notice the short read.
bool patchFirstEntryUncompressedSize( const QString & path, quint32 fakeSize )
{
	QByteArray bytes = readBytes( path );
	if (bytes.size() < 30 || readLittleEndian32( bytes.constData() ) != 0x04034b50)
		return false;

	writeLittleEndian32( bytes, 22, fakeSize );

	const QByteArray eocdSignature( "\x50\x4b\x05\x06", 4 );
	const int eocd = bytes.lastIndexOf( eocdSignature );
	if (eocd < 0 || eocd + 22 > bytes.size())
		return false;

	const quint32 centralOffset = readLittleEndian32( bytes.constData() + eocd + 16 );
	if (centralOffset + 46 > static_cast< quint32 >( bytes.size() ))
		return false;
	if (readLittleEndian32( bytes.constData() + int( centralOffset ) ) != 0x02014b50)
		return false;

	writeLittleEndian32( bytes, int( centralOffset ) + 24, fakeSize );
	return writeBytes( path, bytes );
}

//----------------------------------------------------------------------------------------------------------------------
// PNG fixture helpers

void appendPngChunk( QByteArray & png, const char * type, const QByteArray & data )
{
	png.append( bigEndian32( static_cast< quint32 >( data.size() ) ) );
	const int typeOffset = png.size();
	png.append( type, 4 );
	png.append( data );

	uLong crc = crc32( 0L, Z_NULL, 0 );
	crc = crc32( crc, reinterpret_cast< const Bytef * >( png.constData() + typeOffset ),
	             static_cast< uInt >( 4 + data.size() ) );
	png.append( bigEndian32( static_cast< quint32 >( crc ) ) );
}

/// Builds a genuinely decodable RGBA PNG with the requested dimensions.
QByteArray makeValidPng( int width, int height )
{
	QByteArray png;
	png.append( "\x89PNG\r\n\x1a\n", 8 );

	QByteArray ihdr;
	ihdr.append( bigEndian32( static_cast< quint32 >( width ) ) );
	ihdr.append( bigEndian32( static_cast< quint32 >( height ) ) );
	ihdr.append( char( 8 ) );   // bit depth
	ihdr.append( char( 6 ) );   // colour type: RGBA
	ihdr.append( char( 0 ) );   // compression
	ihdr.append( char( 0 ) );   // filter
	ihdr.append( char( 0 ) );   // interlace
	appendPngChunk( png, "IHDR", ihdr );

	QByteArray raw;
	raw.reserve( height * ( 1 + width * 4 ) );
	for (int y = 0; y < height; ++y)
	{
		raw.append( char( 0 ) );   // filter: none
		for (int x = 0; x < width; ++x)
		{
			raw.append( char( 0x20 + ( x & 0x3F ) ) );
			raw.append( char( 0x40 + ( y & 0x3F ) ) );
			raw.append( char( 0x80 ) );
			raw.append( char( 0xFF ) );
		}
	}

	uLongf compressedSize = compressBound( static_cast< uLong >( raw.size() ) );
	QByteArray compressed( int( compressedSize ), '\0' );
	const int result = compress2( reinterpret_cast< Bytef * >( compressed.data() ), &compressedSize,
	                              reinterpret_cast< const Bytef * >( raw.constData() ),
	                              static_cast< uLong >( raw.size() ), Z_BEST_COMPRESSION );
	if (result != Z_OK)
		return {};
	compressed.resize( int( compressedSize ) );
	appendPngChunk( png, "IDAT", compressed );
	appendPngChunk( png, "IEND", QByteArray() );

	return png;
}

/// Builds a PNG-shaped file without real pixel data, for dimension/signature
/// tests where the reader must reject it before any decoder sees it.
QByteArray makePngEnvelope( int width, int height,
                            bool validSignature = true,
                            bool validIhdrType = true,
                            bool includeIend = true )
{
	QByteArray png;
	png.append( validSignature ? QByteArray( "\x89PNG\r\n\x1a\n", 8 )
	                           : QByteArray( "NOTPNG!!", 8 ) );

	QByteArray ihdr;
	ihdr.append( bigEndian32( static_cast< quint32 >( width ) ) );
	ihdr.append( bigEndian32( static_cast< quint32 >( height ) ) );
	ihdr.append( char( 8 ) );
	ihdr.append( char( 6 ) );
	ihdr.append( char( 0 ) );
	ihdr.append( char( 0 ) );
	ihdr.append( char( 0 ) );
	appendPngChunk( png, validIhdrType ? "IHDR" : "JUNK", ihdr );

	if (includeIend)
		appendPngChunk( png, "IEND", QByteArray() );

	return png;
}

QByteArray metadata( const char * title, const char * map = nullptr, const char * engine = nullptr )
{
	QByteArray json = "{";
	bool first = true;
	auto add = [ & ]( const char * key, const char * value )
	{
		if (!value)
			return;
		if (!first)
			json.append( ',' );
		json.append( '"' );
		json.append( key );
		json.append( "\":\"" );
		json.append( value );
		json.append( '"' );
		first = false;
	};
	add( "Title", title );
	add( "Current Map", map );
	add( "Engine", engine );
	json.append( '}' );
	return json;
}

//----------------------------------------------------------------------------------------------------------------------
// tests

void testValidMetadataAndImage()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray png = makeValidPng( 64, 48 );
	CHECK( !png.isEmpty() );

	const QString path = writeSave( dir, {
		{ "info.json", metadata( "My Save", "MAP01", "GZDoom" ) },
		{ "savepic.png", png },
	} );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("My Save") );
	CHECK( preview.metadata.map == QStringLiteral("MAP01") );
	CHECK( preview.metadata.engine == QStringLiteral("GZDoom") );
	CHECK( preview.hasImage );
	CHECK( preview.png == png );
	CHECK( preview.pngWidth == 64 );
	CHECK( preview.pngHeight == 48 );
	CHECK( doom::zdoomSaveDisplayTitle( preview, path ) == QStringLiteral("My Save") );
}

void testDeflatedEntries()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// Real .zds archives use deflate; make sure the normal compressed path
	// works, not only the stored fixtures used by the corruption tests.
	const QByteArray png = makeValidPng( 16, 16 );
	const QString path = writeSave( dir, {
		{ "info.json", metadata( "Deflated Save", "MAP07", "VKDoom" ), false },
		{ "savepic.png", png, false },
	} );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Deflated Save") );
	CHECK( preview.metadata.map == QStringLiteral("MAP07") );
	CHECK( preview.metadata.engine == QStringLiteral("VKDoom") );
	CHECK( preview.hasImage );
	CHECK( preview.png == png );
}

void testUtf8Bom()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray json = QByteArray( "\xEF\xBB\xBF" ) + metadata( "BOM Save" );
	const QString path = writeSave( dir, { { "info.json", json } } );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("BOM Save") );
}

void testAbsentOptionalFields()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// Only Title: map/engine stay empty and metadata is still usable.
	QString path = writeSave( dir, { { "info.json", QByteArray( "{\"Title\":\"Only Title\"}" ) } } );
	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Only Title") );
	CHECK( preview.metadata.map.isEmpty() );
	CHECK( preview.metadata.engine.isEmpty() );
	CHECK( !preview.hasImage );

	// Wrong type for the preferred key falls back to the next key.
	path = writeSave( dir, { { "info.json", QByteArray( "{\"Title\":42,\"Description\":\"Fallback\"}" ) } } );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Fallback") );

	// Empty preferred key also falls through.
	path = writeSave( dir, { { "info.json", QByteArray( "{\"Title\":\"\",\"Description\":\"Fallback 2\"}" ) } } );
	preview = doom::readZDoomSavePreview( path );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Fallback 2") );

	// An empty JSON object is still a valid metadata document; all individual
	// fields are simply absent.
	path = writeSave( dir, { { "info.json", QByteArray( "{}" ) } } );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title.isEmpty() );
	CHECK( preview.metadata.map.isEmpty() );
	CHECK( preview.metadata.engine.isEmpty() );
	CHECK( !preview.hasImage );

	// Case-insensitive key lookup.
	path = writeSave( dir, { { "info.json",
		QByteArray( "{\"title\":\"lower\",\"CURRENT MAP\":\"MAP03\",\"software\":\"ZDoom\"}" ) } } );
	preview = doom::readZDoomSavePreview( path );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("lower") );
	CHECK( preview.metadata.map == QStringLiteral("MAP03") );
	CHECK( preview.metadata.engine == QStringLiteral("ZDoom") );
}

void testImageWithoutMetadata()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray png = makeValidPng( 2, 2 );
	const QString path = writeSave( dir, { { "savepic.png", png } } );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( !preview.hasMetadata );
	CHECK( preview.hasImage );
	CHECK( preview.png == png );
	CHECK( preview.pngWidth == 2 );
	CHECK( preview.pngHeight == 2 );
}

void testMetadataWithoutImage()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString path = writeSave( dir, { { "info.json", metadata( "No Pic" ) } } );
	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( !preview.hasImage );
	CHECK( preview.png.isEmpty() );
}

void testMalformedJsonKeepsImage()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray png = makeValidPng( 4, 4 );

	// Truncated JSON.
	QString path = writeSave( dir, {
		{ "info.json", QByteArray( "{\"Title\":\"broken\"" ) },
		{ "savepic.png", png },
	} );
	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( !preview.hasMetadata );
	CHECK( preview.hasImage );
	CHECK( preview.png == png );

	// Valid JSON, but not an object.
	path = writeSave( dir, {
		{ "info.json", QByteArray( "[1,2,3]" ) },
		{ "savepic.png", png },
	} );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( !preview.hasMetadata );
	CHECK( preview.hasImage );

	// Valid object with only unknown/invalid fields still counts as metadata,
	// but the image is unaffected.
	path = writeSave( dir, {
		{ "info.json", QByteArray( "{\"Unknown\":true,\"Title\":false}" ) },
		{ "savepic.png", png },
	} );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title.isEmpty() );
	CHECK( preview.hasImage );
}

void testMalformedPngKeepsMetadata()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// Bad signature.
	QString path = writeSave( dir, {
		{ "info.json", metadata( "Metadata Survives" ) },
		{ "savepic.png", makePngEnvelope( 1, 1, false, true, true ) },
	} );
	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Metadata Survives") );
	CHECK( !preview.hasImage );

	// Valid PNG signature but the first chunk is not IHDR.
	path = writeSave( dir, {
		{ "info.json", metadata( "Metadata Survives" ) },
		{ "savepic.png", makePngEnvelope( 1, 1, true, false, true ) },
	} );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( !preview.hasImage );

	// Header-only/truncated PNG (no IEND).
	path = writeSave( dir, {
		{ "info.json", metadata( "Metadata Survives" ) },
		{ "savepic.png", makePngEnvelope( 1, 1, true, true, false ) },
	} );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( !preview.hasImage );
}

void testMalformedZip()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	QString path = dir.filePath( QStringLiteral("not-a-zip.zds") );
	CHECK( writeBytes( path, QByteArray( "this is not a zip archive" ) ) );

	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::CantOpen );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );

	// A valid archive truncated before its central directory.
	const QString goodPath = writeSave( dir, {
		{ "info.json", metadata( "Truncated" ) },
		{ "savepic.png", makeValidPng( 2, 2 ) },
	} );
	const QByteArray goodBytes = readBytes( goodPath );
	CHECK( !goodBytes.isEmpty() );
	path = dir.filePath( QStringLiteral("truncated.zds") );
	CHECK( writeBytes( path, goodBytes.left( goodBytes.size() / 2 ) ) );

	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::CantOpen );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );
}

void testArchiveEntryCap()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	std::vector< ZipEntry > entries;
	entries.reserve( doom::save_preview_limits::MaxArchiveEntries + 1 );
	for (quint64 i = 0; i <= doom::save_preview_limits::MaxArchiveEntries; ++i)
	{
		ZipEntry entry;
		entry.name = QByteArray( "entry-" ) + QByteArray::number( static_cast< qulonglong >( i ) );
		entries.push_back( entry );
	}

	const QString path = writeSave( dir, entries );
	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InvalidFormat );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );
}

void testOversizedInfoJson()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray oversized( int( doom::save_preview_limits::MaxInfoJsonBytes ) + 1, ' ' );

	// Oversized metadata alone: rejected as an invalid archive.
	QString path = writeSave( dir, { { "info.json", oversized } } );
	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InvalidFormat );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );

	// Oversized metadata must not hide a valid image.
	const QByteArray png = makeValidPng( 3, 3 );
	path = writeSave( dir, {
		{ "info.json", oversized },
		{ "savepic.png", png },
	} );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( !preview.hasMetadata );
	CHECK( preview.hasImage );
	CHECK( preview.png == png );
}

void testOversizedPng()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray oversized( int( doom::save_preview_limits::MaxPngBytes ) + 1, '\0' );

	// Oversized image alone: rejected as an invalid archive.
	QString path = writeSave( dir, { { "savepic.png", oversized } } );
	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InvalidFormat );
	CHECK( !preview.hasImage );

	// Oversized image must not hide valid metadata.
	path = writeSave( dir, {
		{ "info.json", metadata( "Metadata Survives" ) },
		{ "savepic.png", oversized },
	} );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Metadata Survives") );
	CHECK( !preview.hasImage );
}

void testOversizedCompressedSize()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString path = writeSave( dir, { { "info.json", metadata( "Compressed Cap" ) } } );
	CHECK( patchFirstEntryCompressedSize( path, 0xFFFFFFFFu ) );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InvalidFormat );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );
}

void testClaimedDimensions()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// One dimension over the cap.
	QString path = writeSave( dir, { { "savepic.png", makePngEnvelope( doom::save_preview_limits::MaxPngDimension + 1, 1 ) } } );
	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InfoNotPresent );
	CHECK( !preview.hasImage );

	// Both dimensions within the per-axis cap, but over the pixel budget.
	path = writeSave( dir, { { "savepic.png", makePngEnvelope( doom::save_preview_limits::MaxPngDimension,
	                                                           doom::save_preview_limits::MaxPngDimension ) } } );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InfoNotPresent );
	CHECK( !preview.hasImage );

	// Exactly at the per-axis cap with a tiny pixel count is accepted when the
	// PNG itself is valid.
	const QByteArray wide = makeValidPng( doom::save_preview_limits::MaxPngDimension, 1 );
	CHECK( !wide.isEmpty() );
	path = writeSave( dir, { { "savepic.png", wide } } );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasImage );
	CHECK( preview.pngWidth == doom::save_preview_limits::MaxPngDimension );
	CHECK( preview.pngHeight == 1 );
}

void testCorruptMemberData()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// A corrupt member on its own is a read failure.
	QString path = writeSave( dir, { { "info.json", metadata( "Will Be Corrupted" ) } } );
	CHECK( corruptFirstEntryPayload( path ) );

	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::FailedToRead );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );

	// A corrupt info.json must not hide a valid image.
	const QByteArray png = makeValidPng( 2, 2 );
	path = writeSave( dir, {
		{ "info.json", metadata( "Will Be Corrupted" ) },
		{ "savepic.png", png },
	} );
	CHECK( corruptFirstEntryPayload( path ) );   // first entry is info.json
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( !preview.hasMetadata );
	CHECK( preview.hasImage );
	CHECK( preview.png == png );

	// A corrupt savepic.png must not hide valid metadata.
	path = writeSave( dir, {
		{ "savepic.png", png },
		{ "info.json", metadata( "Metadata Survives" ) },
	} );
	CHECK( corruptFirstEntryPayload( path ) );   // first entry is savepic.png
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Metadata Survives") );
	CHECK( !preview.hasImage );
}

void testTruncatedMemberData()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray data = metadata( "Truncated Member" );
	const QString path = writeSave( dir, { { "info.json", data } } );
	CHECK( patchFirstEntryUncompressedSize( path, quint32( data.size() ) + 16 ) );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::FailedToRead );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );
}

void testCaseInsensitiveAndNestedNames()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QByteArray png = makeValidPng( 5, 5 );
	const QString path = writeSave( dir, {
		{ "saves/INFO.JSON", metadata( "Nested", "MAP02", "UZDoom" ) },
		{ "art/SavePic.PNG", png },
	} );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title == QStringLiteral("Nested") );
	CHECK( preview.metadata.map == QStringLiteral("MAP02") );
	CHECK( preview.metadata.engine == QStringLiteral("UZDoom") );
	CHECK( preview.hasImage );
	CHECK( preview.png == png );
}

void testNoTargetMembers()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	// Empty archive.
	QString path = writeSave( dir, {} );
	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InfoNotPresent );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );

	// Archive with unrelated entries only.
	path = writeSave( dir, {
		{ "globals.json", QByteArray( "{}" ) },
		{ "readme.txt", QByteArray( "hello" ) },
	} );
	preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::InfoNotPresent );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );
}

void testFallbackTitle()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString path = dir.filePath( QStringLiteral("my cool save.zds") );
	CHECK( createZip( path, { { "info.json", QByteArray( "{\"Current Map\":\"MAP01\"}" ) } } ) );

	doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK( preview.hasMetadata );
	CHECK( preview.metadata.title.isEmpty() );
	CHECK( doom::zdoomSaveDisplayTitle( preview, path ) == QStringLiteral("my cool save") );

	preview.hasMetadata = false;
	CHECK( doom::zdoomSaveDisplayTitle( preview, path ) == QStringLiteral("my cool save") );

	preview.hasMetadata = true;
	preview.metadata.title = QStringLiteral("Real Title");
	CHECK( doom::zdoomSaveDisplayTitle( preview, path ) == QStringLiteral("Real Title") );
}

void testNotFound()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( dir.filePath( QStringLiteral("missing.zds") ) );
	CHECK_STATUS( preview.status, ReadStatus::NotFound );
	CHECK( !preview.hasMetadata );
	CHECK( !preview.hasImage );
}

void testNoDiskExtraction()
{
	QTemporaryDir dir;
	CHECK( dir.isValid() );

	const QString path = writeSave( dir, {
		{ "info.json", metadata( "No Extraction" ) },
		{ "savepic.png", makeValidPng( 2, 2 ) },
	} );

	const QStringList before = QDir( dir.path() ).entryList( QDir::AllEntries | QDir::NoDotAndDotDot );
	const doom::ZDoomSavePreview preview = doom::readZDoomSavePreview( path );
	CHECK_STATUS( preview.status, ReadStatus::Success );
	const QStringList after = QDir( dir.path() ).entryList( QDir::AllEntries | QDir::NoDotAndDotDot );

	CHECK( before == after );
	CHECK( !QFileInfo::exists( path + QStringLiteral(".dl667.json") ) );
}

} // namespace

int main()
{
	testValidMetadataAndImage();
	testDeflatedEntries();
	testUtf8Bom();
	testAbsentOptionalFields();
	testImageWithoutMetadata();
	testMetadataWithoutImage();
	testMalformedJsonKeepsImage();
	testMalformedPngKeepsMetadata();
	testMalformedZip();
	testArchiveEntryCap();
	testOversizedInfoJson();
	testOversizedPng();
	testOversizedCompressedSize();
	testClaimedDimensions();
	testCorruptMemberData();
	testTruncatedMemberData();
	testCaseInsensitiveAndNestedNames();
	testNoTargetMembers();
	testFallbackTitle();
	testNotFound();
	testNoDiskExtraction();

	if (failures != 0)
	{
		std::fprintf( stderr, "%d check(s) failed\n", failures );
		return 1;
	}

	std::printf( "SavePreview: all checks passed\n" );
	return 0;
}
