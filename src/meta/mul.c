#include "meta.h"
#include "../layout/layout.h"
#include "../coding/coding.h"
#include "../util/endianness.h"
#include "../util/string_utils.h"
#include "mul_streamfile.h"

typedef enum { PSX, DSP, XBOX_IMA, CD_IMA, XMA1, FSB4 } mul_codec_t;

static off_t get_start_offset(STREAMFILE* sf);
static bool guess_codec(STREAMFILE* sf, off_t start_offset, int big_endian, int channels, mul_codec_t* p_codec, off_t* p_extra_offset);
static layered_layout_data* build_layered_mul(STREAMFILE* sf, off_t offset, int big_endian, VGMSTREAM* vgmstream, mul_codec_t codec);

/* .MUL - from Crystal Dynamics games [Legacy of Kain: Defiance (PS2), Tomb Raider Underworld (multi)] */
VGMSTREAM* init_vgmstream_mul(STREAMFILE* sf) {
    VGMSTREAM* vgmstream = NULL;
    off_t start_offset, coefs_offset = 0;
    int loop_flag, channel_count, sample_rate, num_samples, loop_start;
    int big_endian;
    mul_codec_t codec;
    read_u32_t read_u32;
    read_f32_t read_f32;


    /* checks */
    /* .mul: found in the exe/reversed names, used by the bigfile extractors (Gibbed.TombRaider)
     *       (some files have companion .mus/sam files but seem to be sequences/control stuff)
     * .emff: fake extension ('Eidos Music File Format') */
    if (!check_extensions(sf, "mul,emff"))
        return NULL;
    if (read_u32be(0x10,sf) != 0 ||
        read_u32be(0x14,sf) != 0 ||
        read_u32be(0x18,sf) != 0 ||
        read_u32be(0x1c,sf) != 0)
        return NULL;

    big_endian = guess_endian32(0x00, sf);
    read_u32 = big_endian ? read_u32be : read_u32le;
    read_f32 = big_endian ? read_f32be : read_f32le;

    sample_rate   = read_u32(0x00,sf);
    loop_start    = read_u32(0x04,sf); // -1 otherwise
    num_samples   = read_u32(0x08,sf);
    channel_count = read_u32(0x0C,sf);
    if (sample_rate < 8000 || sample_rate > 48000 || num_samples <= 0 || channel_count <= 0 || channel_count > 8)
        return NULL;

    // 0x20: flag when file has non-audio blocks (ignored by the layout)
    // 0x24: similar to 0x20, seems to flag as 0x20? (related to localized audio?)
    // 0x28: loop offset within audio data (not file offset)
    // 0x2c: flag? (0/1/4)
    // 0x30: value? (only when 0x20/0x24 flags are found
    // 0x34: file ID(?) in float (roughly 1.0~15000.0: 72.0, 3200.0, etc), or 0 in ~2008 games
    // 0x38: file ID(?) in ~2008 games (TR UW). TR Legends (2006) has it at 0x34 for 44100hz files and at 0x38 for 22050hz files (PS2?)
    // rest: channel config until ~0x100? Multiple 1.0f depending on the number of channels. Right after ID always is 1.0

    /* extra tests just in case (first channel config is always 1.0) */
    float check1 = read_f32(0x38,sf);
    float check2 = read_f32(0x3c,sf);
    if (!(check1 == 1.0f || check2 == 1.0))
        return NULL;

    loop_flag = (loop_start >= 0 && loop_start != 0xFFFFFFFF);

    start_offset = get_start_offset(sf);
    if (!start_offset) return NULL;

    if (!guess_codec(sf, start_offset, big_endian, channel_count, &codec, &coefs_offset))
        return NULL;


    /* build the VGMSTREAM */
    vgmstream = allocate_vgmstream(channel_count, loop_flag);
    if (!vgmstream) goto fail;

    vgmstream->meta_type = meta_MUL;
    vgmstream->sample_rate = sample_rate;
    vgmstream->num_samples = num_samples;
    vgmstream->loop_start_sample = loop_start;
    vgmstream->loop_end_sample = num_samples;
    vgmstream->codec_endian = big_endian;

    switch(codec) {
        case PSX:
            vgmstream->coding_type = coding_PSX;
            vgmstream->layout_type = layout_blocked_mul;
            break;

        case DSP:
            vgmstream->coding_type = coding_NGC_DSP;
            vgmstream->layout_type = layout_blocked_mul;

            dsp_read_coefs_be(vgmstream, sf, coefs_offset + 0x00, 0x2e);
            dsp_read_hist_be (vgmstream, sf, coefs_offset + 0x24, 0x2e);
            break;

        case XBOX_IMA:
            vgmstream->coding_type = coding_XBOX_IMA_mono;
            vgmstream->layout_type = layout_blocked_mul;
            break;

        case CD_IMA:
            vgmstream->coding_type = coding_CD_IMA;
            vgmstream->layout_type = layout_blocked_mul;
            break;

        case XMA1:
        case FSB4:
            vgmstream->layout_data = build_layered_mul(sf, start_offset, big_endian, vgmstream, codec);
            if (!vgmstream->layout_data) goto fail;
            //vgmstream->coding_type = coding_FFmpeg;
            vgmstream->layout_type = layout_layered;
            break;

        default:
            goto fail;
    }

    if (!vgmstream_open_stream(vgmstream, sf, start_offset))
        goto fail;
    return vgmstream;

fail:
    close_vgmstream(vgmstream);
    return NULL;
}

/* find first block with header info (probably hardcoded) */
static off_t get_start_offset(STREAMFILE* sf) {
    uint32_t test1, test2;

    /* earlier games */
    test1 = read_u32be(0x0800,sf);
    test2 = read_u32be(0x0804,sf);
    if ((test1 != 0 && test1 != 0xFFFFFFFF) || (test2 != 0 && test2 != 0xFFFFFFFF))
        return 0x800;

    /* later games */
    test1 = read_u32be(0x2000,sf);
    test2 = read_u32be(0x2004,sf);
    if ((test1 != 0 && test1 != 0xFFFFFFFF) || (test2 != 0 && test2 != 0xFFFFFFFF))
        return 0x2000;

    return 0;
}

/* format is very simple and seems to hardcode audio codecs, so we need some heuristics */
static bool guess_codec(STREAMFILE* sf, off_t start_offset, int big_endian, int channels, mul_codec_t* p_codec, off_t* p_extra_offset) {
    uint32_t (*read_u32)(off_t,STREAMFILE*);

    read_u32 = big_endian ? read_u32be : read_u32le;
    *p_extra_offset = 0;

    if (big_endian) {
        /* test DSP (GC/Wii): check known coef locations */

        // Tomb Raider Legend (GC)
        if (read_u32be(0xC8,sf) != 0) {
            *p_codec = DSP;
            *p_extra_offset = 0xC8;
            return true;
        }

        // Tomb Raider Anniversary (Wii)
        if (read_u32be(0xCC,sf) != 0) {
            *p_codec = DSP;
            *p_extra_offset = 0xCC;
            return true;
        }

        // Tomb Raider Underworld (Wii)
        if (read_u32be(0x2D0,sf) != 0) {
            *p_codec = DSP;
            *p_extra_offset = 0x2D0;
            return true;
        }

        //if (ps_check_format(sf, 0x820, 0x100))
        // may be PS3/X360, tested below [Tomb Raider 7 (PS3)]
    }

    {
        int i;
        off_t offset = start_offset;
        size_t file_size = get_streamfile_size(sf);
        size_t frame_size;

        /* check first valid audio frame */
        while (offset < file_size) {
            uint32_t block_type = read_u32(offset+0x00, sf);
            uint32_t block_size = read_u32(offset+0x04, sf);
            uint32_t data_size  = read_u32(offset+0x10, sf);

            if (block_type == 0xFFFFFFFF || block_size == 0xFFFFFFFF || data_size == 0xFFFFFFFF)
                return 0;

            if (block_type != 0x00) {
                offset += 0x10 + block_size;
                continue; // not audio
            }

            // test FSB4 header
            if (is_id32be(offset + 0x10, sf, "FSB4") || is_id32be(offset + 0x20, sf, "FSB4")) {
                *p_codec = FSB4;
                return true;
            }

            // test XMA1 (X360): has sub-blocks of 0x800 per channel
            if (block_size == 0x810 * channels) {
                for (i = 0; i < channels; i++) {
                    off_t test_offset = offset + 0x10 + 0x810*i;
                    if (read_u32(test_offset + 0x00, sf) != 0x800 || // XMA packet size
                        read_u32(test_offset + 0x10, sf) != 0x08000000) // XMA packet first header
                        break;
                }
                if (i == channels) {
                    *p_codec = XMA1;
                    return true;
                }
            }

            // test PS-ADPCM (PS2/PSP): flag is always 2 in .mul
            frame_size = 0x10;
            for (i = 0; i < data_size / frame_size; i++) {
                uint32_t frame_offset = offset + 0x20 + frame_size * i;
                if (read_u8(frame_offset + 0x01, sf) != 0x02)
                    break;
            }
            if (i == data_size / frame_size) {
                *p_codec = PSX;
                return true;
            }

            // test IMA (PC/Xbox): reserved frame header value is always 0
            bool has_byte0 = false;
            bool has_nibble0 = false;
            frame_size = 0x24;
            for (i = 0; i < data_size / frame_size; i++) {
                uint32_t frame_offset = offset + 0x20 + frame_size * i;
                if (read_u8(frame_offset + 0x03, sf) != 0x00)
                    break;
                // extra to detect IMA subtype
                uint8_t byte0 = read_u8(frame_offset + 0x04, sf);
                if (byte0 != 0)
                    has_byte0 = true;
                if ((byte0 & 0x0F) != 0)
                    has_nibble0 = true;
            }
            if (i == data_size / frame_size) {
                // skip blocks that aren't useful to detect CD/XBOX-IMA
                if (!has_byte0) {
                    offset += 0x10 + block_size;
                    continue;
                }

                // PC games (ex. Legacy of Kain: Defiance, Tomb Raider: Legend) use CD-IMA while XBOX uses XBOX-IMA. Both are
                // very similar but CD-IMA's first nibble per frame is always 0 (has glitches if decoded as XBOX-IMA).
                // However, Legacy of Kain: Defiance Remastered PC also uses XBOX-IMA (as seen in .exe), probably CD-IMA was
                // dropped since it was implemented with complex intrinsics that don't port well.
                *p_codec = has_nibble0 ? XBOX_IMA : CD_IMA;
                return true;
            }

            break;
        }
    }

    return false;
}


/* MUL contain one XMA1/FSB streams per channel so we need the usual voodoo */
static layered_layout_data* build_layered_mul(STREAMFILE* sf, off_t offset, int big_endian, VGMSTREAM* vgmstream, mul_codec_t codec) {
    layered_layout_data* data = NULL;
    STREAMFILE* temp_sf = NULL;
    int layers = vgmstream->channels;


    /* init layout */
    data = init_layout_layered(layers);
    if (!data) goto fail;

    for (int i = 0; i < layers; i++) {

        switch(codec) {
#ifdef VGM_USE_FFMPEG
            case XMA1: {
                size_t stream_size;
                int layer_channels = 1;

                temp_sf = setup_mul_streamfile(sf, offset, big_endian, i, layers, NULL);
                if (!temp_sf) goto fail;

                stream_size = get_streamfile_size(temp_sf);

                /* build the layer VGMSTREAM */
                data->layers[i] = allocate_vgmstream(layer_channels, 0);
                if (!data->layers[i]) goto fail;

                data->layers[i]->sample_rate = vgmstream->sample_rate;
                data->layers[i]->num_samples = vgmstream->num_samples;

                data->layers[i]->codec_data = init_ffmpeg_xma1_raw(temp_sf, 0x00, stream_size, data->layers[i]->channels, data->layers[i]->sample_rate, 0);
                if (!data->layers[i]->codec_data) goto fail;
                data->layers[i]->coding_type = coding_FFmpeg;
                data->layers[i]->layout_type = layout_none;

                data->layers[i]->stream_size = stream_size;

                xma_fix_raw_samples(data->layers[i], temp_sf, 0x00,stream_size, 0, 0,0); /* ? */
                break;
            }
#endif
            case FSB4: { /* FSB4 w/ mono MP3 [Tomb Raider 8 (PS3), Avengers (PC)] */
                temp_sf = setup_mul_streamfile(sf, offset, big_endian, i, layers, "fsb");
                if (!temp_sf) goto fail;

                data->layers[i] = init_vgmstream_fsb(temp_sf);
                if (!data->layers[i]) goto fail;
                break;
            }

            default:
                goto fail;
        }

        close_streamfile(temp_sf);
        temp_sf = NULL;
    }

    if (!setup_layout_layered(data))
        goto fail;

    vgmstream->coding_type = data->layers[0]->coding_type;
    return data;

fail:
    close_streamfile(temp_sf);
    free_layout_layered(data);
    return NULL;
}
