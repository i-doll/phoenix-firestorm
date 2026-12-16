/**
 * @file llimagej2coj.cpp
 * @brief This is an implementation of JPEG2000 encode/decode using OpenJPEG.
 *
 * $LicenseInfo:firstyear=2006&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "linden_common.h"
#include "llimagej2coj.h"
#include "fsopjheap.h" // <FS:Trish/> FSPerfOpenJPEGBufferCacheMB
// <FS:Trish> SSE2 output conversion in decodeImpl
#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__)
#include <emmintrin.h>
#define FS_OPJ_CONVERT_SSE2 1
#endif
// </FS:Trish>

// this is defined so that we get static linking.
#include "openjpeg.h"

// Factory function: see declaration in llimagej2c.cpp
LLImageJ2CImpl* fallbackCreateLLImageJ2CImpl()
{
    return new LLImageJ2COJ();
}

std::string LLImageJ2COJ::getEngineInfo() const
{
// <FS:Ansariel> OpenJpeg fixes
//#ifdef OPENJPEG_VERSION
//    return std::string("OpenJPEG: " OPENJPEG_VERSION ", Runtime: ")
//        + opj_version();
//#else
//    return std::string("OpenJPEG runtime: ") + opj_version();
//#endif
    return llformat("OpenJPEG: %i.%i.%i, Runtime: %s", OPJ_VERSION_MAJOR, OPJ_VERSION_MINOR, OPJ_VERSION_BUILD, opj_version());
// </FS:Ansariel>
}

#if WANT_VERBOSE_OPJ_SPAM
// Return string from message, eliminating final \n if present
static std::string chomp(const char* msg)
{
    // stomp trailing \n
    std::string message = msg;
    if (!message.empty())
    {
        size_t last = message.size() - 1;
        if (message[last] == '\n')
        {
            message.resize(last);
        }
}
    return message;
}
#endif

/**
sample error callback expecting a LLFILE* client object
*/
void error_callback(const char* msg, void*)
{
#if WANT_VERBOSE_OPJ_SPAM
    LL_WARNS() << "LLImageJ2COJ: " << chomp(msg) << LL_ENDL;
#endif
}
/**
sample warning callback expecting a LLFILE* client object
*/
void warning_callback(const char* msg, void*)
{
#if WANT_VERBOSE_OPJ_SPAM
    LL_WARNS() << "LLImageJ2COJ: " << chomp(msg) << LL_ENDL;
#endif
}
/**
sample debug callback expecting no client object
*/
void info_callback(const char* msg, void*)
{
#if WANT_VERBOSE_OPJ_SPAM
    LL_INFOS() << "LLImageJ2COJ: " << chomp(msg) << LL_ENDL;
#endif
}

// Divide a by 2 to the power of b and round upwards
int ceildivpow2(int a, int b)
{
    return (a + (1 << b) - 1) >> b;
}

class JPEG2KBase
{
public:
    // <FS:Trish> FSPerfOpenJPEGBufferCacheMB: OpenJPEG's large buffers are reused from the first call on
    //JPEG2KBase() = default;
    JPEG2KBase()
    {
        FSOpjHeap::install();
    }
    // </FS:Trish>

    U8*        buffer = nullptr;
    OPJ_SIZE_T size = 0;
    OPJ_OFF_T  offset = 0;
};

static OPJ_SIZE_T opj_read(void * buffer, OPJ_SIZE_T bytes, void* user_data)
{
    llassert(user_data && buffer);

    JPEG2KBase* jpeg_codec = static_cast<JPEG2KBase*>(user_data);

    if (jpeg_codec->offset < 0 || static_cast<OPJ_SIZE_T>(jpeg_codec->offset) >= jpeg_codec->size)
    {
        jpeg_codec->offset = jpeg_codec->size;
        return static_cast<OPJ_SIZE_T>(-1); // Indicate EOF
    }

    OPJ_SIZE_T remainder = jpeg_codec->size - static_cast<OPJ_SIZE_T>(jpeg_codec->offset);
    OPJ_SIZE_T to_read = (bytes < remainder) ? bytes : remainder;

    memcpy(buffer, jpeg_codec->buffer + jpeg_codec->offset, to_read);
    jpeg_codec->offset += to_read;

    return to_read;
}

static OPJ_SIZE_T opj_write(void * buffer, OPJ_SIZE_T bytes, void* user_data)
{
    llassert(user_data && buffer);

    JPEG2KBase* jpeg_codec = static_cast<JPEG2KBase*>(user_data);
    OPJ_OFF_T required_offset = jpeg_codec->offset + static_cast<OPJ_OFF_T>(bytes);

    // Overflow check
    if (required_offset < jpeg_codec->offset)
        return 0; // Overflow detected

    // Resize if needed (exponential growth)
    if (required_offset > static_cast<OPJ_OFF_T>(jpeg_codec->size))
    {
        OPJ_SIZE_T new_size = jpeg_codec->size ? jpeg_codec->size : 1024;
        while (required_offset > static_cast<OPJ_OFF_T>(new_size))
            new_size *= 2;

        const OPJ_SIZE_T MAX_BUFFER_SIZE = 512 * 1024 * 1024; // 512 MB, increase if needed
        if (new_size > MAX_BUFFER_SIZE) return 0;

        U8* new_buffer = (U8*)ll_aligned_malloc_16(new_size);
        if (!new_buffer) return 0; // Allocation failed

        if (jpeg_codec->offset > 0)
            memcpy(new_buffer, jpeg_codec->buffer, static_cast<size_t>(jpeg_codec->offset));

        ll_aligned_free_16(jpeg_codec->buffer);
        jpeg_codec->buffer = new_buffer;
        jpeg_codec->size = new_size;
    }

    memcpy(jpeg_codec->buffer + jpeg_codec->offset, buffer, static_cast<size_t>(bytes));
    jpeg_codec->offset = required_offset;
    return bytes;
}

static OPJ_OFF_T opj_skip(OPJ_OFF_T bytes, void* user_data)
{
    llassert(user_data);
    JPEG2KBase* jpeg_codec = static_cast<JPEG2KBase*>(user_data);

    OPJ_OFF_T new_offset = jpeg_codec->offset + bytes;

    if (new_offset < 0 || new_offset > static_cast<OPJ_OFF_T>(jpeg_codec->size))
    {
        // Clamp and indicate EOF or error
        jpeg_codec->offset = llclamp<OPJ_OFF_T>(new_offset, 0, static_cast<OPJ_OFF_T>(jpeg_codec->size));
        return (OPJ_OFF_T)-1;
    }

    jpeg_codec->offset = new_offset;
    return bytes;
}

static OPJ_BOOL opj_seek(OPJ_OFF_T offset, void * user_data)
{
    llassert(user_data);
    JPEG2KBase* jpeg_codec = static_cast<JPEG2KBase*>(user_data);

    if (offset < 0 || offset > static_cast<OPJ_OFF_T>(jpeg_codec->size))
        return OPJ_FALSE;

    jpeg_codec->offset = offset;
    return OPJ_TRUE;
}

static void opj_free_user_data(void * user_data)
{
    llassert(user_data);

    JPEG2KBase* jpeg_codec = static_cast<JPEG2KBase*>(user_data);
    // Don't free, data is managed externally
    jpeg_codec->buffer = nullptr;
    jpeg_codec->size = 0;
    jpeg_codec->offset = 0;
}

static void opj_free_user_data_write(void * user_data)
{
    llassert(user_data);

    JPEG2KBase* jpeg_codec = static_cast<JPEG2KBase*>(user_data);
    // Free, data was allocated here
    if (jpeg_codec->buffer)
    {
        ll_aligned_free_16(jpeg_codec->buffer);
        jpeg_codec->buffer = nullptr;
    }
    jpeg_codec->size = 0;
    jpeg_codec->offset = 0;
}

/**
 * Estimates the number of layers necessary depending on the image surface (w x h)
 */
static U32 estimate_num_layers(U32 surface)
{
    if      (surface <= 1024)    return 2;  // Tiny (<=32x32)
    else if (surface <= 16384)   return 3;  // Small (<=128x128)
    else if (surface <= 262144)  return 4;  // Medium (<=512x512)
    else if (surface <= 1048576) return 5;  // Up to ~1MP
    else                         return 6;  // Up to ~1.5-2MP
}

/**
 * Sets the parameters.tcp_rates according to the number of layers and a last tcp_rate value (which equals to the final compression ratio).
 *
 * Example for 6 layers:
 *
 *  i = 5, parameters.tcp_rates[6 - 1 - 5] = 8.0f * (1 << (5 << 1)) = 8192  // Layer 5 (lowest quality)
 *  i = 4, parameters.tcp_rates[6 - 1 - 4] = 8.0f * (1 << (4 << 1)) = 2048  // Layer 4
 *  i = 3, parameters.tcp_rates[6 - 1 - 3] = 8.0f * (1 << (3 << 1)) =  512  // Layer 3
 *  i = 2, parameters.tcp_rates[6 - 1 - 2] = 8.0f * (1 << (2 << 1)) =  128  // Layer 2
 *  i = 1, parameters.tcp_rates[6 - 1 - 1] = 8.0f * (1 << (1 << 1)) =   32  // Layer 1
 *  i = 0, parameters.tcp_rates[6 - 1 - 0] = 8.0f * (1 << (0 << 1)) =    8  // Layer 0 (highest quality)
 *
 */
static void set_tcp_rates(opj_cparameters_t* parameters, U32 num_layers = 1, F32 last_tcp_rate = LAST_TCP_RATE)
{
    parameters->tcp_numlayers = num_layers;

    for (int i = num_layers - 1; i >= 0; i--)
    {
        parameters->tcp_rates[num_layers - 1 - i] = last_tcp_rate * static_cast<F32>(1 << (i << 1));
    }
}

// <FS:Trish> A damaged or crafted header can claim an image of millions of pixels a side or tens of
// thousands of tiles. Non-strict mode takes it as valid, and opj_decode then spends seconds to minutes
// on a decode thread before failing. Nothing larger than the viewer can show is decoded.
constexpr U64 FS_J2C_MAX_TILES = (MAX_IMAGE_SIZE / 64) * (MAX_IMAGE_SIZE / 64); // 64 pixel tiles over 4096 x 4096

static bool fsJ2CHeaderSizeOk(opj_codec_t* decoder, const opj_image_t* image)
{
    if (!decoder || !image || image->numcomps == 0 || image->numcomps > MAX_IMAGE_COMPONENTS)
    {
        return false;
    }
    if (image->x1 <= image->x0 || image->y1 <= image->y0 ||
        image->x1 - image->x0 > (OPJ_UINT32)MAX_IMAGE_SIZE || image->y1 - image->y0 > (OPJ_UINT32)MAX_IMAGE_SIZE)
    {
        LL_WARNS_ONCE("Texture") << "J2C header claims " << (image->x1 - image->x0) << "x" << (image->y1 - image->y0)
                                 << " pixels, larger than " << MAX_IMAGE_SIZE << ": not decoded" << LL_ENDL;
        return false;
    }
    opj_codestream_info_v2_t* info = opj_get_cstr_info(decoder);
    if (!info)
    {
        return false;
    }
    const U64 tiles = (U64)info->tw * (U64)info->th;
    opj_destroy_cstr_info(&info);
    if (tiles == 0 || tiles > FS_J2C_MAX_TILES)
    {
        LL_WARNS_ONCE("Texture") << "J2C header claims " << tiles << " tiles: not decoded" << LL_ENDL;
        return false;
    }
    return true;
}
// </FS:Trish>

class JPEG2KDecode : public JPEG2KBase
{
public:

    JPEG2KDecode(S8 discardLevel)
    {
        memset(&parameters, 0, sizeof(opj_dparameters_t));
        opj_set_default_decoder_parameters(&parameters);
        parameters.cp_reduce = discardLevel;
    }

    ~JPEG2KDecode()
    {
        if (decoder)
        {
            opj_destroy_codec(decoder);
        }
        decoder = nullptr;

        if (image)
        {
            opj_image_destroy(image);
        }
        image = nullptr;

        if (stream)
        {
            opj_stream_destroy(stream);
        }
        stream = nullptr;

        if (codestream_info)
        {
            opj_destroy_cstr_info(&codestream_info);
        }
        codestream_info = nullptr;
    }

    bool readHeader(
        U8* data,
        U32 dataSize,
        S32& widthOut,
        S32& heightOut,
        S32& components,
        S32& discard_level)
    {
        parameters.flags |= OPJ_DPARAMETERS_DUMP_FLAG;

        decoder = opj_create_decompress(OPJ_CODEC_J2K);

        /* catch events using our callbacks and give a local context */
        opj_set_error_handler(decoder, error_callback, nullptr);
        opj_set_warning_handler(decoder, warning_callback, nullptr);
        opj_set_info_handler(decoder, info_callback, nullptr);

        if (!opj_setup_decoder(decoder, &parameters))
        {
            return false;
        }

        if (stream)
        {
            opj_stream_destroy(stream);
        }

        stream = opj_stream_create(dataSize, true);
        if (!stream)
        {
            return false;
        }

        opj_stream_set_user_data(stream, this, opj_free_user_data);
        opj_stream_set_user_data_length(stream, dataSize);
        opj_stream_set_read_function(stream, opj_read);
        opj_stream_set_write_function(stream, opj_write);
        opj_stream_set_skip_function(stream, opj_skip);
        opj_stream_set_seek_function(stream, opj_seek);

        buffer = data;
        size = dataSize;
        offset = 0;

        // enable decoding partially loaded images
        opj_decoder_set_strict_mode(decoder, OPJ_FALSE);

        /* Read the main header of the codestream and if necessary the JP2 boxes*/
        if (!opj_read_header((opj_stream_t*)stream, decoder, &image))
        {
            return false;
        }

        // <FS:Trish> Refuse a header claiming more than the viewer can show
        if (!fsJ2CHeaderSizeOk(decoder, image))
        {
            return false;
        }
        // </FS:Trish>

        codestream_info = opj_get_cstr_info(decoder);

        if (!codestream_info)
        {
            return false;
        }

        U32 tileDimX = codestream_info->tdx;
        U32 tileDimY = codestream_info->tdy;
        U32 tilesW = codestream_info->tw;
        U32 tilesH = codestream_info->th;

        widthOut = S32(tilesW * tileDimX);
        heightOut = S32(tilesH * tileDimY);
        components = codestream_info->nbcomps;

        discard_level = 0;
        while (tilesW > 1 && tilesH > 1 && discard_level < MAX_DISCARD_LEVEL)
        {
            discard_level++;
            tilesW >>= 1;
            tilesH >>= 1;
        }

        return true;
    }

    bool decode(U8* data, U32 dataSize, U32* channels, U8 discard_level)
    {
        parameters.flags &= ~OPJ_DPARAMETERS_DUMP_FLAG;

        decoder = opj_create_decompress(OPJ_CODEC_J2K);
        opj_setup_decoder(decoder, &parameters);

        opj_set_info_handler(decoder, info_callback, this);
        opj_set_warning_handler(decoder, warning_callback, this);
        opj_set_error_handler(decoder, error_callback, this);

        if (stream)
        {
            opj_stream_destroy(stream);
        }

        stream = opj_stream_create(dataSize, true);
        if (!stream)
        {
            return false;
        }

        opj_stream_set_user_data(stream, this, opj_free_user_data);
        opj_stream_set_user_data_length(stream, dataSize);
        opj_stream_set_read_function(stream, opj_read);
        opj_stream_set_write_function(stream, opj_write);
        opj_stream_set_skip_function(stream, opj_skip);
        opj_stream_set_seek_function(stream, opj_seek);

        buffer = data;
        size = dataSize;
        offset = 0;

        if (image)
        {
            opj_image_destroy(image);
            image = nullptr;
        }

        // needs to happen before opj_read_header and opj_decode...
        opj_set_decoded_resolution_factor(decoder, discard_level);

        // enable decoding partially loaded images
        opj_decoder_set_strict_mode(decoder, OPJ_FALSE);

        if (!opj_read_header(stream, decoder, &image))
        {
            return false;
        }

        if (!image || !image->numcomps || !image->comps)
        {
            opj_end_decompress(decoder, stream);
            return false;
        }

        // Sanity check: reject images whose undiscarded
        // (discard level 0) dimensions exceed the limit.
        // J2C permits subcomponents of different sizes, so ideally need
        // to check each component. But we use J2C for streaming LODs and by
        // default all components are the same size, just check the first
        // component here. Individual components get checked in decodeImpl
        // either way.
        U64 full_w = (U64)image->comps[0].w << discard_level;
        U64 full_h = (U64)image->comps[0].h << discard_level;
        if (full_w > U16_MAX
            || full_h > U16_MAX
            || full_w * full_h * (U64)image->numcomps > (U64)MAX_IMAGE_DATA_SIZE)
        {
            opj_end_decompress(decoder, stream);
            return false;
        }

        // <FS:Trish> Refuse a header claiming more than the viewer can show, before opj_decode works on it
        if (!fsJ2CHeaderSizeOk(decoder, image))
        {
            opj_end_decompress(decoder, stream);
            return false;
        }
        // </FS:Trish>

        // needs to happen before decode which may fail
        if (channels)
        {
            *channels = image->numcomps;
        }

        OPJ_BOOL decoded = opj_decode(decoder, stream, image);

        // count was zero.  The latter is just a sanity check before we
        // dereference the array.
        if (!decoded || !image || !image->numcomps)
        {
            opj_end_decompress(decoder, stream);
            return false;
        }

        opj_end_decompress(decoder, stream);

        return true;
    }

    opj_image_t* getImage() { return image; }

private:
    opj_dparameters_t         parameters;
    opj_image_t*              image = nullptr;
    opj_codec_t*              decoder = nullptr;
    opj_stream_t*             stream = nullptr;
    opj_codestream_info_v2_t* codestream_info = nullptr;
};

class JPEG2KEncode : public JPEG2KBase
{
public:
    const OPJ_UINT32 TILE_SIZE = 64 * 64 * 3;

    JPEG2KEncode(const char* comment_text_in, bool reversible)
    {
        memset(&parameters, 0, sizeof(opj_cparameters_t));

        opj_set_default_encoder_parameters(&parameters);
        parameters.cod_format = OPJ_CODEC_J2K;
        parameters.prog_order = OPJ_RLCP; // should be the default, but, just in case
        parameters.cp_disto_alloc = 1;    // enable rate allocation by distortion
        parameters.max_cs_size = 0;       // do not cap max size because we're using tcp_rates and also irrelevant with lossless.

        if (reversible)
        {
            parameters.irreversible = 0; // should be the default, but, just in case
            parameters.tcp_numlayers = 1;
            /* documentation seems to be wrong, should be 0.0f for lossless, not 1.0f
               see https://github.com/uclouvain/openjpeg/blob/e7453e398b110891778d8da19209792c69ca7169/src/lib/openjp2/j2k.c#L7817
            */
            parameters.tcp_rates[0] = 0.0f;
        }
        else
        {
            parameters.irreversible = 1;
        }

        if (comment_text)
        {
            free(comment_text);
        }
        comment_text = comment_text_in ? strdup(comment_text_in) : nullptr;

        parameters.cp_comment = comment_text ? comment_text : (char*)"no comment";
        llassert(parameters.cp_comment);
    }

    ~JPEG2KEncode()
    {
        if (encoder)
        {
            opj_destroy_codec(encoder);
        }
        encoder = nullptr;

        if (image)
        {
            opj_image_destroy(image);
        }
        image = nullptr;

        if (stream)
        {
            opj_stream_destroy(stream);
        }
        stream = nullptr;

        if (comment_text)
        {
            free(comment_text);
        }
        comment_text = nullptr;
    }

    bool encode(const LLImageRaw& rawImageIn, LLImageJ2C &compressedImageOut)
    {
        LLImageDataSharedLock lockIn(&rawImageIn);
        LLImageDataLock lockOut(&compressedImageOut);

        setImage(rawImageIn);

        encoder = opj_create_compress(OPJ_CODEC_J2K);

        /* catch events using our callbacks and give a local context */
        opj_set_error_handler(encoder, error_callback, nullptr);
        opj_set_warning_handler(encoder, warning_callback, nullptr);
        opj_set_info_handler(encoder, info_callback, nullptr);

        parameters.tcp_mct = (image->numcomps >= 3) ? 1 : 0; // no color transform for RGBA images


        // if not lossless compression, computes tcp_numlayers and max_cs_size depending on the image dimensions
        if( parameters.irreversible )
        {

            // computes a number of layers
            U32 surface = rawImageIn.getWidth() * rawImageIn.getHeight();

            // gets the necessary number of layers
            U32 nb_layers = estimate_num_layers(surface);

            // fills parameters.tcp_rates and updates parameters.tcp_numlayers
            set_tcp_rates(&parameters, nb_layers, LAST_TCP_RATE);

        }

        U32 width_tiles = (rawImageIn.getWidth() >> 6);
        U32 height_tiles = (rawImageIn.getHeight() >> 6);

        // Allow images with a width or height that are MIN_IMAGE_SIZE <= x < 64
        if (width_tiles == 0 && (rawImageIn.getWidth() >= MIN_IMAGE_SIZE))
        {
            width_tiles = 1;
        }
        if (height_tiles == 0 && (rawImageIn.getHeight() >= MIN_IMAGE_SIZE))
        {
            height_tiles = 1;
        }

        if (width_tiles == 1 || height_tiles == 1)
        {
            // Images with either dimension less than 32 need less number of resolutions otherwise they error
            int min_dim = rawImageIn.getWidth() < rawImageIn.getHeight() ? rawImageIn.getWidth() : rawImageIn.getHeight();
            int max_res = 1 + (int)floor(log2(min_dim));
            parameters.numresolution = max_res;
        }

        if (!opj_setup_encoder(encoder, &parameters, image))
        {
            return false;
        }

        // <FS:Trish> FSPerfParallelTextureEncode: let OpenJPEG code the blocks of the image on several
        // threads. Uploads encode on the main thread, about a second per 1024 texture otherwise.
        const U32 encode_threads = LLImageJ2C::sFSEncodeThreads.load(std::memory_order_relaxed);
        if (encode_threads > 1 && opj_has_thread_support())
        {
            opj_codec_set_threads(encoder, (int)encode_threads);
        }
        // </FS:Trish>

        U32 tile_count = width_tiles * height_tiles;
        U32 data_size_guess = tile_count * TILE_SIZE;

        // will be freed in opj_free_user_data_write
        buffer = (U8*)ll_aligned_malloc_16(data_size_guess);
        size = data_size_guess;
        offset = 0;

        memset(buffer, 0, data_size_guess);

        if (stream)
        {
            opj_stream_destroy(stream);
        }

        stream = opj_stream_create(data_size_guess, OPJ_FALSE);
        if (!stream)
        {
            return false;
        }

        opj_stream_set_user_data(stream, this, opj_free_user_data_write);
        opj_stream_set_user_data_length(stream, data_size_guess);
        opj_stream_set_read_function(stream, opj_read);
        opj_stream_set_write_function(stream, opj_write);
        opj_stream_set_skip_function(stream, opj_skip);
        opj_stream_set_seek_function(stream, opj_seek);

        OPJ_BOOL started = opj_start_compress(encoder, image, stream);

        if (!started)
        {
            return false;
        }

        if (!opj_encode(encoder, stream))
        {
            return false;
        }

        OPJ_BOOL encoded = opj_end_compress(encoder, stream);

        // if we successfully encoded, then stream out the compressed data...
        if (encoded)
        {
            // "append" (set) the data we "streamed" (memcopied) for writing to the formatted image
            // with side-effect of setting the actually encoded size  to same
            compressedImageOut.allocateData((S32)offset);
            memcpy(compressedImageOut.getData(), buffer, offset);
            compressedImageOut.updateData(); // update width, height etc from header
        }
        return encoded;
    }

    void setImage(const LLImageRaw& raw)
    {
        S32 numcomps = raw.getComponents();
        S32 width    = raw.getWidth();
        S32 height   = raw.getHeight();

        std::vector<opj_image_cmptparm_t> cmptparm(numcomps);

        for (S32 c = 0; c < numcomps; c++)
        {
            cmptparm[c].prec = 8; // replaces .bpp
            cmptparm[c].sgnd = 0;
            cmptparm[c].dx = parameters.subsampling_dx;
            cmptparm[c].dy = parameters.subsampling_dy;
            cmptparm[c].w = width;
            cmptparm[c].h = height;
        }

        image = opj_image_create(numcomps, cmptparm.data(), OPJ_CLRSPC_SRGB);

        image->x1 = width;
        image->y1 = height;

        const U8 *src_datap = raw.getData();

        S32 i = 0;
        for (S32 y = height - 1; y >= 0; y--)
        {
            for (S32 x = 0; x < width; x++)
            {
                const U8 *pixel = src_datap + (y * width + x) * numcomps;
                for (S32 c = 0; c < numcomps; c++)
                {
                    image->comps[c].data[i] = *pixel;
                    pixel++;
                }
                i++;
            }
        }

        // This likely works, but there seems to be an issue openjpeg side
        // check over after gixing that.

        // De-interleave to component plane data
        /*
        switch (numcomps)
        {
        case 0:
        default:
            break;

        case 1:
        {
            U32 rBitDepth = image->comps[0].bpp;
            U32 bytesPerPixel = rBitDepth >> 3;
            memcpy(image->comps[0].data, src, width * height * bytesPerPixel);
        }
        break;

        case 2:
        {
            U32 rBitDepth = image->comps[0].bpp;
            U32 gBitDepth = image->comps[1].bpp;
            U32 totalBitDepth = rBitDepth + gBitDepth;
            U32 bytesPerPixel = totalBitDepth >> 3;
            U32 stride = width * bytesPerPixel;
            U32 offset = 0;
            for (S32 y = height - 1; y >= 0; y--)
            {
                const U8* component = src + (y * stride);
                for (S32 x = 0; x < width; x++)
                {
                    image->comps[0].data[offset] = *component++;
                    image->comps[1].data[offset] = *component++;
                    offset++;
                }
            }
        }
        break;

        case 3:
        {
            U32 rBitDepth = image->comps[0].bpp;
            U32 gBitDepth = image->comps[1].bpp;
            U32 bBitDepth = image->comps[2].bpp;
            U32 totalBitDepth = rBitDepth + gBitDepth + bBitDepth;
            U32 bytesPerPixel = totalBitDepth >> 3;
            U32 stride = width * bytesPerPixel;
            U32 offset = 0;
            for (S32 y = height - 1; y >= 0; y--)
            {
                const U8* component = src + (y * stride);
                for (S32 x = 0; x < width; x++)
                {
                    image->comps[0].data[offset] = *component++;
                    image->comps[1].data[offset] = *component++;
                    image->comps[2].data[offset] = *component++;
                    offset++;
                }
            }
        }
        break;


        case 4:
        {
            U32 rBitDepth = image->comps[0].bpp;
            U32 gBitDepth = image->comps[1].bpp;
            U32 bBitDepth = image->comps[2].bpp;
            U32 aBitDepth = image->comps[3].bpp;

            U32 totalBitDepth = rBitDepth + gBitDepth + bBitDepth + aBitDepth;
            U32 bytesPerPixel = totalBitDepth >> 3;

            U32 stride = width * bytesPerPixel;
            U32 offset = 0;
            for (S32 y = height - 1; y >= 0; y--)
            {
                const U8* component = src + (y * stride);
                for (S32 x = 0; x < width; x++)
                {
                    image->comps[0].data[offset] = *component++;
                    image->comps[1].data[offset] = *component++;
                    image->comps[2].data[offset] = *component++;
                    image->comps[3].data[offset] = *component++;
                    offset++;
                }
            }
        }
        break;
        }*/
    }

    opj_image_t* getImage() { return image; }

private:
    opj_cparameters_t   parameters;
    opj_image_t*        image = nullptr;
    opj_codec_t*        encoder = nullptr;
    opj_stream_t*       stream = nullptr;
    char*               comment_text = nullptr;
};


LLImageJ2COJ::LLImageJ2COJ()
    : LLImageJ2CImpl()
{
}


LLImageJ2COJ::~LLImageJ2COJ()
{
}

bool LLImageJ2COJ::initDecode(LLImageJ2C &base, LLImageRaw &raw_image, int discard_level, int* region)
{
    base.mDiscardLevel = discard_level;
    return false;
}

bool LLImageJ2COJ::initEncode(LLImageJ2C &base, LLImageRaw &raw_image, int blocks_size, int precincts_size, int levels)
{
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;
    // No specific implementation for this method in the OpenJpeg case
    return false;
}

bool LLImageJ2COJ::decodeImpl(LLImageJ2C &base, LLImageRaw &raw_image, F32 decode_time, S32 first_channel, S32 max_channel_count)
{
    LLImageDataLock lockIn(&base);
    LLImageDataLock lockOut(&raw_image);

    JPEG2KDecode decoder(0);
    base.resetLastError();

    // <FS:Techwolf Lupindo> texture comment metadata reader
    LL_PROFILE_ZONE_SCOPED_CATEGORY_TEXTURE;    // <FS:Beq> instrument image decodes
    U8* c_data = base.getData();
    S32 c_size = base.getDataSize();
    S32 position = 0;

    while (position < 1024 && position < (c_size - 7)) // the comment field should be in the first 1024 bytes.
    {
        if (c_data[position] == 0xff && c_data[position + 1] == 0x64)
        {
            U8 high_byte = c_data[position + 2];
            U8 low_byte = c_data[position + 3];
            S32 c_length = (high_byte * 256) + low_byte; // This size also counts the markers, 00 01 and itself
            if (c_length > 200 || c_length < 4) // sanity check
            {
                // While comments can be very long, anything longer then 200 is suspect.
                // Also ensure length is at least 4 to prevent negative length when assigning to mComment
                break;
            }

            if (position + 2 + c_length > c_size)
            {
                // comment extends past end of data, corruption, or all data not retrived yet.
                break;
            }

            // if the comment block does not end at the end of data, check to see if the next
            // block starts with 0xFF
            if (position + 2 + c_length < c_size && c_data[position + 2 + c_length] != 0xff)
            {
                // invalied comment block
                break;
            }

            // extract the comment minus the markers, 00 01
            raw_image.mComment.assign((char*)(c_data + position + 6), c_length - 4);
            break;
        }
        position++;
    }
    // </FS:Techwolf Lupindo>

    U32 image_channels = 0;
    S32 data_size = base.getDataSize();
    S32 max_bytes = (base.getMaxBytes() ? base.getMaxBytes() : data_size);
    bool decoded = decoder.decode(base.getData(), max_bytes, &image_channels, base.mDiscardLevel);

    // set correct channel count early so failed decodes don't miss it...
    S32 channels = (S32)image_channels - first_channel;
    channels = llmin(channels, max_channel_count);

    if (!decoded)
    {
        // reset the channel count if necessary
        if (raw_image.getComponents() != channels)
        {
            raw_image.resize(raw_image.getWidth(), raw_image.getHeight(), S8(channels));
        }

        base.setLastError("Failed to decode image");
        base.decodeFailed();
        LL_DEBUGS("Texture") << "ERROR -> decodeImpl: failed to decode image!" << LL_ENDL;
        // [SL:KB] - Patch: Viewer-OpenJPEG2 | Checked: Catznip-5.3
        base.decodeFailed();
        // [SL:KB]
        return true; // done
    }

    opj_image_t *image = decoder.getImage();

    // Component buffers are allocated in an image width by height buffer.
    // The image placed in that buffer is ceil(width/2^factor) by
    // ceil(height/2^factor) and if the factor isn't zero it will be at the
    // top left of the buffer with black filled in the rest of the pixels.
    // It is integer math so the formula is written in ceildivpo2.
    // (Assuming all the components have the same width, height and
    // factor.)
    U32 comp_width = image->comps[0].w; // leave this unshifted by 'f' discard factor, the strides are always for the full buffer width
    U32 f = image->comps[0].factor;

    // do size the texture to the mem we'll acrually use...
    U32 width = image->comps[0].w;
    U32 height = image->comps[0].h;

    // Sanity check
    if (width == 0
        || height == 0
        || channels <= 0)
    {
        base.setLastError("J2C decoded dimensions or channel count are zero");
        base.decodeFailed();
        LL_DEBUGS("Texture") << "J2C decoded dimensions or channel count are zero!" << LL_ENDL;
        return true; // done
    }

    if ( width > U16_MAX // permitting larger images than normal for upload purposes/scaling
        || height > U16_MAX
        || (U64)width * height * channels > (U64)MAX_IMAGE_DATA_SIZE)
    {
        base.setLastError("J2C decoded dimensions exceed limits");
        base.decodeFailed();
        LL_DEBUGS("Texture") << "J2C decoded dimensions " << width << "x" << height
            << " exceed limits; refusing image." << LL_ENDL;
        return true; // done
    }

    if (!raw_image.resize(U16(width), U16(height), S8(channels)))
    {
        base.setLastError("Failed to resize raw image");
        base.decodeFailed();
        LL_DEBUGS("Texture") << "Failed to resize raw image to " << width << "x" << height
            << " with " << channels << " channels." << LL_ENDL;
        return true; // done
    }

    U8 *rawp = raw_image.getData();

    // <FS:Ansariel> Port fix for MAINT-4327/MAINT-6584 to OpenJPEG decoder
    if (!rawp)
    {
        base.setLastError("Memory error");
        base.decodeFailed();
        return true; // done
    }
    // <FS:Ansariel>

    // first_channel is what channel to start copying from
    // dest is what channel to copy to.  first_channel comes from the
    // argument, dest always starts writing at channel zero.
    // <FS:Trish> One pass over the image, writing each output row whole, instead of one strided pass per
    // channel; rows still go bottom up
    //for (S32 comp = first_channel, dest = 0; comp < first_channel + channels; comp++, dest++)
    //{
    //    llassert(image->comps[comp].data);
    //    if (image->comps[comp].data)
    //    {
    //        S32 offset = dest;
    //        for (S32 y = (height - 1); y >= 0; y--)
    //        {
    //            for (U32 x = 0; x < width; x++)
    //            {
    //                rawp[offset] = image->comps[comp].data[y*comp_width + x];
    //                offset += channels;
    //            }
    //        }
    //    }
    //    else // Some rare OpenJPEG versions have this bug.
    //    {
    //        LL_DEBUGS("Texture") << "ERROR -> decodeImpl: failed! (OpenJPEG bug)" << LL_ENDL;
    //        // [SL:KB] - Patch: Viewer-OpenJPEG2 | Checked: Catznip-5.3
    //        base.decodeFailed();
    //        // [SL:KB]
    //    }
    //}
    std::vector<const OPJ_INT32*> sources(channels > 0 ? channels : 0);
    bool sources_ok = true;
    for (S32 dest = 0; dest < channels; ++dest)
    {
        // <FS:Trish> p#791: J2C permits per-component subsampling; the copy below reads every component
        // with the first one's size, so one that differs (or has no data) refuses the image
        const S32 comp = first_channel + dest;
        if (image->comps[comp].w != image->comps[0].w ||
            image->comps[comp].h != image->comps[0].h ||
            image->comps[comp].factor != image->comps[0].factor)
        {
            base.setLastError("J2C components differ in size/factor");
            base.decodeFailed();
            LL_DEBUGS("Texture") << "J2C components differ in size/factor; refusing image." << LL_ENDL;
            return true; // done
        }
        if (!image->comps[comp].data)
        {
            base.setLastError("J2C component data is missing");
            base.decodeFailed();
            LL_DEBUGS("Texture") << "J2C component data is missing; refusing image." << LL_ENDL;
            return true; // done
        }
        // </FS:Trish>
        sources[dest] = image->comps[first_channel + dest].data;
        llassert(sources[dest]);
        sources_ok = sources_ok && sources[dest];
    }
    if (!sources_ok) // Some rare OpenJPEG versions have this bug.
    {
        LL_DEBUGS("Texture") << "ERROR -> decodeImpl: failed! (OpenJPEG bug)" << LL_ENDL;
        // [SL:KB] - Patch: Viewer-OpenJPEG2 | Checked: Catznip-5.3
        base.decodeFailed();
        // [SL:KB]
    }
    else
    {
        // Each sample is truncated to its low byte, as the (U8) casts: the SSE2 loops write the same bytes,
        // four to sixteen pixels at a time (openjpeg-bench: 31% less conversion time, byte exact)
#if FS_OPJ_CONVERT_SSE2
        const __m128i low_byte = _mm_set1_epi32(0xFF);
#endif
        U8* out = rawp;
        for (S32 y = (S32)height - 1; y >= 0; --y)
        {
            const size_t row = (size_t)y * comp_width;
            U32 x = 0;
            switch (channels)
            {
                case 4:
                {
                    const OPJ_INT32* c0 = sources[0] + row;
                    const OPJ_INT32* c1 = sources[1] + row;
                    const OPJ_INT32* c2 = sources[2] + row;
                    const OPJ_INT32* c3 = sources[3] + row;
#if FS_OPJ_CONVERT_SSE2
                    for (; x + 4 <= width; x += 4, out += 16)
                    {
                        const __m128i r = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c0 + x)), low_byte);
                        const __m128i g = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c1 + x)), low_byte);
                        const __m128i b = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c2 + x)), low_byte);
                        const __m128i a = _mm_loadu_si128((const __m128i*)(c3 + x));
                        _mm_storeu_si128((__m128i*)out,
                                         _mm_or_si128(_mm_or_si128(r, _mm_slli_epi32(g, 8)),
                                                      _mm_or_si128(_mm_slli_epi32(b, 16), _mm_slli_epi32(a, 24))));
                    }
#endif
                    for (; x < width; ++x, out += 4)
                    {
                        out[0] = (U8)c0[x];
                        out[1] = (U8)c1[x];
                        out[2] = (U8)c2[x];
                        out[3] = (U8)c3[x];
                    }
                    break;
                }
                case 3:
                {
                    const OPJ_INT32* c0 = sources[0] + row;
                    const OPJ_INT32* c1 = sources[1] + row;
                    const OPJ_INT32* c2 = sources[2] + row;
#if FS_OPJ_CONVERT_SSE2
                    const __m128i lo24 = _mm_set1_epi64x(0xFFFFFFll);
                    const __m128i mid24 = _mm_set1_epi64x(0xFFFFFF000000ll);
                    for (; x + 4 <= width; x += 4, out += 12)
                    {
                        const __m128i r = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c0 + x)), low_byte);
                        const __m128i g = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c1 + x)), low_byte);
                        const __m128i b = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c2 + x)), low_byte);
                        const __m128i p = _mm_or_si128(r, _mm_or_si128(_mm_slli_epi32(g, 8), _mm_slli_epi32(b, 16)));
                        // each 64 bit lane: its two 24 bit pixels packed into the low 48 bits
                        const __m128i q = _mm_or_si128(_mm_and_si128(p, lo24), _mm_and_si128(_mm_srli_epi64(p, 8), mid24));
                        const U64 q0 = (U64)_mm_cvtsi128_si64(q);
                        const U64 q1 = (U64)_mm_cvtsi128_si64(_mm_unpackhi_epi64(q, q));
                        const U64 lo = q0 | (q1 << 48);
                        const U32 hi = (U32)(q1 >> 16);
                        memcpy(out, &lo, 8);
                        memcpy(out + 8, &hi, 4);
                    }
#endif
                    for (; x < width; ++x, out += 3)
                    {
                        out[0] = (U8)c0[x];
                        out[1] = (U8)c1[x];
                        out[2] = (U8)c2[x];
                    }
                    break;
                }
                case 1:
                {
                    const OPJ_INT32* c0 = sources[0] + row;
#if FS_OPJ_CONVERT_SSE2
                    for (; x + 16 <= width; x += 16, out += 16)
                    {
                        const __m128i v0 = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c0 + x)), low_byte);
                        const __m128i v1 = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c0 + x + 4)), low_byte);
                        const __m128i v2 = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c0 + x + 8)), low_byte);
                        const __m128i v3 = _mm_and_si128(_mm_loadu_si128((const __m128i*)(c0 + x + 12)), low_byte);
                        _mm_storeu_si128((__m128i*)out,
                                         _mm_packus_epi16(_mm_packs_epi32(v0, v1), _mm_packs_epi32(v2, v3)));
                    }
#endif
                    for (; x < width; ++x)
                    {
                        *out++ = (U8)c0[x];
                    }
                    break;
                }
                default:
                    for (; x < width; ++x)
                    {
                        for (S32 c = 0; c < channels; ++c)
                        {
                            *out++ = (U8)sources[c][row + x];
                        }
                    }
                    break;
            }
        }
    }
    // </FS:Trish>

    base.setDiscardLevel(f);

    return true; // done
}


bool LLImageJ2COJ::encodeImpl(LLImageJ2C &base, const LLImageRaw &raw_image, const char* comment_text, F32 encode_time, bool reversible)
{
    if (raw_image.isBufferInvalid())
    {
        base.setLastError("Invalid input, no buffer");
        return false;
    }

    JPEG2KEncode encode(comment_text, reversible);
    bool encoded = encode.encode(raw_image, base);
    if (!encoded)
    {
        LL_WARNS() << "Openjpeg encoding was unsuccessful, returning false" << LL_ENDL;
    }
    return encoded;
}

bool LLImageJ2COJ::getMetadata(LLImageJ2C &base)
{
    LLImageDataLock lock(&base);

    JPEG2KDecode decode(0);

    S32 width = 0;
    S32 height = 0;
    S32 components = 0;
    S32 discard_level = 0;

    U32 dataSize = base.getDataSize();
    U8* data = base.getData();
    bool header_read = decode.readHeader(data, dataSize, width, height, components, discard_level);
    if (!header_read)
    {
        return false;
    }

    base.mDiscardLevel = discard_level;
    base.setSize(width, height, components);
    return true;
}
