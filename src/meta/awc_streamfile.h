#ifndef _AWC_STREAMFILE_H_
#define _AWC_STREAMFILE_H_
#include "deblock_streamfile.h"
#include "../util/endianness.h"

#define AWC_CODEC_PCM16LE 0x00
#define AWC_CODEC_PCM16BE 0x01
//      AWC_CODEC_FLT32LE? 0x02
//      AWC_CODEC_FLT32BE? 0x03
#define AWC_CODEC_IMA 0x04
#define AWC_CODEC_XMA2 0x05
//      AWC_CODEC_XWMA? 0x06
#define AWC_CODEC_MPEG 0x07
#define AWC_CODEC_VORBIS 0x08
//      AWC_CODEC_AAC? 0x09
//      AWC_CODEC_WMA? 0x0A
#define AWC_CODEC_OPUS_VBR 0x0B
#define AWC_CODEC_DSP_MEMORY 0x0C
#define AWC_CODEC_OPUS_CBR 0x0D
//      AWC_CODEC_? 0x0E
#define AWC_CODEC_ATRAC9 0x0F
#define AWC_CODEC_DSP_STREAMED 0x10
#define AWC_CODEC_MSADPCM_RIFF 0x11

#define AWC_MAX_MUSIC_STREAMS 24 // RDR2 has a hardcoded max of 12*2 layers (plus 1 for entry 0)
#define AWC_FRAME_SIZE 0x800
#define AWC_MAX_ENTRIES 65535 // arbitrary max (sometimes +1024)

/* ************************************************************************* */

typedef struct {
    int start_entry;            // inaccurate! (probably a remnant of RAGE-aud, later set to -1)
    int entries;
    int32_t stream_skip;
    int32_t stream_samples;
    int frame_count;
    uint32_t stream_size;      // size of this stream's data (not including padding)

    uint32_t frame_size;

    /* derived */
    uint32_t chunk_start;       // relative to block offset
    uint32_t chunk_size;        // size of this stream's data (may include padding) */
} awc_block_t;

typedef struct {
    int big_endian;
    uint8_t codec;
    int streams;
    uint32_t block_offset;
    awc_block_t blk[AWC_MAX_MUSIC_STREAMS];
} awc_block_info_t;

/* Block format:
 * - block header for all streams/channels (needed to find frame start)
 * - frames from stream 1
 * - ...
 * - frames from stream N
 * - usually there is padding between streams or blocks (0x00s or 0x97 in AT9)
 *
 * Header format:
 * - stream info (per stream)
 *   0x00: start entry/frame for that stream? (-1 in vorbis/opus-vbr, innacurate in MPEG/AT9, ? in XMA)
 *         Unlike RAGE-aud, this value isn't useful to calculate data offsets and possibly just broken/unused.
 *           ex. on block 0, ch0/1 have 0x02A9 frames, start entry is: ch0=0x0000, ch1=0x02AA (AT9) !! (would be 1 frame into ch2)
 *   0x04: entries/frames in this stream (may be different between streams)
 *         This refers to 1 logical chunk of N sub-frames
 *         MPEG padding works differently vs RAGE-aud too.
 *   0x08: samples to discard in the beginning of this block (MPEG/XMA2/Vorbis only?)
 *         When this is set, stream repeats XMA/MPEG super-frames from prev block. However discard doesn't seem to match
 *         repeated samples, and skip value may be smaller (ex. just 1152 skip samples but repeats make 4608 samples).
 *         So maybe they just skip data like we do below and don't actually use this value.
 *   0x0c: samples in stream (for MPEG/XMA2 can vary between streams)
 *         full samples without removing samples to discard
 *   (next fields only exists for MPEG, Vorbis/Opus-VBR or some IMA versions)
 *   0x10: (MPEG only, empty otherwise) close to number of frames but varies a bit?
 *   0x14: (MPEG only, empty otherwise) stream chunk size (not counting padding)
 * - seek table (entries for all streams, 1 per frame)
 *   0x00: global samples per frame in each block (for MPEG probably per full frame)
 *         (AT9 doesn't have a seek table as it's CBR)
 * - extra info (per stream, ATRAC9/DSP ony):
 *   0x00: "D11A"
 *   0x04: frame size
 *   0x06: frame samples
 *   0x08: flags? (0x0101=Opus-CBR, 0x0103=AT9, 0x0104=DSP)
 *   0x0a: sample rate
 *   0x0c: ATRAC9 config (repeated but same for all blocks) or "D11E" (Opus-CBR/DSP)
 *   0x10-0x70: padding with 0x77 (ATRAC9/Opus-CBR) or standard DSP header for original full file (DSP)
 * - padding up to data start, depending on codec (DSP/ATRAC9/Opus-CBR: none, others: aligned to 0x800)
 */
static bool read_awc_block(STREAMFILE* sf, awc_block_info_t* bi) {
    read_s32_t read_s32 = get_read_s32(bi->big_endian);
    read_u32_t read_u32 = get_read_u32(bi->big_endian);
    read_u16_t read_u16 = get_read_u16(bi->big_endian);

    uint32_t stream_entry_size, seek_entry_size, extra_entry_size, header_padding;
    uint32_t offset = bi->block_offset;
    int streams = bi->streams;

    /* read stupid block crap + derived info at once so hopefully it's a bit easier to understand */

    switch(bi->codec) {
        case AWC_CODEC_XMA2:
            stream_entry_size = 0x10;
            seek_entry_size = 0x04;
            extra_entry_size = 0x00;
            header_padding = 0x800;
            break;
        case AWC_CODEC_MPEG:
        case AWC_CODEC_VORBIS:
        case AWC_CODEC_OPUS_VBR:
            stream_entry_size = 0x18;
            seek_entry_size = 0x04;
            extra_entry_size = 0x00;
            header_padding = 0x800;
            break;
        case AWC_CODEC_OPUS_CBR:
        case AWC_CODEC_ATRAC9:
            stream_entry_size = 0x10;
            seek_entry_size = 0x00;
            extra_entry_size = 0x70;
            header_padding = 0x00;
            break;
        default:
            return false;
    }

    /* stream info table */
    for (int stream = 0; stream < bi->streams; stream++) {
        bi->blk[stream].start_entry       = read_s32(offset + 0x00, sf);
        bi->blk[stream].entries           = read_s32(offset + 0x04, sf);
        bi->blk[stream].stream_skip       = read_s32(offset + 0x08, sf);
        bi->blk[stream].stream_samples    = read_s32(offset + 0x0c, sf);
        if (bi->codec == AWC_CODEC_MPEG) {
            bi->blk[stream].frame_count   = read_s32(offset + 0x10, sf);
            bi->blk[stream].stream_size   = read_u32(offset + 0x14, sf);
        }

        // avoid weird offsets
        if (bi->blk[stream].entries < 0 || bi->blk[stream].entries >= AWC_MAX_ENTRIES)
            return false;
#if 0 
        // inaccurate
        if (bi->blk[ch].start_entry > bi->blk[ch].entries) 
            return false; 
#endif
        offset += stream_entry_size;
    }

    /* seek table */
    for (int stream = 0; stream < streams; stream++) {
        offset += bi->blk[stream].entries * seek_entry_size;
    }

    /* extra table and derived info */
    for (int stream = 0; stream < streams; stream++) {
        switch(bi->codec) {
            case AWC_CODEC_XMA2:
            case AWC_CODEC_VORBIS:
            case AWC_CODEC_OPUS_VBR:
                // each 'frame'/entry in Vorbis/Opus is actually N data frames then padding up to 0x800
                // (more or less like a big Ogg page or XMA 'frame'). sfx (non-blocked) also have it.
                bi->blk[stream].frame_size = AWC_FRAME_SIZE;
                bi->blk[stream].chunk_size = bi->blk[stream].entries * bi->blk[stream].frame_size;
                bi->blk[stream].stream_size = bi->blk[stream].chunk_size;
                break;
            case AWC_CODEC_MPEG:
                bi->blk[stream].frame_size = AWC_FRAME_SIZE; /* approximate but not used like RAGE-aud */
                bi->blk[stream].chunk_size = align_size_to_block(bi->blk[stream].stream_size, 0x10);
                //bi->blk[ch].stream_size = (pre-loaded);
                break;
            case AWC_CODEC_OPUS_CBR:
            case AWC_CODEC_ATRAC9:
                bi->blk[stream].frame_size = read_u16(offset + 0x04, sf);
                bi->blk[stream].chunk_size = bi->blk[stream].entries * bi->blk[stream].frame_size;
                bi->blk[stream].stream_size = bi->blk[stream].chunk_size;
                break;
            default:
                return false;
        }
        offset += extra_entry_size;
    }

    /* header done, move into data start */
    if (header_padding) {
        /* padding on the current size rather than file offset (block meant to be read into memory, probably) */
        uint32_t header_size = offset - bi->block_offset;
        offset = bi->block_offset + align_size_to_block(header_size, header_padding);
    }

    /* set frame starts per stream */
    for (int stream = 0; stream < streams; stream++) {
        bi->blk[stream].chunk_start = offset - bi->block_offset;
        offset += bi->blk[stream].chunk_size;
    }

    /* beyond this is padding until chunk_start */

    return true;
}

/* Detect skips by comparing from current stream's data start with prev block end.
 * This trashes the buffers (jumping blocks around) a bit, maybe could save last frames from each block.
 */
static bool is_mpeg_new_skip_stream(STREAMFILE* sf, awc_block_info_t* bi, uint32_t prev_offset, int stream) {
    if (!prev_offset) //shouldn't be possible
        return false;

    uint8_t curr_frame[AWC_FRAME_SIZE];
    uint32_t curr_offset = bi->block_offset + bi->blk[stream].chunk_start;
    read_streamfile(curr_frame, curr_offset, sizeof(curr_frame), sf);

    int frames = 0;
    int old_max_frames = 99;
    int new_max_frames = bi->blk[stream].stream_skip / 1152;
    uint32_t new_skip = 0;
    uint32_t old_skip = 0;

    /* read sub-frames until padding or end */
    int pos = 0x00;
    while (pos < sizeof(curr_frame) - 0x04) {
        if (frames == old_max_frames) // ???
            break;

        if (frames == new_max_frames) {
            // found new_skip but keep going to detect old_skip too
            new_skip = pos;
        }

        mpeg_frame_info info = {0};
        uint32_t header = get_u32be(curr_frame + pos);
        if (!mpeg_get_frame_info_h(header, &info)) // ???
            break;

        if (pos + info.frame_size > sizeof(curr_frame)) { // would cross over 0x800, so this frame doesn't count
            old_skip = pos;
            break;
        }

        pos += info.frame_size;
        frames++;
    }

    if (new_skip == 0 || old_skip == 0 || prev_offset < old_skip) // ???
        return false;

    // repeat_offset is where data ends so go back a bit (new_skip would be smaller but not sure about comparing blank frames)
    uint8_t prev_frame[AWC_FRAME_SIZE];
    size_t bytes = read_streamfile(prev_frame, prev_offset - old_skip, old_skip, sf);
    if (bytes != old_skip) // ???
        return false;

    bool is_old = memcmp(curr_frame, prev_frame, old_skip) == 0;

    return !is_old;
}

/* Detect newer skip seen in GTA5 (see get_block_repeated_size). Seemingly not detectable by header, sizes or MPEG data,
 * so compare stream starts with prev block. Some blocks have blank frames, so it can't be reliably detected block by block.
 */
static bool is_mpeg_new_skip(STREAMFILE* sf, uint32_t stream_offset, uint32_t stream_size, uint32_t block_size, int streams, uint8_t codec, bool big_endian) {
    int old_tests = 0;
    int max_tests = 5;

    // MPEG only
    if (codec != AWC_CODEC_MPEG)
        return false;
    if (streams >= AWC_MAX_MUSIC_STREAMS)
        return false;

    // RDR (oldest) doesn't set flag, but probably not reliable
    //if (!is_multichannel)
    //    return false;

    awc_block_info_t bi = {0};

    bi.big_endian = big_endian;
    bi.streams = streams;
    bi.codec = codec;
    bi.block_offset = stream_offset;

    uint32_t prev_offsets[AWC_MAX_MUSIC_STREAMS] = {0};
    while (bi.block_offset < stream_offset + stream_size) {
        if (!read_awc_block(sf, &bi)) {
            VGM_LOG("AWC: wrong block\n");
            return false;
        }

        for (int stream = 0; stream < streams; stream++) {
            if (bi.blk[stream].stream_skip == 0)
                continue;
            bool is_new = is_mpeg_new_skip_stream(sf, &bi, prev_offsets[stream], stream);

            // new style found: trustable so no need to check more
            if (is_new)
                return true;

            // old style found: due to potential blank frames do some more tests
            old_tests++;
            if (old_tests >= max_tests)
                return false;
        }

        // store where data from prev stream ends to test repeats
        for (int stream = 0; stream < streams; stream++) {
            prev_offsets[stream] = bi.block_offset + bi.blk[stream].chunk_start + bi.blk[stream].stream_size;
        }

        bi.block_offset += block_size;
    }

    // EOF reached (small old file or no skips)
    return false;
}

/* Find data that repeats in the beginning in the beginning of a new block at the end of last block.
 * When a new block starts there may be some repeated data + stream_skip (for seeking + encoder delay?).
 * Detect it so decoder may ignore it. */
static void update_block_size(STREAMFILE* sf, deblock_io_data* data, awc_block_info_t* bi, int stream) {

    if (bi->blk[stream].stream_skip == 0)
        return;

    uint32_t skip_size = 0;
    uint32_t padding_size = 0;
    switch(bi->codec) {
        case AWC_CODEC_XMA2:
        case AWC_CODEC_VORBIS:
            // when data repeats seems to clone the last (super-)frame
            skip_size = bi->blk[stream].frame_size;
            break;

        case AWC_CODEC_MPEG: {
            // First super-frame will repeat N VBR old sub-frames, without crossing frame_size.
            // - RDR/MaxP3 (older): N frames up to 0x800 (often 0x708 = 5 frames, as adding 1 more would make it >0x800).
            // - GTA5 (newer): matches 'skip' samples could be samples (3456 samples / 1152 = 3 frames = size 0x420)
            // Older versions behave like rage_aud and do set 'skip', but value doesn't match frames.
            bool is_new_mpeg = data->cfg.config;
            uint8_t frame[AWC_FRAME_SIZE] = {0};
            uint32_t offset = bi->block_offset + bi->blk[stream].chunk_start;

            read_streamfile(frame, offset, sizeof(frame), sf);

            int frames = 0;
            int max_frames = is_new_mpeg ? bi->blk[stream].stream_skip / 1152 : 99;

            // read sub-frames until padding or end
            skip_size = 0x00;
            while (skip_size < sizeof(frame) - 0x04) {
                if (frames == max_frames)
                    break;

                if (frame[skip_size] == 0x00) // possible?
                    break;

                mpeg_frame_info info = {0};
                uint32_t header = get_u32be(frame + skip_size);
                if (!mpeg_get_frame_info_h(header, &info)) // ?
                    return;

                if (skip_size + info.frame_size > sizeof(frame)) {
                    VGM_LOG("AWC: big skip at 0x%x\n", bi->block_offset + bi->blk[stream].chunk_start);
                    break;
                }
                skip_size += info.frame_size;

                frames++;
            }

            break;
        }

        case AWC_CODEC_OPUS_VBR: {
            // Similar to MPEG, skip only has a few Opus-VBR frames within first 0x800, usually 1~20.
            // An added problem is that 0x800 chunks are variable padded. For normal chunks, decoder can detect padding
            // start and skip to 0x800, but if part of the chunk is skipped in the streamfile sizes don't match anymore,
            // so padding is detected and removed here too.
            uint8_t frame[AWC_FRAME_SIZE] = {0};
            uint32_t offset = bi->block_offset + bi->blk[stream].chunk_start;

            read_streamfile(frame, offset, sizeof(frame), sf);

            int frames = 0;
            int skip_frames = bi->blk[stream].stream_skip / 960;

            // read sub-frames until padding or end
            int pos = 0x00;
            while (pos < sizeof(frame) - 0x02) {

                uint16_t frame_size = get_u16le(frame + pos);
                if (frame_size == 0x00) { // padding found
                    padding_size = 0x800 - (pos % 0x800);
                    break;
                }

                if (frame_size + 0x02 + pos > sizeof(frame)) {
                    VGM_LOG("AWC: big skip at 0x%x\n", bi->block_offset + bi->blk[stream].chunk_start);
                    break;
                }

                if (frames < skip_frames) {
                    skip_size += 0x02 + frame_size;
                }

                pos += 0x02 + frame_size;
                frames++;
            }

            return;
        }

        case AWC_CODEC_OPUS_CBR:
        case AWC_CODEC_ATRAC9:
        default: // shouldn't happen
            VGM_LOG("AWC: unknown skip %i in codec %x at 0x%x\n", bi->blk[stream].stream_skip, bi->codec, bi->block_offset + bi->blk[stream].chunk_start);
            return;
    }

    data->skip_size += skip_size;
    data->data_size -= skip_size;
    data->data_size -= padding_size;
}

static void block_callback(STREAMFILE *sf, deblock_io_data* data) {
    int stream = data->cfg.track_number;
    awc_block_info_t bi = {0};

    bi.big_endian = data->cfg.big_endian;
    bi.block_offset = data->physical_offset;
    bi.streams = data->cfg.track_count;
    bi.codec = data->cfg.track_type;

    if (bi.block_offset >= get_streamfile_size(sf))
        return;

    if (!read_awc_block(sf, &bi))
        return; //???

    data->block_size = data->cfg.chunk_size;
    data->skip_size = bi.blk[stream].chunk_start;
    data->data_size = bi.blk[stream].stream_size;

    update_block_size(sf, data, &bi, stream);
}

/* deblocks AWC blocks */
static STREAMFILE* setup_awc_streamfile(STREAMFILE* sf, uint32_t stream_offset, uint32_t stream_size, uint32_t block_size, int streams, int stream, uint8_t codec, bool big_endian, bool is_mpeg_new) {
    STREAMFILE* new_sf = NULL;
    deblock_config_t cfg = {0};

    if (streams <= 0 || streams > AWC_MAX_MUSIC_STREAMS || stream < 0 || stream >= streams)
        return NULL;

    cfg.track_number = stream;
    cfg.track_count = streams;
    cfg.stream_start = stream_offset;
    cfg.stream_size = stream_size;
    cfg.chunk_size = block_size;
    cfg.track_type = codec;
    cfg.big_endian = big_endian;
    cfg.config = is_mpeg_new;

    //cfg.physical_offset = stream_offset;
    //cfg.logical_size = awc_io_size(sf, &cfg); /* force init */
    cfg.block_callback = block_callback;

    new_sf = open_wrap_streamfile(sf);
    new_sf = open_io_deblock_streamfile_f(new_sf, &cfg);
    //new_sf = open_buffer_streamfile_f(new_sf, 0);
    return new_sf;
}

#endif
