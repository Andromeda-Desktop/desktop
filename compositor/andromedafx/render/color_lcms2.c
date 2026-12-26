#include "render/color.h"

#include <andromedafx/render/color_profile.h>
#include <assert.h>
#include <lcms2.h>
#include <math.h>
#include <stdlib.h>
#include <wlr/render/color.h>
#include <wlr/util/log.h>

struct wlr_color_transform_lcms2 {
  struct wlr_color_transform base;

  cmsContext ctx;
  cmsHTRANSFORM lcms;
};

static const cmsCIExyY srgb_whitepoint = {0.3127, 0.3291, 1};

static const cmsCIExyYTRIPLE srgb_primaries = {
    .Red = {0.64, 0.33, 1},
    .Green = {0.3, 0.6, 1},
    .Blue = {0.15, 0.06, 1},
};

static void handle_lcms_error(cmsContext ctx, cmsUInt32Number code, const char* text) {
  wlr_log(WLR_ERROR, "[lcms] %s", text);
}

struct wlr_color_transform* wlr_color_transform_init_linear_to_icc(const void* data, size_t size) {
  struct wlr_color_transform_lcms2* tx = NULL;

  cmsContext ctx = cmsCreateContext(NULL, NULL);
  if (ctx == NULL) {
    wlr_log(WLR_ERROR, "cmsCreateContext failed");
    return NULL;
  }

  cmsSetLogErrorHandlerTHR(ctx, handle_lcms_error);

  cmsHPROFILE icc_profile = cmsOpenProfileFromMemTHR(ctx, data, size);
  if (icc_profile == NULL) {
    wlr_log(WLR_ERROR, "cmsOpenProfileFromMemTHR failed");
    goto error_ctx;
  }

  if (cmsGetDeviceClass(icc_profile) != cmsSigDisplayClass) {
    wlr_log(WLR_ERROR, "ICC profile must have the Display device class");
    goto error_icc_profile;
  }

  cmsToneCurve* linear_tone_curve = cmsBuildGamma(ctx, 1);
  if (linear_tone_curve == NULL) {
    wlr_log(WLR_ERROR, "cmsBuildGamma failed");
    goto error_icc_profile;
  }

  cmsToneCurve* linear_tf[] = {
      linear_tone_curve,
      linear_tone_curve,
      linear_tone_curve,
  };
  cmsHPROFILE srgb_profile = cmsCreateRGBProfileTHR(ctx, &srgb_whitepoint, &srgb_primaries, linear_tf);
  cmsFreeToneCurve(linear_tone_curve);
  if (srgb_profile == NULL) {
    wlr_log(WLR_ERROR, "cmsCreateRGBProfileTHR failed");
    goto error_icc_profile;
  }

  cmsHTRANSFORM lcms_tr = cmsCreateTransformTHR(
      ctx, srgb_profile, TYPE_RGB_FLT, icc_profile, TYPE_RGB_FLT, INTENT_RELATIVE_COLORIMETRIC, 0
  );
  cmsCloseProfile(srgb_profile);
  cmsCloseProfile(icc_profile);
  if (lcms_tr == NULL) {
    wlr_log(WLR_ERROR, "cmsCreateTransformTHR failed");
    goto error_ctx;
  }

  tx = calloc(1, sizeof(*tx));
  if (!tx) {
    cmsDeleteTransform(lcms_tr);
    goto error_ctx;
  }
  wlr_color_transform_init(&tx->base, COLOR_TRANSFORM_LCMS2);

  tx->ctx = ctx;
  tx->lcms = lcms_tr;

  return &tx->base;

error_icc_profile:
  cmsCloseProfile(icc_profile);
error_ctx:
  cmsDeleteContext(ctx);
  return NULL;
}

void color_transform_lcms2_finish(struct wlr_color_transform_lcms2* tr) {
  cmsDeleteTransform(tr->lcms);
  cmsDeleteContext(tr->ctx);
}

struct wlr_color_transform_lcms2* color_transform_lcms2_from_base(struct wlr_color_transform* tr) {
  assert(tr->type == COLOR_TRANSFORM_LCMS2);
  struct wlr_color_transform_lcms2* lcms2 = wl_container_of(tr, lcms2, base);
  return lcms2;
}

void color_transform_lcms2_eval(struct wlr_color_transform_lcms2* tr, float out[static 3], const float in[static 3]) {
  cmsDoTransform(tr->lcms, in, out, 1);
}

// Steps of the color cube a display transform is sampled at, and of its calibration curves.
#define DISPLAY_LUT_DIM 33
#define CALIBRATION_LUT_DIM 1024

static cmsHPROFILE create_gamma22_profile(cmsContext ctx, const cmsCIExyY* white, const cmsCIExyYTRIPLE* primaries) {
  cmsToneCurve* gamma = cmsBuildGamma(ctx, 2.2);
  if (gamma == NULL) {
    return NULL;
  }
  cmsToneCurve* curves[] = {gamma, gamma, gamma};
  cmsHPROFILE profile = cmsCreateRGBProfileTHR(ctx, white, primaries, curves);
  cmsFreeToneCurve(gamma);
  return profile;
}

static struct wlr_color_transform* create_display_lut(cmsContext ctx, cmsHPROFILE display) {
  cmsHPROFILE content = create_gamma22_profile(ctx, &srgb_whitepoint, &srgb_primaries);
  if (content == NULL) {
    return NULL;
  }
  // The curves are sampled below: lcms2 must not approximate them itself first.
  cmsHTRANSFORM lcms = cmsCreateTransformTHR(
      ctx, content, TYPE_RGB_FLT, display, TYPE_RGB_16, INTENT_RELATIVE_COLORIMETRIC,
      cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_NOOPTIMIZE
  );
  cmsCloseProfile(content);
  if (lcms == NULL) {
    return NULL;
  }

  const size_t steps = DISPLAY_LUT_DIM;
  struct wlr_color_transform* transform = NULL;
  uint16_t* lut = malloc(steps * steps * steps * 3 * sizeof(uint16_t));
  if (lut != NULL) {
    for (size_t b = 0; b < steps; b++) {
      for (size_t g = 0; g < steps; g++) {
        float row[DISPLAY_LUT_DIM * 3];
        for (size_t r = 0; r < steps; r++) {
          row[r * 3] = (float)r / (float)(steps - 1);
          row[r * 3 + 1] = (float)g / (float)(steps - 1);
          row[r * 3 + 2] = (float)b / (float)(steps - 1);
        }
        cmsDoTransform(lcms, row, &lut[(b * steps + g) * steps * 3], steps);
      }
    }
    transform = fx_color_transform_init_lut_3d(steps, lut);
    free(lut);
  }
  cmsDeleteTransform(lcms);
  return transform;
}

// The curves a calibration loads into the graphics card, or NULL when the profile holds none.
static struct wlr_color_transform* create_calibration_lut(cmsHPROFILE display) {
  cmsToneCurve** curves = cmsReadTag(display, cmsSigVcgtTag);
  if (curves == NULL || curves[0] == NULL || curves[1] == NULL || curves[2] == NULL) {
    return NULL;
  }
  uint16_t* lut = malloc(CALIBRATION_LUT_DIM * 3 * sizeof(uint16_t));
  if (lut == NULL) {
    return NULL;
  }
  for (size_t channel = 0; channel < 3; channel++) {
    for (size_t i = 0; i < CALIBRATION_LUT_DIM; i++) {
      const float value = cmsEvalToneCurveFloat(curves[channel], (float)i / (float)(CALIBRATION_LUT_DIM - 1));
      lut[channel * CALIBRATION_LUT_DIM + i] =
          (uint16_t)(fminf(fmaxf(value, 0.0f), 1.0f) * (float)UINT16_MAX + 0.5f);
    }
  }
  struct wlr_color_transform* transform = wlr_color_transform_init_lut_3x1d(
      CALIBRATION_LUT_DIM, lut, lut + CALIBRATION_LUT_DIM, lut + 2 * CALIBRATION_LUT_DIM
  );
  free(lut);
  return transform;
}

struct wlr_color_transform*
fx_color_transform_init_display_icc(const void* data, size_t size, char* name, size_t name_size) {
  if (name_size > 0) {
    name[0] = '\0';
  }
  cmsContext ctx = cmsCreateContext(NULL, NULL);
  if (ctx == NULL) {
    return NULL;
  }
  cmsSetLogErrorHandlerTHR(ctx, handle_lcms_error);

  struct wlr_color_transform* result = NULL;
  cmsHPROFILE display = cmsOpenProfileFromMemTHR(ctx, data, size);
  if (display == NULL) {
    goto out;
  }
  // Working spaces such as Adobe RGB come as color space profiles; a display can be set to one.
  const cmsProfileClassSignature device_class = cmsGetDeviceClass(display);
  if ((device_class != cmsSigDisplayClass && device_class != cmsSigColorSpaceClass)
      || cmsGetColorSpace(display) != cmsSigRgbData) {
    wlr_log(WLR_ERROR, "The ICC profile is not for an RGB display");
    goto out;
  }

  struct wlr_color_transform* lut = create_display_lut(ctx, display);
  if (lut == NULL) {
    goto out;
  }
  struct wlr_color_transform* calibration = create_calibration_lut(display);
  struct wlr_color_transform* parts[] = {lut, calibration};
  if (!color_transform_compose(&result, parts, 2)) {
    result = NULL;
  }
  wlr_color_transform_unref(lut);
  wlr_color_transform_unref(calibration);
  if (result != NULL && name_size > 0) {
#if LCMS_VERSION >= 2160
    cmsGetProfileInfoUTF8(display, cmsInfoDescription, "en", "US", name, name_size);
#else
    cmsGetProfileInfoASCII(display, cmsInfoDescription, "en", "US", name, name_size);
#endif
  }

out:
  if (display != NULL) {
    cmsCloseProfile(display);
  }
  cmsDeleteContext(ctx);
  return result;
}

struct wlr_color_transform* fx_color_transform_init_display_primaries(const struct wlr_color_primaries* primaries) {
  cmsContext ctx = cmsCreateContext(NULL, NULL);
  if (ctx == NULL) {
    return NULL;
  }
  cmsSetLogErrorHandlerTHR(ctx, handle_lcms_error);
  const cmsCIExyY white = {primaries->white.x, primaries->white.y, 1};
  const cmsCIExyYTRIPLE rgb = {
      .Red = {primaries->red.x, primaries->red.y, 1},
      .Green = {primaries->green.x, primaries->green.y, 1},
      .Blue = {primaries->blue.x, primaries->blue.y, 1},
  };
  struct wlr_color_transform* result = NULL;
  cmsHPROFILE display = create_gamma22_profile(ctx, &white, &rgb);
  if (display != NULL) {
    result = create_display_lut(ctx, display);
    cmsCloseProfile(display);
  }
  cmsDeleteContext(ctx);
  return result;
}
