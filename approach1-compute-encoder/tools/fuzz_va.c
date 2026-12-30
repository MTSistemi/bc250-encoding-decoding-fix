/* The VA-API side of the decoders under a fuzzer.
 *
 * With VA-API it is the application that reads the headers of a stream: the
 * driver gets structures full of numbers, and never the bytes they came from.
 * tools/fuzz_decoder.c cannot reach that way in, because it goes through our
 * own parsers. This one starts from the structures of a plain stream, lets the
 * fuzzer change any byte of them, and hands them over in the calls and in the
 * order the driver uses. Built and run by tools/fuzz_decoders.sh. */
#include "va_backend.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Three processors, as in fuzz_decoder.c. ⚠️ The thread sanitizer asks before it
 * is ready to look at anything itself. */
__attribute__((disable_sanitizer_instrumentation))
long sysconf(int name)
{
    if (name == _SC_NPROCESSORS_ONLN || name == _SC_NPROCESSORS_CONF) return 3;
    if (name == _SC_PAGESIZE) return 4096;
    return 200000;
}

/* What the decoders ask of the graphics card: a surface to write into. It is
 * exactly as big as the picture, so that one row too many is seen. */
static int surface_width, surface_height;
/* One for each picture being copied: two can be at the same time. */
static _Thread_local uint8_t *surface;

int gpu_compute_upload_nv12(gpu_context_t *ctx, gpu_image_t *image,
                            gpu_memory_t memory, const uint8_t *y, int y_pitch,
                            const uint8_t *uv, int uv_pitch, int w, int h)
{
    (void)ctx; (void)image; (void)memory;
    uint8_t *row = malloc((size_t)w);
    if (!row) return -1;
    for (int r = 0; r < h; r++) memcpy(row, y + (size_t)r * y_pitch, (size_t)w);
    for (int r = 0; r < h / 2; r++)
        memcpy(row, uv + (size_t)r * uv_pitch, (size_t)w);
    free(row);
    return 0;
}

uint8_t *gpu_compute_map_surface(gpu_context_t *ctx, gpu_image_t *image,
                                 gpu_memory_t memory,
                                 gpu_nv12_layout_t *layout, bool *unmap)
{
    (void)ctx; (void)image; (void)memory; (void)unmap;
    const uint32_t pitch = 2 * (uint32_t)surface_width;
    layout->y_pitch = layout->uv_pitch = pitch;
    layout->y_offset = 0;
    layout->uv_offset = (uint64_t)pitch * (uint32_t)surface_height;
    layout->total_size = layout->uv_offset * 3 / 2;
    surface = malloc(layout->total_size);
    return surface;
}

void gpu_compute_unmap_surface(gpu_context_t *ctx, gpu_memory_t memory, bool unmap)
{
    (void)ctx; (void)memory; (void)unmap;
    free(surface);
    surface = NULL;
}

void bc250_decode_finished(bc250_driver_data *data, VASurfaceID id, VAStatus st)
{
    (void)data; (void)id; (void)st;
}

struct input { const uint8_t *p; size_t n; };

static unsigned take(struct input *in)
{
    if (!in->n) return 0;
    in->n--;
    return *in->p++;
}

/* Changes to the bytes of a structure, as many as the input says. */
static void change(struct input *in, void *what, size_t size)
{
    for (unsigned k = take(in) & 15; k; k--) {
        const unsigned at = take(in) | take(in) << 8;
        ((uint8_t *)what)[at % size] = (uint8_t)take(in);
    }
}

typedef VAStatus (*render_t)(bc250_context *, bc250_buffer *);

/* As an application allocates it: exactly this big, so that a read past the
 * end is seen. */
static void give(bc250_context *c, render_t render, VABufferType type,
                 const void *what, size_t size)
{
    bc250_buffer b;
    memset(&b, 0, sizeof b);
    b.type = type;
    b.size = (unsigned)size;
    b.num_elements = 1;
    b.data = malloc(size ? size : 1);
    if (!b.data) return;
    memcpy(b.data, what, size);
    render(c, &b);
    free(b.data);
}

static size_t slice_bytes(struct input *in, const uint8_t **from)
{
    size_t n = take(in) | (size_t)take(in) << 8;
    if (n > in->n) n = in->n;
    *from = in->p;
    in->p += n;
    in->n -= n;
    return n;
}

static void one_h265(bc250_context *c, struct input *in, unsigned shape, int k)
{
    VAPictureParameterBufferHEVC p;
    memset(&p, 0, sizeof p);
    p.CurrPic.picture_id = 1 + (VASurfaceID)k;
    p.CurrPic.pic_order_cnt = k;
    for (int i = 0; i < 15; i++) {
        p.ReferenceFrames[i].picture_id = VA_INVALID_SURFACE;
        p.ReferenceFrames[i].flags = VA_PICTURE_HEVC_INVALID;
    }
    for (int i = 0; i < k && i < 4; i++) {
        p.ReferenceFrames[i].picture_id = (VASurfaceID)(k - i);
        p.ReferenceFrames[i].pic_order_cnt = k - 1 - i;
        p.ReferenceFrames[i].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
    }
    p.pic_width_in_luma_samples = (uint16_t)c->width;
    p.pic_height_in_luma_samples = (uint16_t)c->height;
    p.pic_fields.bits.chroma_format_idc = 1;
    p.pic_fields.bits.amp_enabled_flag = 1;
    p.pic_fields.bits.cu_qp_delta_enabled_flag = shape >> 2 & 1;
    p.pic_fields.bits.transform_skip_enabled_flag = 1;
    p.pic_fields.bits.weighted_pred_flag = shape >> 3 & 1;
    p.pic_fields.bits.entropy_coding_sync_enabled_flag = (shape & 3) == 1;
    p.pic_fields.bits.tiles_enabled_flag = (shape & 3) == 2;
    p.pic_fields.bits.scaling_list_enabled_flag = shape >> 4 & 1;
    p.pic_fields.bits.pcm_enabled_flag = shape >> 5 & 1;
    if ((shape & 3) == 2) p.num_tile_columns_minus1 = 1;
    p.bit_depth_luma_minus8 = p.bit_depth_chroma_minus8 = shape >> 6 & 2;
    p.pcm_sample_bit_depth_luma_minus1 = p.pcm_sample_bit_depth_chroma_minus1 = 7;
    p.log2_diff_max_min_luma_coding_block_size = 1 + (shape >> 6 & 1);
    p.log2_diff_max_min_transform_block_size = 2;
    p.max_transform_hierarchy_depth_inter = 1;
    p.max_transform_hierarchy_depth_intra = 1;
    p.slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag = 1;
    p.slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag = 1;
    p.slice_parsing_fields.bits.dependent_slice_segments_enabled_flag = 1;
    change(in, &p, sizeof p);
    give(c, bc250_hevc_dec_render, VAPictureParameterBufferType, &p, sizeof p);
    if (shape >> 4 & 1) {
        VAIQMatrixBufferHEVC q;
        memset(&q, 16, sizeof q);
        change(in, &q, sizeof q);
        give(c, bc250_hevc_dec_render, VAIQMatrixBufferType, &q, sizeof q);
    }
    for (unsigned n = 1 + (take(in) & 3); n; n--) {
        VASliceParameterBufferHEVC s;
        memset(&s, 0, sizeof s);
        const unsigned kind = take(in);
        s.slice_segment_address = kind >> 4;
        s.LongSliceFlags.fields.slice_type = k ? kind % 3 : 2;
        s.LongSliceFlags.fields.dependent_slice_segment_flag = kind >> 3 & 1;
        s.LongSliceFlags.fields.slice_sao_luma_flag = 1;
        s.LongSliceFlags.fields.slice_sao_chroma_flag = 1;
        s.LongSliceFlags.fields.slice_temporal_mvp_enabled_flag = 1;
        s.LongSliceFlags.fields.collocated_from_l0_flag = 1;
        s.LongSliceFlags.fields.slice_loop_filter_across_slices_enabled_flag = 1;
        memset(s.RefPicList, 0xff, sizeof s.RefPicList);
        for (int i = 0; i < k && i < 4; i++)
            s.RefPicList[0][i] = s.RefPicList[1][i] = (uint8_t)i;
        s.slice_data_byte_offset = 3;
        s.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
        const uint8_t *from;
        const size_t len = slice_bytes(in, &from);
        s.slice_data_size = (uint32_t)len;
        change(in, &s, sizeof s);
        give(c, bc250_hevc_dec_render, VASliceParameterBufferType, &s, sizeof s);
        give(c, bc250_hevc_dec_render, VASliceDataBufferType, from, len);
    }
    if (bc250_hevc_dec_check(c) == VA_STATUS_SUCCESS) {
        struct bc250_hevc_job *job = bc250_hevc_dec_take(
            c, p.CurrPic.picture_id, (gpu_image_t){0}, (gpu_memory_t){0});
        if (job) bc250_hevc_dec_submit(NULL, c, job);
    }
    bc250_hevc_dec_reset(c);
}

static void one_h264(bc250_context *c, struct input *in, unsigned shape, int k)
{
    VAPictureParameterBufferH264 p;
    memset(&p, 0, sizeof p);
    p.CurrPic.picture_id = 1 + (VASurfaceID)k;
    p.CurrPic.TopFieldOrderCnt = p.CurrPic.BottomFieldOrderCnt = 2 * k;
    for (int i = 0; i < 16; i++) {
        p.ReferenceFrames[i].picture_id = VA_INVALID_SURFACE;
        p.ReferenceFrames[i].flags = VA_PICTURE_H264_INVALID;
    }
    for (int i = 0; i < k && i < 4; i++) {
        p.ReferenceFrames[i].picture_id = (VASurfaceID)(k - i);
        p.ReferenceFrames[i].TopFieldOrderCnt =
            p.ReferenceFrames[i].BottomFieldOrderCnt = 2 * (k - 1 - i);
        p.ReferenceFrames[i].flags = VA_PICTURE_H264_SHORT_TERM_REFERENCE;
    }
    p.picture_width_in_mbs_minus1 = (uint16_t)(c->width / 16 - 1);
    p.picture_height_in_mbs_minus1 = (uint16_t)(c->height / 16 - 1);
    p.num_ref_frames = 4;
    p.seq_fields.bits.chroma_format_idc = 1;
    p.seq_fields.bits.frame_mbs_only_flag = 1;
    p.seq_fields.bits.direct_8x8_inference_flag = 1;
    p.pic_fields.bits.entropy_coding_mode_flag = shape & 1;
    p.pic_fields.bits.transform_8x8_mode_flag = shape >> 2 & 1;
    p.pic_fields.bits.weighted_pred_flag = shape >> 3 & 1;
    p.pic_fields.bits.weighted_bipred_idc = shape >> 4 & 1;
    p.pic_fields.bits.deblocking_filter_control_present_flag = 1;
    p.frame_num = (uint16_t)k;
    change(in, &p, sizeof p);
    give(c, bc250_dec_render, VAPictureParameterBufferType, &p, sizeof p);
    if (shape >> 5 & 1) {
        VAIQMatrixBufferH264 q;
        memset(&q, 16, sizeof q);
        change(in, &q, sizeof q);
        give(c, bc250_dec_render, VAIQMatrixBufferType, &q, sizeof q);
    }
    for (unsigned n = 1 + (take(in) & 3); n; n--) {
        VASliceParameterBufferH264 s;
        memset(&s, 0, sizeof s);
        const unsigned kind = take(in);
        s.first_mb_in_slice = kind >> 3;
        s.slice_type = k ? kind % 3 : 2;
        s.slice_data_bit_offset = 16;
        s.direct_spatial_mv_pred_flag = shape >> 6 & 1;
        for (int i = 0; i < 32; i++) {
            s.RefPicList0[i] = p.ReferenceFrames[k ? i % (k < 4 ? k : 4) : 0];
            s.RefPicList1[i] = s.RefPicList0[i];
        }
        s.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
        const uint8_t *from;
        const size_t len = slice_bytes(in, &from);
        s.slice_data_size = (uint32_t)len;
        change(in, &s, sizeof s);
        give(c, bc250_dec_render, VASliceParameterBufferType, &s, sizeof s);
        give(c, bc250_dec_render, VASliceDataBufferType, from, len);
    }
    c->current_render_target = p.CurrPic.picture_id;
    bc250_dec_decode(c, (gpu_image_t){0}, (gpu_memory_t){0});
    bc250_dec_reset(c);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct input in = { data, size };
    const unsigned first = take(&in), shape = take(&in);
    bc250_context *c = calloc(1, sizeof *c);
    if (!c) return 0;
    c->width = 16 * (1 + (int)(first >> 1 & 7));
    c->height = 16 * (1 + (int)(first >> 4 & 7));
    surface_width = c->width;
    surface_height = c->height;
    static gpu_context_t gpu;               /* only its address is used */
    const bool h265 = first & 1;
    if (h265) c->h265_dec = hevc_decoder_create(&gpu, c->width, c->height);
    else c->h264_dec = h264_decoder_create(&gpu, (uint32_t)c->width,
                                           (uint32_t)c->height);
    if (c->h265_dec || c->h264_dec)
        for (int k = 0; k < 6 && in.n; k++) {
            if (h265) one_h265(c, &in, shape, k);
            else one_h264(c, &in, shape, k);
        }
    /* In the order bc250_DestroyContext() does it. */
    bc250_hevc_async_stop(c->hevc_async);
    if (c->h265_dec) hevc_decoder_destroy(c->h265_dec);
    if (c->h264_dec) h264_decoder_destroy(c->h264_dec);
    bc250_dec_free(c);
    bc250_hevc_dec_free(c);
    free(c);
    return 0;
}
