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
#include <assert.h>
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>


#include "main.h"
#include "fileaccess.h"
#include "fa_imageloader.h"
#if ENABLE_LIBAV
#include "fa_libav.h"
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#include <libavformat/avformat.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixdesc.h>
#include <libavutil/intreadwrite.h>
#endif
#include "misc/callout.h"
#include "misc/minmax.h"
#include "image/pixmap.h"
#include "image/jpeg.h"
#include "backend/backend.h"
#include "blobcache.h"

static const uint8_t pngsig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
static const uint8_t gif89sig[6] = {'G', 'I', 'F', '8', '9', 'a'};
static const uint8_t gif87sig[6] = {'G', 'I', 'F', '8', '7', 'a'};

static const uint8_t svgsig1[5] = {'<', '?', 'x', 'm', 'l'};
static const uint8_t svgsig2[4] = {'<', 's', 'v', 'g'};

static const uint8_t webpsig[4] = {'W', 'E', 'B', 'P'};
static const uint8_t ddssig[4] = {'D', 'D', 'S', ' '};
static const uint8_t tiffsig_le[4] = {'I', 'I', 42, 0};
static const uint8_t tiffsig_be[4] = {'M', 'M', 0, 42};

#if ENABLE_LIBAV
static hts_mutex_t image_from_video_mutex[2];

static image_t *fa_image_from_video(const char *url, const image_meta_t *im,
                                    char *errbuf, size_t errlen,
                                    int *cache_control, cancellable_t *c);
#endif

/**
 *
 */
void
fa_imageloader_init(void)
{
#if ENABLE_LIBAV
  hts_mutex_init(&image_from_video_mutex[0]);
  hts_mutex_init(&image_from_video_mutex[1]);
#endif
}


static image_t *
fa_imageloader_buf(buf_t *buf, char *errbuf, size_t errlen)
{
  jpeg_meminfo_t mi;
  image_coded_type_t fmt;
  int width = -1, height = -1, orientation = 0, progressive = 0, planes = 0;

  const uint8_t *p = buf_c8(buf);
  mi.data = p;
  mi.size = buf->b_size;

  if(buf->b_size < 16)
    goto bad;

  /* Probe format */

  if(p[0] == 0xff && p[1] == 0xd8 && p[2] == 0xff) {

    jpeginfo_t ji;

    if(jpeg_info(&ji, jpeginfo_mem_reader, &mi,
		 JPEG_INFO_DIMENSIONS | JPEG_INFO_ORIENTATION,
		 p, buf->b_size, errbuf, errlen)) {
      return NULL;
    }

    fmt = IMAGE_JPEG;

    width       = ji.ji_width;
    height      = ji.ji_height;
    orientation = ji.ji_orientation;
    progressive = ji.ji_progressive;
    planes      = ji.ji_components;
    jpeg_info_clear(&ji);

  } else if(!memcmp(pngsig, p, 8)) {
    fmt = IMAGE_PNG;
  } else if(!memcmp(gif87sig, p, sizeof(gif87sig)) ||
	    !memcmp(gif89sig, p, sizeof(gif89sig))) {
    fmt = IMAGE_GIF;
  } else if(p[0] == 'B' && p[1] == 'M') {
    fmt = IMAGE_BMP;
  } else if(!memcmp(svgsig1, p, sizeof(svgsig1)) ||
	    !memcmp(svgsig2, p, sizeof(svgsig2))) {
    fmt = IMAGE_SVG;
  } else if(buf->b_size >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, webpsig, sizeof(webpsig))) {
    /* Google WebP container (RIFF....WEBP) */
    fmt = IMAGE_WEBP;
  } else if(buf->b_size >= 4 && !memcmp(p, ddssig, sizeof(ddssig))) {
    /* Microsoft DirectDraw Surface container ('DDS ') */
    fmt = IMAGE_DDS;
  } else if(buf->b_size >= 4 && (!memcmp(p, tiffsig_le, sizeof(tiffsig_le)) ||
                                 !memcmp(p, tiffsig_be, sizeof(tiffsig_be)))) {
    /* Tagged Image File Format (TIFF - II42 Little-Endian or MM042 Big-Endian) */
    fmt = IMAGE_TIFF;
  } else if(buf->b_size >= 18 && (p[2] == 1 || p[2] == 2 || p[2] == 3 ||
                                  p[2] == 9 || p[2] == 10 || p[2] == 11) &&
            (p[1] == 0 || p[1] == 1)) {
    /* Truevision Targa (TGA - Uncompressed & RLE True-color/Grayscale/Color-mapped) */
    uint16_t tga_w = p[12] | (p[13] << 8);
    uint16_t tga_h = p[14] | (p[15] << 8);
    uint8_t tga_bpp = p[16];
    if(tga_w > 0 && tga_h > 0 && (tga_bpp == 8 || tga_bpp == 15 || tga_bpp == 16 || tga_bpp == 24 || tga_bpp == 32)) {
      fmt = IMAGE_TGA;
      width = tga_w;
      height = tga_h;
    } else {
      goto bad;
    }
  } else {
  bad:
    snprintf(errbuf, errlen, "Unknown format");
    return NULL;
  }

  image_t *img = image_coded_create_from_buf(buf, fmt);
  if(img != NULL) {
    img->im_width = width;
    img->im_height = height;
    img->im_orientation = orientation;
    img->im_color_planes = planes;
    if(progressive)
      img->im_flags |= IMAGE_PROGRESSIVE;
  } else {
    snprintf(errbuf, errlen, "Out of memory");
  }
  return img;
}

/**
 * Load entire image into memory using fileaccess load method.
 * Faster than open+read+close.
 */
static image_t *
fa_imageloader2(const char *url, char *errbuf, size_t errlen,
                int *cache_control, cancellable_t *c)
{
  buf_t *buf;

  buf = fa_load(url,
                FA_LOAD_ERRBUF(errbuf, errlen),
                FA_LOAD_CACHE_CONTROL(cache_control),
                FA_LOAD_CANCELLABLE(c),
                FA_LOAD_FLAGS(FA_NON_INTERACTIVE | FA_CONTENT_ON_ERROR),
                FA_LOAD_NO_FALLBACK(),
                NULL);
  if(buf == NULL || buf == NOT_MODIFIED || buf == NO_LOAD_METHOD)
    return (image_t *)buf;

  image_t *img = fa_imageloader_buf(buf, errbuf, errlen);
  buf_release(buf);
  return img;
}


/**
 *
 */
static int
jpeginfo_reader(void *handle, void *buf, int64_t offset, size_t size)
{
  if(fa_seek(handle, offset, SEEK_SET) != offset)
    return -1;
  return fa_read(handle, buf, size);
}


/**
 *
 */
image_t *
fa_imageloader(const char *url, const struct image_meta *im,
	       char *errbuf, size_t errlen,
	       int *cache_control, cancellable_t *c,
               backend_t *be)
{
  uint8_t p[32];
  int r;
  int width = -1, height = -1, orientation = 0;
  fa_handle_t *fh;
  image_t *img;
  image_coded_type_t fmt;

#if ENABLE_LIBAV
  if(strchr(url, '#'))
    return fa_image_from_video(url, im, errbuf, errlen, cache_control, c);
#endif

  if(!im->im_want_thumb) {
    image_t *img = fa_imageloader2(url, errbuf, errlen, cache_control, c);
    if(img != NO_LOAD_METHOD)
      return img;
  }

  fa_open_extra_t foe = {
    .foe_cancellable = c
  };

  if(ONLY_CACHED(cache_control)) {
    snprintf(errbuf, errlen, "Not cached");
    return NULL;
  }

  if((fh = fa_open_resolver(url, errbuf, errlen,
                            FA_BUFFERED_SMALL | FA_NON_INTERACTIVE,
                            &foe)) == NULL)
    return NULL;

  r = fa_read(fh, p, sizeof(p));
  if(r < 16) {
    snprintf(errbuf, errlen, "File too short");
    fa_close(fh);
    return NULL;
  }

  /* Probe format */

  if(p[0] == 0xff && p[1] == 0xd8 && p[2] == 0xff) {
      
    jpeginfo_t ji;
    
    if(jpeg_info(&ji, jpeginfo_reader, fh,
		 JPEG_INFO_DIMENSIONS |
		 JPEG_INFO_ORIENTATION |
		 (im->im_want_thumb ? JPEG_INFO_THUMBNAIL : 0),
		 p, sizeof(p), errbuf, errlen)) {
      fa_close(fh);
      return NULL;
    }

    if(im->im_want_thumb && ji.ji_thumbnail) {
      image_t *im = image_retain(ji.ji_thumbnail);
      fa_close(fh);
      jpeg_info_clear(&ji);
      im->im_flags |= IMAGE_ADAPTED;
      return im;
    }

#if ENABLE_LIBJPEG
    if(!im->im_no_decoding) {
      pixmap_t *pm = libjpeg_decode(fh, im, errbuf, errlen);
      if(pm != NULL) {
        image_t *im = image_create_from_pixmap(pm);
        im->im_origin_coded_type = IMAGE_JPEG;
        im->im_origin_coded_type = ji.ji_orientation;
        pixmap_release(pm);
        return im;
      } else {
        return NULL;
      }
    }
#endif

    fmt = IMAGE_JPEG;

    width = ji.ji_width;
    height = ji.ji_height;
    orientation = ji.ji_orientation;

    jpeg_info_clear(&ji);

  } else if(!memcmp(pngsig, p, 8)) {
    fmt = IMAGE_PNG;
  } else if(!memcmp(gif87sig, p, sizeof(gif87sig)) ||
	    !memcmp(gif89sig, p, sizeof(gif89sig))) {
    fmt = IMAGE_GIF;
  } else if(p[0] == 'B' && p[1] == 'M') {
    fmt = IMAGE_BMP;
  } else if(!memcmp(svgsig1, p, sizeof(svgsig1)) ||
	    !memcmp(svgsig2, p, sizeof(svgsig2))) {
    fmt = IMAGE_SVG;
  } else if(!memcmp(p, "RIFF", 4) && !memcmp(p + 8, webpsig, sizeof(webpsig))) {
    /* Google WebP container (RIFF....WEBP) */
    fmt = IMAGE_WEBP;
  } else if(!memcmp(p, ddssig, sizeof(ddssig))) {
    /* Microsoft DirectDraw Surface container ('DDS ') */
    fmt = IMAGE_DDS;
  } else if(!memcmp(p, tiffsig_le, sizeof(tiffsig_le)) ||
            !memcmp(p, tiffsig_be, sizeof(tiffsig_be))) {
    /* Tagged Image File Format (TIFF - II42 Little-Endian or MM042 Big-Endian) */
    fmt = IMAGE_TIFF;
  } else if(r >= 18 && (p[2] == 1 || p[2] == 2 || p[2] == 3 ||
                        p[2] == 9 || p[2] == 10 || p[2] == 11) &&
            (p[1] == 0 || p[1] == 1)) {
    /* Truevision Targa (TGA - Uncompressed & RLE True-color/Grayscale/Color-mapped) */
    uint16_t tga_w = p[12] | (p[13] << 8);
    uint16_t tga_h = p[14] | (p[15] << 8);
    uint8_t tga_bpp = p[16];
    if(tga_w > 0 && tga_h > 0 && (tga_bpp == 8 || tga_bpp == 15 || tga_bpp == 16 || tga_bpp == 24 || tga_bpp == 32)) {
      fmt = IMAGE_TGA;
      width = tga_w;
      height = tga_h;
    } else {
      snprintf(errbuf, errlen, "Unknown format");
      fa_close(fh);
      return NULL;
    }
  } else {
    snprintf(errbuf, errlen, "Unknown format");
    fa_close(fh);
    return NULL;
  }

  int64_t s = fa_fsize(fh);
  if(s < 0) {
    snprintf(errbuf, errlen, "Can't read from non-seekable file");
    fa_close(fh);
    return NULL;
  }

  void *ptr;
  img = image_coded_alloc(&ptr, s, fmt);

  if(img == NULL) {
    snprintf(errbuf, errlen, "Out of memory");
    fa_close(fh);
    return NULL;
  }

  img->im_width = width;
  img->im_height = height;
  img->im_orientation = orientation;
  fa_seek(fh, SEEK_SET, 0);
  r = fa_read(fh, ptr, s);
  fa_close(fh);

  if(r != s) {
    image_release(img);
    snprintf(errbuf, errlen, "Read error");
    return NULL;
  }
  return img;
}

#if ENABLE_LIBAV

/**
 *
 */
attribute_unused static image_t *
thumb_from_buf(buf_t *buf, char *errbuf, size_t errlen,
               const char *cacheid, time_t mtime)
{
  image_t *img = fa_imageloader_buf(buf, errbuf, errlen);

  if(img != NULL)
    blobcache_put(cacheid, "videothumb2", buf, INT32_MAX, NULL, mtime, 0);

  buf_release(buf);
  return img;
}


/**
 * Case-insensitive suffix check for attachment filenames.
 */
static int
str_has_ci_suffix(const char *s, const char *suffix)
{
  if(s == NULL || suffix == NULL)
    return 0;
  size_t slen = strlen(s);
  size_t xlen = strlen(suffix);
  if(slen < xlen)
    return 0;
  return strcasecmp(s + slen - xlen, suffix) == 0;
}

/**
 * Embedded cover extraction only (video frame thumbnailing disabled to avoid
 * network and modern codec parser/decoder overhead).
 */
static image_t *
fa_image_from_video2(const char *url, const image_meta_t *im,
		     const char *cacheid, char *errbuf, size_t errlen,
		     int sec, time_t mtime, cancellable_t *c)
{
  if(sec != -1) {
    snprintf(errbuf, errlen, "Video thumbnailing disabled");
    return NULL;
  }

  fa_open_extra_t foe = {
    .foe_cancellable = c
  };
  fa_handle_t *fh = fa_open_ex(url, errbuf, errlen,
                               FA_BUFFERED_SMALL | FA_NON_INTERACTIVE,
                               &foe);
  if(fh == NULL)
    return NULL;

  AVIOContext *avio = fa_libav_reopen(fh, 0);
  AVFormatContext *fctx = fa_libav_open_format(avio, url, NULL, 0, NULL,
                                               FA_LIBAV_OPEN_STRATEGY_PROBE);
  if(fctx == NULL) {
    fa_libav_close(avio);
    snprintf(errbuf, errlen, "Unable to open format");
    return NULL;
  }

  int has_video = 0;
  buf_t *cover_buf = NULL;

  for(int i = 0; i < (int)fctx->nb_streams; i++) {
    AVStream *st = fctx->streams[i];
    AVCodecParameters *par = st->codecpar;
    if(par == NULL)
      continue;

    if(par->codec_type == AVMEDIA_TYPE_VIDEO) {
      if(st->disposition & AV_DISPOSITION_ATTACHED_PIC) {
        if(cover_buf == NULL && st->attached_pic.size > 0 && st->attached_pic.data != NULL)
          cover_buf = buf_create_and_copy(st->attached_pic.size, st->attached_pic.data);
      } else {
        has_video = 1;
      }
    } else if(par->codec_type == AVMEDIA_TYPE_ATTACHMENT && cover_buf == NULL) {
      AVDictionaryEntry *mt = av_dict_get(st->metadata, "mimetype", NULL, AV_DICT_IGNORE_SUFFIX);
      AVDictionaryEntry *fn = av_dict_get(st->metadata, "filename", NULL, AV_DICT_IGNORE_SUFFIX);
      int is_cover_img = (mt != NULL && (!strcasecmp(mt->value, "image/jpeg") ||
                                        !strcasecmp(mt->value, "image/jpg") ||
                                        !strcasecmp(mt->value, "image/png"))) ||
                         (fn != NULL && (str_has_ci_suffix(fn->value, ".jpg") ||
                                         str_has_ci_suffix(fn->value, ".jpeg") ||
                                         str_has_ci_suffix(fn->value, ".png")));
      if(is_cover_img && par->extradata_size > 0 && par->extradata != NULL)
        cover_buf = buf_create_and_copy(par->extradata_size, par->extradata);
    }
  }

  fa_libav_close_format(fctx, 0);

  if(has_video || cover_buf == NULL) {
    if(cover_buf != NULL)
      buf_release(cover_buf);
    snprintf(errbuf, errlen, "Video thumbnailing disabled");
    return NULL;
  }

  return thumb_from_buf(cover_buf, errbuf, errlen, cacheid, mtime);
}


/**
 *
 */
static image_t *
fa_image_from_video(const char *url0, const image_meta_t *im,
		    char *errbuf, size_t errlen, int *cache_control,
		    cancellable_t *c)
{
  static char *stated_url;
  static fa_stat_t fs;
  time_t stattime = 0;
  time_t mtime = 0;
  image_t *img = NULL;
  char cacheid[512];
  char *url = mystrdupa(url0);
  char *tim = strchr(url, '#');
  const char *siz;
  *tim++ = 0;
  int secs;

  if(cancellable_is_cancelled(c)) {
    snprintf(errbuf, errlen, "Cancelled");
    return NULL;
  }

  if(!strcmp(tim, "cover"))
    secs = -1;
  else {
    snprintf(errbuf, errlen, "Video thumbnailing disabled");
    return NULL;
  }

  hts_mutex_lock(&image_from_video_mutex[0]);

  if(strcmp(url, stated_url ?: "")) {
    free(stated_url);
    stated_url = NULL;
    if(fa_stat_ex(url, &fs, errbuf, errlen, FA_NON_INTERACTIVE)) {
      hts_mutex_unlock(&image_from_video_mutex[0]);
      return NULL;
    }
    stated_url = strdup(url);
  }
  stattime = fs.fs_mtime;
  hts_mutex_unlock(&image_from_video_mutex[0]);

  if(im->im_req_width < 100 && im->im_req_height < 100) {
    siz = "min";
  } else if(im->im_req_width < 200 && im->im_req_height < 200) {
    siz = "mid";
  } else {
    siz = "max";
  }

  snprintf(cacheid, sizeof(cacheid), "%s-%s", url0, siz);
  buf_t *b = blobcache_get(cacheid, "videothumb2", 0, 0, NULL, &mtime);
  if(b != NULL && mtime == stattime) {
    if(b->b_size > 0) {
      img = image_coded_create_from_buf(b, IMAGE_JPEG);
      buf_release(b);
      return img;
    }
    /* Stale 0-byte tombstone from previous broken decoder: discard and retry decoding */
    buf_release(b);
  } else {
    buf_release(b);
  }

  if(ONLY_CACHED(cache_control)) {
    snprintf(errbuf, errlen, "Not cached");
    return NULL;
  }

  hts_mutex_lock(&image_from_video_mutex[1]);
  if(cancellable_is_cancelled(c)) {
    hts_mutex_unlock(&image_from_video_mutex[1]);
    snprintf(errbuf, errlen, "Cancelled");
    return NULL;
  }
  img = fa_image_from_video2(url, im, cacheid, errbuf, errlen,
                             secs, stattime, c);
  if(img == NULL && !cancellable_is_cancelled(c)) {
    /* Cache a transient 0-byte tombstone (60s TTL) so repeated immediate draws don't re-trigger disk I/O,
     * but without permanently bricking thumbnails across sessions or scroll cancellations */
    buf_t *tombstone = buf_create(0);
    if(tombstone != NULL) {
      blobcache_put(cacheid, "videothumb2", tombstone, 60, NULL, stattime, 0);
      buf_release(tombstone);
    }
  }
  hts_mutex_unlock(&image_from_video_mutex[1]);
  if(img != NULL)
    img->im_flags |= IMAGE_ADAPTED;
  return img;
}
#endif
