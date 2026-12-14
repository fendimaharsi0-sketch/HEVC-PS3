/*
 * PlayStation 3 Cell SPU HEVC Loop-Filter ABI (Internal FFmpeg Bridge)
 *
 * Layout-identical to `hevc_spu_job.h` / `ps3_hevc_spu.h` in Movian PS3.
 */
#ifndef AVCODEC_HEVC_PS3_HEVC_HOOKS_H
#define AVCODEC_HEVC_PS3_HEVC_HOOKS_H

#include <stdint.h>

typedef struct PS3HevcDeblockCtb {
    int16_t beta_offset;
    int16_t tc_offset;
} PS3HevcDeblockCtb;

typedef struct PS3HevcSaoCtb {
    int16_t offset_val[3][5];
    uint8_t type_idx[3];
    uint8_t band_position[3];
    uint8_t eo_class[3];
    uint8_t filter_slice_edges;
    int32_t slice_addr;
    int32_t tile_id;
} __attribute__((aligned(16))) PS3HevcSaoCtb;

typedef struct PS3HevcFrameDesc {
    uint32_t width;
    uint32_t height;
    uint32_t ctb_width;
    uint32_t ctb_height;
    uint32_t log2_ctb_size;
    uint32_t log2_min_cb_size;
    uint32_t log2_min_pu_size;
    uint32_t min_cb_width;
    uint32_t min_pu_width;
    uint32_t min_pu_height;
    uint32_t bs_width;
    uint32_t bit_depth;
    uint32_t pixel_shift;
    uint32_t chroma_format_idc;

    uint32_t pcmf;
    uint32_t tiles_enabled;
    uint32_t loop_filter_across_tiles;
    int32_t  cb_qp_offset;
    int32_t  cr_qp_offset;

    uint32_t do_deblock;
    uint32_t do_sao;

    uint8_t *data[3];
    int32_t  linesize[3];

    const uint8_t *vertical_bs;
    const uint8_t *horizontal_bs;
    const int8_t  *qp_y_tab;
    const uint8_t *is_pcm;

    const PS3HevcDeblockCtb *deblock_ctbs;
    const PS3HevcSaoCtb     *sao_ctbs;
} PS3HevcFrameDesc;

enum {
    PS3_REC_OP_END   = 0,
    PS3_REC_OP_INTER = 1,
    PS3_REC_OP_INTRA = 2,
    PS3_REC_OP_TU    = 3,
    PS3_REC_OP_PCM   = 4,
};

enum {
    PS3_TU_KIND_IDCT_DC   = 0,
    PS3_TU_KIND_DST4      = 1,
    PS3_TU_KIND_IDCT      = 2,
    PS3_TU_KIND_TSKIP     = 3,
    PS3_TU_KIND_TSKIP_ROT = 4,
    PS3_TU_KIND_BYPASS    = 5,
    PS3_TU_KIND_SPARSE    = 6,
};

#define PS3_REC_MAX_REFS     16
#define PS3_REC_MAX_SLICE_WP 16

typedef struct PS3HevcCtuEntry {
    uint32_t off;
    uint32_t bytes;
} PS3HevcCtuEntry;

typedef struct PS3HevcSliceWp {
    int32_t luma_log2_denom;
    int32_t chroma_log2_denom;
    int16_t luma_weight[2][16];
    int16_t luma_offset[2][16];
    int16_t chroma_weight[2][16][2];
    int16_t chroma_offset[2][16][2];
} __attribute__((aligned(16))) PS3HevcSliceWp;

typedef struct PS3HevcReconHdr {
    uint64_t ref_ea[PS3_REC_MAX_REFS][3];
    int32_t  ref_ls[PS3_REC_MAX_REFS][3];
    uint32_t num_refs;
    uint32_t num_slices;
    uint32_t intra_smoothing_disabled;
    uint32_t strong_intra_smoothing;
    uint32_t pad[2];
    PS3HevcSliceWp wp[PS3_REC_MAX_SLICE_WP];
} __attribute__((aligned(128))) PS3HevcReconHdr;

typedef struct PS3HevcRecInter {
    uint8_t  op;
    uint8_t  flags;
    uint8_t  ref0;
    uint8_t  ref1;
    uint8_t  x0;
    uint8_t  y0;
    uint8_t  w;
    uint8_t  h;
    int16_t  mv0x;
    int16_t  mv0y;
    int16_t  mv1x;
    int16_t  mv1y;
    uint16_t slice_idx;
    uint8_t  ref_idx0;
    uint8_t  ref_idx1;
} PS3HevcRecInter;

typedef struct PS3HevcRecIntra {
    uint8_t  op;
    uint8_t  c_idx;
    uint8_t  x0;
    uint8_t  y0;
    uint8_t  log2_sz;
    uint8_t  mode;
    uint8_t  cand_mask;
    uint8_t  pad;
    uint16_t bl_size;
    uint16_t tr_size;
} PS3HevcRecIntra;

typedef struct PS3HevcRecTu {
    uint8_t  op;
    uint8_t  c_idx;
    uint8_t  x0;
    uint8_t  y0;
    uint8_t  log2_sz;
    uint8_t  kind;
    uint8_t  col_limit;
    uint8_t  nz_rows;
    int16_t  dc_val;
    uint8_t  rdpcm_mode;
    uint8_t  pad;
} PS3HevcRecTu;

typedef struct PS3HevcRecPcm {
    uint8_t  op;
    uint8_t  x0;
    uint8_t  y0;
    uint8_t  log2_cb;
    uint8_t  pad[4];
} PS3HevcRecPcm;

typedef struct PS3HevcReconDesc {
    uint32_t width;
    uint32_t height;
    uint32_t ctb_width;
    uint32_t ctb_height;
    uint32_t log2_ctb_size;
    uint32_t bit_depth;
    uint32_t pixel_shift;
    uint32_t chroma_format_idc;
    uint8_t *data[3];
    int32_t  linesize[3];
    const PS3HevcReconHdr *hdr;
    const uint8_t         *rec_buf;
    uint32_t               rec_bytes;
    const PS3HevcCtuEntry *ctu_tab;
    uint32_t               async_mode;
    uint32_t               has_filter;
    PS3HevcFrameDesc       filter_desc;
    const void            *cur_avframe;
    const void *const     *ref_avframes;
} PS3HevcReconDesc;

typedef struct PS3HevcEntEntry {
    uint32_t off;
    uint32_t size;
} PS3HevcEntEntry;

typedef struct PS3HevcEntRpl {
    int32_t list[16];
    uint8_t is_lt[16];
    uint8_t slot[16];
    uint8_t nb_refs;
    uint8_t pad[15];
} PS3HevcEntRpl;

typedef struct PS3HevcEntSl {
    uint8_t sl[4][6][64];
    uint8_t sl_dc[2][6];
    uint8_t pad[4];
} PS3HevcEntSl;

typedef struct PS3HevcEntDesc {
    uint32_t width;
    uint32_t height;
    uint32_t ctb_width;
    uint32_t ctb_height;
    uint32_t log2_ctb_size;
    uint32_t log2_min_cb_size;
    uint32_t log2_min_pu_size;
    uint32_t min_cb_width;
    uint32_t min_pu_width;
    uint32_t min_pu_height;
    uint32_t log2_min_tb_size;
    uint32_t min_tb_width;
    uint32_t bs_width;
    uint32_t bit_depth;
    uint32_t pixel_shift;
    uint32_t chroma_format_idc;
    uint32_t qp_bd_offset;
    uint32_t max_tr_depth_intra;
    uint32_t max_tr_depth_inter;
    uint32_t log2_max_trafo_size;
    uint32_t log2_max_transform_skip_block_size;

    uint8_t pcm_enabled;
    uint8_t log2_min_pcm_cb_size;
    uint8_t log2_max_pcm_cb_size;
    uint8_t pcm_bit_depth;
    uint8_t pcm_bit_depth_chroma;
    uint8_t pcm_loop_filter_disabled;
    uint8_t amp_enabled;
    uint8_t sao_enabled;
    uint8_t scaling_list_enabled;
    uint8_t sign_data_hiding_flag;
    uint8_t transform_skip_enabled_flag;
    uint8_t transform_skip_rotation_enabled;
    uint8_t transform_skip_context_enabled;
    uint8_t implicit_rdpcm_enabled;
    uint8_t explicit_rdpcm_enabled;
    uint8_t persistent_rice_adaptation_enabled;
    uint8_t transquant_bypass_enable_flag;
    uint8_t cu_qp_delta_enabled_flag;
    uint8_t diff_cu_qp_delta_depth;
    uint8_t entropy_coding_sync_enabled_flag;
    uint8_t weighted_pred_flag;
    uint8_t weighted_bipred_flag;
    uint8_t log2_parallel_merge_level;
    uint8_t cabac_bypass_alignment_enabled_flag;

    int8_t  pps_cb_qp_offset;
    int8_t  pps_cr_qp_offset;
    int8_t  log2_sao_offset_scale_luma;
    int8_t  log2_sao_offset_scale_chroma;
    int8_t  chroma_qp_offset_list_len_minus1;
    int8_t  cb_qp_offset_list[6];
    int8_t  cr_qp_offset_list[6];

    uint8_t slice_type;
    uint8_t cabac_init_flag;
    uint8_t mvd_l1_zero_flag;
    uint8_t slice_temporal_mvp_enabled_flag;
    uint8_t collocated_list;
    uint8_t collocated_ref_idx;
    uint8_t max_num_merge_cand;
    uint8_t slice_sao_flag[3];
    uint8_t disable_deblocking_filter_flag;
    uint8_t slice_loop_filter_across_slices_enabled_flag;
    uint8_t cu_chroma_qp_offset_enabled_flag;
    uint8_t is_ref_frame;
    int8_t  slice_qp;
    int8_t  slice_cb_qp_offset;
    int8_t  slice_cr_qp_offset;
    int8_t  beta_offset;
    int8_t  tc_offset;
    int8_t  has_colocated_ref;
    uint8_t diff_cu_chroma_qp_offset_depth;

    int32_t poc;
    int32_t col_poc;

    const uint8_t         *nal_data;
    uint32_t               nal_size;
    const PS3HevcEntEntry *entries;
    uint32_t               num_entry_points;

    uint8_t               *rec_buf;
    uint32_t               rec_row_stride;
    PS3HevcCtuEntry       *ctu_tab;
    uint8_t               *vertical_bs;
    uint8_t               *horizontal_bs;
    int8_t                *qp_y_tab;
    uint8_t               *is_pcm;
    PS3HevcSaoCtb         *sao_ctbs;
    PS3HevcDeblockCtb     *deblock_ctbs;
    void                  *mv_col16_out;
    const void            *mv_col16_in;
    const PS3HevcEntSl    *sl;

    PS3HevcEntRpl rpl[2];
    PS3HevcEntRpl col_rpl[2];
} PS3HevcEntDesc;

#endif /* AVCODEC_HEVC_PS3_HEVC_HOOKS_H */
