/*
 *  Copyright (C) 2007-2015 Lonelycoder AB
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *  This program is also available under a commercial proprietary license.
 *  For more information, contact andreas@lonelycoder.com
 */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/**
 * PSL1GHT v2 RSX Subsystem Headers:
 * Supplies hardware command buffer interfaces, NV40/G70 GCM register controls,
 * and offline-compiled shader introspection bindings.
 */
#include <rsx/gcm_sys.h>
#include <rsx/rsx.h>
#include <rsx/rsx_program.h>
#include <rsx/commands.h>
#include <rsx/nv40.h>

#include "glw.h"
#include "glw_renderer.h"
#include "fileaccess/fileaccess.h"

#define RSX_TRACE(fmt...) // TRACE(TRACE_DEBUG, "RSX", fmt)

extern s32 rsxContextCallback(gcmContextData *context, u32 count);


/**
 * 4x4 Identity matrix in row-major layout for eyespace rendering passes
 */
static float identitymtx[16] = {
  1.0f, 0.0f, 0.0f, 0.0f,
  0.0f, 1.0f, 0.0f, 0.0f,
  0.0f, 0.0f, 1.0f, 0.0f,
  0.0f, 0.0f, 0.0f, 1.0f
};

/**
 * @brief Helper to resolve vertex program constant register index by uniform name.
 *
 * Searches the compiled vertex program constant table for a matching identifier
 * and retrieves the hardware constant register index.
 *
 * @param vp Pointer to the compiled vertex program structure.
 * @param name Null-terminated uniform identifier string.
 * @return int Hardware constant index on success, or -1 if unresolved.
 *
 * @complexity Time: O(K) where K is number of uniforms in shader. Space: O(1).
 */
static int
vp_get_vector_const(const rsxVertexProgram *vp, const char *name)
{
  rsxProgramConst *c = rsxVertexProgramGetConst(vp, name);
  return c != NULL ? (int)c->index : -1;
}

/**
 * @brief Loads a compiled RSXS (rsx-cgc) vertex shader from the dataroot bundle.
 *
 * Reads the big-endian rsxShaderProgram binary produced by rsx-cgc -bin, validates
 * the container header, extracts microcode references, and caches uniform/attribute
 * register indices for dispatch.
 *
 * @param filename File basename within dataroot://res/shaders/rsx/ (e.g. "v1.vp").
 * @return rsx_vp_t* Allocated vertex shader descriptor or NULL on failure.
 */
static rsx_vp_t *
load_vp(const char *filename)
{
  char errmsg[100];
  buf_t *b;
  char url[512];

  snprintf(url, sizeof(url), "dataroot://res/shaders/rsx/%s", filename);

  /* Load compiled RSXS shader binary from file access VFS */
  if((b = fa_load(url, FA_LOAD_ERRBUF(errmsg, sizeof(errmsg)), NULL)) == NULL) {
    TRACE(TRACE_ERROR, "glw", "Unable to load shader %s -- %s\n", url, errmsg);
    return NULL;
  }

  if(b->b_size < sizeof(rsxShaderProgram)) {
    TRACE(TRACE_ERROR, "glw", "Vertex shader %s is too small (%zu bytes)\n", url, b->b_size);
    buf_release(b);
    return NULL;
  }

  const rsxShaderProgram *hdr = (const rsxShaderProgram *)b->b_ptr;
  if(hdr->magic != RSX_SHADER_MAGIC ||
     hdr->version != RSX_SHADER_VERSION ||
     hdr->profile != RSX_SHADER_VERTEX ||
     hdr->size < sizeof(rsxShaderProgram) ||
     hdr->size > b->b_size) {
    TRACE(TRACE_ERROR, "glw", "Invalid RSXS vertex shader %s (magic=0x%08x ver=%u prof=%u size=%u/%zu)\n",
          url, hdr->magic, hdr->version, hdr->profile, hdr->size, b->b_size);
    buf_release(b);
    return NULL;
  }

  rsxVertexProgram *vp = malloc(hdr->size);
  if(vp != NULL)
    memcpy(vp, b->b_ptr, hdr->size);
  buf_release(b);
  if(vp == NULL)
    return NULL;

  rsx_vp_t *rvp = calloc(1, sizeof(rsx_vp_t));
  if(rvp == NULL) {
    free(vp);
    return NULL;
  }

  rvp->rvp_binary = vp;

  /* Extract microcode pointer and byte length */
  rsxVertexProgramGetUCode(vp, &rvp->rvp_ucode, &rvp->rvp_ucode_size);

  /* Cache vertex program uniform register indices */
  rvp->rvp_u_modelview    = vp_get_vector_const(vp, "u_modelview");
  rvp->rvp_u_color        = vp_get_vector_const(vp, "u_color");
  rvp->rvp_u_color_offset = vp_get_vector_const(vp, "u_color_offset");
  rvp->rvp_u_blur         = vp_get_vector_const(vp, "u_blur");

  /* Cache vertex program attribute input slot indices */
  rvp->rvp_a_position = rsxVertexProgramGetAttribIndex(vp, "a_position");
  rvp->rvp_a_color    = rsxVertexProgramGetAttribIndex(vp, "a_color");
  rvp->rvp_a_texcoord = rsxVertexProgramGetAttribIndex(vp, "a_texcoord");

  return rvp;
}

/**
 * @brief Loads a compiled RSXS (rsx-cgc) fragment shader from the dataroot bundle.
 *
 * Reads the big-endian rsxShaderProgram binary produced by rsx-cgc -bin, validates
 * the container header, uploads microcode into 256-byte aligned RSX GDDR3 VRAM,
 * and caches uniform descriptors and sampler unit indices.
 *
 * @param gr Graphics root context pointer.
 * @param filename File basename within dataroot://res/shaders/rsx/ (e.g. "f_tex.fp").
 * @return rsx_fp_t* Allocated fragment shader descriptor or NULL on failure.
 */
static rsx_fp_t *
load_fp(glw_root_t *gr, const char *filename)
{
  char errmsg[100];
  buf_t *b;
  char url[512];

  snprintf(url, sizeof(url), "dataroot://res/shaders/rsx/%s", filename);

  if((b = fa_load(url, FA_LOAD_ERRBUF(errmsg, sizeof(errmsg)), NULL)) == NULL) {
    TRACE(TRACE_ERROR, "glw", "Unable to load shader %s -- %s\n", url, errmsg);
    return NULL;
  }

  if(b->b_size < sizeof(rsxShaderProgram)) {
    TRACE(TRACE_ERROR, "glw", "Fragment shader %s is too small (%zu bytes)\n", url, b->b_size);
    buf_release(b);
    return NULL;
  }

  const rsxShaderProgram *hdr = (const rsxShaderProgram *)b->b_ptr;
  if(hdr->magic != RSX_SHADER_MAGIC ||
     hdr->version != RSX_SHADER_VERSION ||
     hdr->profile != RSX_SHADER_FRAGMENT ||
     hdr->size < sizeof(rsxShaderProgram) ||
     hdr->size > b->b_size) {
    TRACE(TRACE_ERROR, "glw", "Invalid RSXS fragment shader %s (magic=0x%08x ver=%u prof=%u size=%u/%zu)\n",
          url, hdr->magic, hdr->version, hdr->profile, hdr->size, b->b_size);
    buf_release(b);
    return NULL;
  }

  rsxFragmentProgram *fp = malloc(hdr->size);
  if(fp != NULL)
    memcpy(fp, b->b_ptr, hdr->size);
  buf_release(b);
  if(fp == NULL)
    return NULL;

  /* Query microcode pointer and length */
  void *ucode = NULL;
  uint32_t ucode_size = 0;
  rsxFragmentProgramGetUCode(fp, &ucode, &ucode_size);
  if(ucode == NULL || ucode_size == 0) {
    TRACE(TRACE_ERROR, "glw", "Fragment shader %s has empty microcode\n", url);
    free(fp);
    return NULL;
  }

  /* Allocate 256-byte aligned memory in RSX GDDR3 VRAM for fragment shader microcode */
  int offset = rsx_alloc(ucode_size, 256);
  if(offset == -1) {
    TRACE(TRACE_ERROR, "glw", "Unable to allocate RSX VRAM for shader %s", url);
    free(fp);
    return NULL;
  }

  uint32_t *buf = rsx_to_ppu(offset);
  memcpy(buf, ucode, ucode_size);

  /* Hardware memory barrier: guarantee microcode stores are globally visible prior to GPU execution */
  __asm__ volatile("sync" ::: "memory");

  rsx_fp_t *rfp = calloc(1, sizeof(rsx_fp_t));
  if(rfp == NULL) {
    rsx_free(offset, ucode_size);
    free(fp);
    return NULL;
  }

  rfp->rfp_binary = fp;
  rfp->rfp_rsx_location = offset;
  rfp->rfp_ucode_size = ucode_size;

  /* Resolve uniform parameter pointers for microcode uniform patching */
  rfp->rfp_u_color        = rsxFragmentProgramGetConst(fp, "u_color");
  rfp->rfp_u_color_matrix = rsxFragmentProgramGetConst(fp, "u_colormtx");
  rfp->rfp_u_blend        = rsxFragmentProgramGetConst(fp, "u_blend");
  rfp->rfp_u_cc_params    = rsxFragmentProgramGetConst(fp, "u_cc_params");
  rfp->rfp_u_cc_extra     = rsxFragmentProgramGetConst(fp, "u_cc_extra");
  rfp->rfp_u_cc_texel     = rsxFragmentProgramGetConst(fp, "u_cc_texel");

  /* Cache texture sampler binding attribute indices */
  for(int i = 0; i < 6; i++) {
    char name[8];
    snprintf(name, sizeof(name), "u_t%d", i);
    rfp->rfp_texunit[i] = rsxFragmentProgramGetAttribIndex(fp, name);
  }

  return rfp;
}

/**
 * @brief Directly emits NV40 vertex program constants into the RSX command stream.
 *
 * Bypasses the defective remainder loop in librsx.a's rsxSetVertexProgramConstants,
 * which erroneously performs fctidz (float-to-integer conversion) on remainder counts
 * (< 32 floats), corrupting modelview matrices, colors, offsets, and projection parameters.
 *
 * In NV40/G70 GCM architecture, vertex program constants are uploaded via register
 * NV40TCL_VP_UPLOAD_CONST_ID (0x1efc). The method packet format consists of:
 * - Header word: ((num_words + 1) << 18) | NV40TCL_VP_UPLOAD_CONST_ID
 * - Start index: target constant vector register index (start)
 * - Payload words: raw IEEE-754 32-bit floating point components
 *
 * @param ctx Pointer to active GCM context descriptor.
 * @param start Starting hardware constant vector register index.
 * @param values Pointer to 4-component float vector array.
 * @param num_vectors Number of 4-float vectors to upload.
 *
 * Complexity:
 * - Time Complexity: O(num_vectors) memory copy.
 * - Space Complexity: O(1) stack allocation.
 */
static inline void
glw_rsx_set_vp_constant_4f(gcmContextData *ctx, u32 start, const float *values, u32 num_vectors)
{
  /* Validate register start offset, values pointer, and vector count against unmapped constants */
  if(unlikely(start == (u32)-1 || values == NULL || num_vectors == 0))
    return;

  while(num_vectors > 0) {
    /* NV40 constant upload registers accommodate batches of up to 8 vectors (32 floats) */
    const u32 batch_vectors = num_vectors > 8 ? 8 : num_vectors;
    const u32 num_floats = batch_vectors * 4;
    const u32 total_words = 1 + 1 + num_floats; /* header + start index + float payload */

    if(unlikely(ctx->current + total_words > ctx->end)) {
      if(rsxContextCallback(ctx, total_words) != 0)
        return;
    }

    /* Method packet header specifying constant count + 1 and target register NV40TCL_VP_UPLOAD_CONST_ID */
    *(ctx->current++) = ((num_floats + 1) << 18) | NV40TCL_VP_UPLOAD_CONST_ID;

    /* Start vector constant register index */
    *(ctx->current++) = start;

    /* Copy raw IEEE-754 32-bit floats directly into command buffer without numeric conversion */
    memcpy(ctx->current, values, num_floats * sizeof(float));
    ctx->current += num_floats;

    start += batch_vectors;
    values += num_floats;
    num_vectors -= batch_vectors;
  }
}

/**
 * @brief Activates a vertex program on the RSX command stream if not already active.
 *
 * Loads the vertex program ucode instruction block into the RSX hardware using
 * rsxLoadVertexProgramBlock, and uploads all internal shader constants directly
 * via glw_rsx_set_vp_constant_4f. This prevents librsx's rsxLoadVertexProgram from
 * routing internal constants through rsxSetVertexProgramConstants where fctidz truncates
 * the 3D projection matrix.
 *
 * @param root Graphics root context pointer.
 * @param rvp Vertex program to activate.
 *
 * Complexity:
 * - Time Complexity: O(U + C) where U is ucode instructions and C is constant count.
 * - Space Complexity: O(1) stack allocation.
 */
static void
rsx_set_vp(glw_root_t *root, rsx_vp_t *rvp)
{
  if(root->gr_be.be_vp_current == rvp)
    return;

  root->gr_be.be_vp_current = rvp;

  const rsxVertexProgram *vp = rvp->rvp_binary;
  rsxLoadVertexProgramBlock(root->gr_be.be_ctx, vp, rvp->rvp_ucode);

  /* Upload internal shader constants using raw float emitter to avoid librsx fctidz truncation */
  if(vp->constantCount > 0 && vp->constants != 0) {
    const rsxShaderConstant *consts = (const rsxShaderConstant *)((const char *)vp + vp->constants);
    for(u16 i = 0; i < vp->constantCount; i++) {
      glw_rsx_set_vp_constant_4f(root->gr_be.be_ctx, consts[i].index, consts[i].value, 1);
    }
  }
}

/**
 * @brief Activates a fragment program on the RSX command stream if not already active.
 *
 * @param root Graphics root context pointer.
 * @param rfp Fragment program to activate.
 */
static void
rsx_set_fp(glw_root_t *root, rsx_fp_t *rfp)
{
  if(root->gr_be.be_fp_current == rfp)
    return;

  root->gr_be.be_fp_current = rfp;
  rsxLoadFragmentProgramLocation(root->gr_be.be_ctx, rfp->rfp_binary,
                                 rfp->rfp_rsx_location, GCM_LOCATION_RSX);
}

/**
 * @brief Binds texture surface and sampler parameters to an RSX texture stage.
 *
 * Implements atomic 8-method configuration matching tiny3d and hardware GCM conventions.
 * Sets offset, format, wrap, enable, swizzle, filter, size0, and border color in a single
 * contiguous burst, eliminating uninitialized border color and invalid shadow map mode (RCOMP).
 *
 * @param ctx GCM command buffer context pointer.
 * @param unit Texture unit index (0-15).
 * @param tex Pointer to GCM texture descriptor.
 */
static inline void
rsx_bind_texture(gcmContextData *ctx, int unit, const gcmTexture *tex)
{
  if(unlikely(tex == NULL || tex->offset == 0))
    return;

  /* Ensure sufficient contiguous command buffer space (13 words) */
  if(unlikely(ctx->current + 13 > ctx->end)) {
    if(rsxContextCallback(ctx, 13) != 0)
      return;
  }

  /* 1. Invalidate texture cache to flush any stale GDDR3 lines */
  *(ctx->current++) = (1 << 18) | NV40TCL_TEX_CACHE_CTL;
  *(ctx->current++) = GCM_INVALIDATE_TEXTURE;

  /* 2. Format configuration */
  const uint32_t fmt_id = tex->format & 0x1f;
  const uint32_t loc_dma = (tex->location == GCM_LOCATION_CELL) ? NV40TCL_TEX_FORMAT_DMA1 : NV40TCL_TEX_FORMAT_DMA0;
  const uint32_t format = (fmt_id << NV40TCL_TEX_FORMAT_FORMAT_SHIFT) |
                          NV40TCL_TEX_FORMAT_LINEAR |
                          NV40TCL_TEX_FORMAT_DIMS_2D |
                          loc_dma |
                          NV40TCL_TEX_FORMAT_NO_BORDER |
                          0x8000 |
                          (1 << NV40TCL_TEX_FORMAT_MIPMAP_COUNT_SHIFT);

  /* 3. Texture wrap mode: repeat if _pad flag set, else clamp to edge. Explicitly zero RCOMP (no shadow test). */
  const uint32_t wrap = tex->_pad ?
    (NV40TCL_TEX_WRAP_R_REPEAT | NV40TCL_TEX_WRAP_S_REPEAT | NV40TCL_TEX_WRAP_T_REPEAT) :
    (NV40TCL_TEX_WRAP_R_REPEAT | NV40TCL_TEX_WRAP_S_CLAMP_TO_EDGE | NV40TCL_TEX_WRAP_T_CLAMP_TO_EDGE);

  /* 4. Sampler enable: NV40_3D_TEX_ENABLE_ENABLE (0x80000000) */
  const uint32_t enable = NV40TCL_TEX_ENABLE_MASK;

  /* 5. Swizzle / component remapping */
  const uint32_t swizzle = tex->remap;

  /* 6. Filter: standard bilinear min/mag with quincunx convolution and default bias (0x3fd6) */
  const uint32_t filter = NV40TCL_TEX_FILTER_MIN_LINEAR |
                          NV40TCL_TEX_FILTER_MAG_LINEAR |
                          0x3fd6;

  /* 7. Texture dimensions */
  const uint32_t size0 = ((uint32_t)tex->width << 16) | (uint32_t)tex->height;

  /* 8. Border color */
  const uint32_t borderColor = 0;

  /* Emit atomic 8-register NV40 texture setup block (0x1a00 .. 0x1a1c) */
  *(ctx->current++) = (8 << 18) | NV40TCL_TEX_OFFSET(unit);
  *(ctx->current++) = tex->offset;
  *(ctx->current++) = format;
  *(ctx->current++) = wrap;
  *(ctx->current++) = enable;
  *(ctx->current++) = swizzle;
  *(ctx->current++) = filter;
  *(ctx->current++) = size0;
  *(ctx->current++) = borderColor;

  /* 9. Texture pitch and depth (0x1840 + unit*4) */
  *(ctx->current++) = (1 << 18) | NV40TCL_TEX_SIZE1(unit);
  *(ctx->current++) = tex->pitch | (1 << NV40TCL_TEX_SIZE1_DEPTH_SHIFT);
}

typedef struct {
  int job_idx;
  u32 off_start;
  u32 off_end;
  int prim;
  int num_indices;
  u32 t0_off;
  u32 t0_size;
  u32 t1_off;
  void *rfp;
  void *rvp;
} rsx_recent_job_t;

static rsx_recent_job_t s_recent_jobs[16];
static int s_recent_job_head = 0;

void rsx_dump_recent_jobs(void);

/**
 * @brief Dispatches the scheduled list of 2D rendering jobs into the RSX command buffer.
 *
 * Iterates through the sorted render job queue, binds pipeline state (blending, face culling,
 * vertex/fragment programs, uniform constants), maps vertex attributes, and submits
 * draw calls using immediate-mode vertex generation (rsxDrawVertexBegin / rsxDrawVertex4f / rsxDrawVertexEnd).
 *
 * @param gr Graphics root context pointer.
 *
 * @complexity Time: O(J + V) where J is render job count and V is total vertex count.
 *                  Space: O(1) in-place command buffer queuing.
 */
static void
rsx_render_unlocked(glw_root_t *gr)
{
  gcmContextData *ctx = gr->gr_be.be_ctx;
  const float *vertices = gr->gr_vertex_buffer;

  int current_blendmode = GLW_BLEND_NORMAL;

  /* Standard alpha blending: Source * As + Dest * (1 - As) */
  rsxSetBlendFunc(ctx,
                  GCM_SRC_ALPHA,
                  GCM_ONE_MINUS_SRC_ALPHA,
                  GCM_SRC_ALPHA,
                  GCM_ZERO);

  int current_frontface = GLW_CCW;
  rsxSetFrontFace(ctx, GCM_FRONTFACE_CCW);

  for(int j = 0; j < gr->gr_num_render_jobs; j++) {
    const glw_render_order_t *ro = gr->gr_render_order + j;
    const glw_render_job_t *rj = ro->job;

    /* Skip clipped or empty render jobs to prevent redundant GPU state emission and zero-primitive draws */
    if(unlikely(rj->num_indices <= 0))
      continue;

    u32 off_start = (u32)((char *)ctx->current - (char *)ctx->begin);

    const struct glw_backend_texture *t0 = rj->t0;
    const struct glw_backend_texture *t1 = rj->t1;
    rsx_vp_t *rvp = gr->gr_be.be_vp_1;
    rsx_fp_t *rfp;
    float rgba[4];

    if(unlikely(rj->gpa != NULL)) {
      glw_program_args_t *gpa = rj->gpa;

      if(t1 != NULL && gpa->gpa_load_texture != NULL)
        gpa->gpa_load_texture(gr, gpa->gpa_prog, gpa->gpa_aux, t1, 1);

      if(t0 != NULL && gpa->gpa_load_texture != NULL)
        gpa->gpa_load_texture(gr, gpa->gpa_prog, gpa->gpa_aux, t0, 0);

      rfp = gpa->gpa_prog->gp_fragment_program;
      rvp = gpa->gpa_prog->gp_vertex_program;

      rsx_set_vp(gr, rvp);

      if(gpa->gpa_load_uniforms != NULL)
        gpa->gpa_load_uniforms(gr, gpa->gpa_prog, gpa->gpa_aux, rj);

    } else {

      if(t0 == NULL) {
        if(t1 != NULL) {
          rfp = gr->gr_be.be_fp_flat_stencil;
          if(t1->tex.offset == 0 || t1->size == 0)
            continue;
          rsx_bind_texture(ctx, 0, &t1->tex);
        } else {
          rfp = gr->gr_be.be_fp_flat;
        }

      } else {
        if(t0->tex.offset == 0 || t0->size == 0)
          continue;

        const int doblur = rj->blur > 0.05f || (rj->flags & GLW_RENDER_BLUR_ATTRIBUTE);

        rsx_bind_texture(ctx, 0, &t0->tex);

        if(t1 != NULL) {
          rfp = doblur ? gr->gr_be.be_fp_tex_stencil_blur : gr->gr_be.be_fp_tex_stencil;
          if(t1->tex.offset == 0 || t1->size == 0)
            continue;
          rsx_bind_texture(ctx, 1, &t1->tex);
        } else {
          rfp = doblur ? gr->gr_be.be_fp_tex_blur : gr->gr_be.be_fp_tex;
        }
      }
      rsx_set_vp(gr, rvp);
    }

    /* Submit 4-vector ModelView projection matrix to vertex program via raw float emitter */
    if(likely(rvp->rvp_u_modelview != -1)) {
      glw_rsx_set_vp_constant_4f(ctx, rvp->rvp_u_modelview,
                                 rj->eyespace ? identitymtx : (const float *)&rj->m, 4);
    }

    const float alpha = rj->alpha;

    rgba[0] = rj->rgb_mul.r;
    rgba[1] = rj->rgb_mul.g;
    rgba[2] = rj->rgb_mul.b;
    rgba[3] = alpha;

    if(likely(rvp->rvp_u_color != -1))
      glw_rsx_set_vp_constant_4f(ctx, rvp->rvp_u_color, rgba, 1);

    /* Update blend equation when transitioning between normal and additive */
    if(unlikely(current_blendmode != rj->blendmode)) {
      current_blendmode = rj->blendmode;
      switch(rj->blendmode) {
      case GLW_BLEND_ADDITIVE:
        rsxSetBlendFunc(ctx,
                        GCM_SRC_COLOR,
                        GCM_ONE,
                        GCM_SRC_ALPHA,
                        GCM_ONE);
        break;
      case GLW_BLEND_NORMAL:
        rsxSetBlendFunc(ctx,
                        GCM_SRC_ALPHA,
                        GCM_ONE_MINUS_SRC_ALPHA,
                        GCM_SRC_ALPHA,
                        GCM_ZERO);
        break;
      }
    }

    /* Update polygon winding orientation when changed */
    if(unlikely(current_frontface != rj->frontface)) {
      current_frontface = rj->frontface;
      rsxSetFrontFace(ctx,
                      current_frontface == GLW_CW ? GCM_FRONTFACE_CW :
                      GCM_FRONTFACE_CCW);
    }

    if(rvp->rvp_u_color_offset != -1) {
      rgba[0] = rj->rgb_off.r;
      rgba[1] = rj->rgb_off.g;
      rgba[2] = rj->rgb_off.b;
      rgba[3] = 0.0f;
      glw_rsx_set_vp_constant_4f(ctx, rvp->rvp_u_color_offset, rgba, 1);
    }

    if(rfp == gr->gr_be.be_fp_tex_blur && t0 != NULL && rvp->rvp_u_blur != -1) {
      float v[4];
      v[0] = rj->blur;
      v[1] = 1.5f / (float)t0->tex.width;
      v[2] = 1.5f / (float)t0->tex.height;
      v[3] = 0.0f;
      glw_rsx_set_vp_constant_4f(ctx, rvp->rvp_u_blur, v, 1);
    }

    rsx_set_fp(gr, rfp);

    /* Begin hardware primitive generation */
    rsxDrawVertexBegin(ctx, rj->primitive_type);

    const uint16_t *idx = gr->gr_index_buffer + rj->index_offset;

    for(int i = 0; i < rj->num_indices; i++) {
      const float *v = &vertices[idx[i] * VERTEX_SIZE];

      /* Attribute stream: texcoord (guarded against unmapped attribute slot index -1) */
      if(likely(rvp->rvp_a_texcoord != -1))
        rsxDrawVertex4f(ctx, (u8)rvp->rvp_a_texcoord, &v[8]);

      /* Attribute stream: vertex color */
      if(unlikely(rvp->rvp_a_color != -1))
        rsxDrawVertex4f(ctx, (u8)rvp->rvp_a_color, &v[4]);

      /* Primary vertex position slot 0 (emits vertex in hardware) */
      rsxDrawVertex4f(ctx, 0, &v[0]);
    }

    rsxDrawVertexEnd(ctx);

    u32 off_end = (u32)((char *)ctx->current - (char *)ctx->begin);

    /* Record into circular recent job telemetry buffer */
    rsx_recent_job_t *rec = &s_recent_jobs[s_recent_job_head];
    rec->job_idx     = j;
    rec->off_start   = off_start;
    rec->off_end     = off_end;
    rec->prim        = rj->primitive_type;
    rec->num_indices = rj->num_indices;
    rec->t0_off      = t0 ? t0->tex.offset : 0;
    rec->t0_size     = t0 ? t0->size : 0;
    rec->t1_off      = t1 ? t1->tex.offset : 0;
    rec->rfp         = rfp;
    rec->rvp         = rvp;
    s_recent_job_head = (s_recent_job_head + 1) % 16;
  }
}

/**
 * @brief Diagnostic telemetry: dumps last 16 render jobs prior to GPU timeout.
 */
void
rsx_dump_recent_jobs(void)
{
  TRACE(TRACE_ERROR, "RSX_JOB", "=== Last active render jobs before stall ===");
  for(int k = 0; k < 16; k++) {
    int idx = (s_recent_job_head + k) % 16;
    const rsx_recent_job_t *rj = &s_recent_jobs[idx];
    if(rj->num_indices > 0) {
      TRACE(TRACE_ERROR, "RSX_JOB", "  Job #%d [0x%x..0x%x]: prim=%d idx=%d t0=0x%x(sz=%u) t1=0x%x rfp=%p rvp=%p",
            rj->job_idx, rj->off_start, rj->off_end, rj->prim, rj->num_indices,
            rj->t0_off, rj->t0_size, rj->t1_off, rj->rfp, rj->rvp);
    }
  }
}

/**
 * @brief Pre-compiles and initializes all core RSX UI shaders.
 *
 * @param gr Graphics root context pointer.
 * @return int 0 on success.
 */
int
glw_rsx_init_context(glw_root_t *gr)
{
  glw_backend_root_t *be = &gr->gr_be;

  gr->gr_be_render_unlocked = rsx_render_unlocked;

  be->be_vp_1          = load_vp("v1.vp");
  be->be_fp_tex        = load_fp(gr, "f_tex.fp");
  be->be_fp_flat       = load_fp(gr, "f_flat.fp");
  be->be_fp_tex_blur   = load_fp(gr, "f_tex_blur.fp");
  be->be_fp_tex_stencil  = load_fp(gr, "f_tex_stencil.fp");
  be->be_fp_flat_stencil = load_fp(gr, "f_flat_stencil.fp");
  be->be_fp_tex_stencil_blur = load_fp(gr, "f_tex_stencil_blur.fp");

  be->be_yuv2rgb_1f.gp_vertex_program =
  be->be_yuv2rgb_2f.gp_vertex_program = load_vp("yuv2rgb_v.vp");

  be->be_yuv2rgb_1f.gp_fragment_program = load_fp(gr, "yuv2rgb_1f_norm.fp");
  be->be_yuv2rgb_2f.gp_fragment_program = load_fp(gr, "yuv2rgb_2f_norm.fp");

  be->be_yuv2rgb_1f_cc.gp_vertex_program =
  be->be_yuv2rgb_2f_cc.gp_vertex_program = be->be_yuv2rgb_1f.gp_vertex_program;
  be->be_yuv2rgb_1f_cc.gp_fragment_program = load_fp(gr, "yuv2rgb_1f_cc.fp");
  be->be_yuv2rgb_2f_cc.gp_fragment_program = load_fp(gr, "yuv2rgb_2f_cc.fp");

  be->be_yuv2rgb_1f_ccs.gp_vertex_program =
  be->be_yuv2rgb_2f_ccs.gp_vertex_program = be->be_yuv2rgb_1f.gp_vertex_program;
  be->be_yuv2rgb_1f_ccs.gp_fragment_program = load_fp(gr, "yuv2rgb_1f_ccs.fp");
  be->be_yuv2rgb_2f_ccs.gp_fragment_program = load_fp(gr, "yuv2rgb_2f_ccs.fp");

  return 0;
}

void
glw_rtt_init(glw_root_t *gr, glw_rtt_t *grtt, int width, int height, int alpha)
{
}

void
glw_rtt_enter(glw_root_t *gr, glw_rtt_t *grtt, glw_rctx_t *rc)
{
}

void
glw_rtt_restore(glw_root_t *gr, glw_rtt_t *grtt)
{
}

void
glw_rtt_destroy(glw_root_t *gr, glw_rtt_t *grtt)
{
}

struct glw_program *
glw_make_program(struct glw_root *gr,
                 const char *vertex_shader,
                 const char *fragment_shader)
{
  return NULL;
}

void
glw_destroy_program(struct glw_root *gr, struct glw_program *gp)
{
}
