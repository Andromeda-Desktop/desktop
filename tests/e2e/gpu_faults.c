// Makes the graphics card fail for an app that is started with this preloaded, through the app's own error paths.
// GPU_FAULTS names a file with one word, read again with each call:
//   fail      no picture can be uploaded: glTexImage2D raises GL_INVALID_VALUE for every BGRA one
//   third     every third one
//   reset     the next question for the state of the context says that it was lost, once; the word is gone then
// Each upload of a BGRA picture adds a line to GPU_FAULTS.log: "ok" or "failed", its width and height.
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int asked(const char* word) {
  const char* path = getenv("GPU_FAULTS");
  char text[16] = "";
  FILE* file = path != NULL ? fopen(path, "r") : NULL;
  if (file != NULL) {
    if (fscanf(file, "%15s", text) != 1) {
      text[0] = 0;
    }
    fclose(file);
  }
  return strcmp(text, word) == 0;
}

void glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type,
                  const void* pixels) {
  static void (*real)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
  static unsigned count;
  if (real == NULL) {
    *(void**)&real = dlsym(RTLD_NEXT, "glTexImage2D");
  }
  const GLenum bgra = 0x80E1;
  const int picture = format == bgra && pixels != NULL;
  const int fails = picture && (asked("fail") || (++count % 3 == 0 && asked("third")));
  real(target, level, internal, fails ? -1 : width, height, border, format, type, pixels);
  const char* path = getenv("GPU_FAULTS");
  if (picture && path != NULL) {
    char name[4096];
    snprintf(name, sizeof name, "%s.log", path);
    FILE* log = fopen(name, "a");
    if (log != NULL) {
      fprintf(log, "%s %d %d\n", fails ? "failed" : "ok", width, height);
      fclose(log);
    }
  }
}

static GLenum (*realStatus)(void);

static GLenum status(void) {
  if (asked("reset")) {
    unlink(getenv("GPU_FAULTS"));
    return 0x8255; // GL_UNKNOWN_CONTEXT_RESET
  }
  return realStatus != NULL ? realStatus() : GL_NO_ERROR;
}

__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char* name) {
  static __eglMustCastToProperFunctionPointerType (*real)(const char*);
  if (real == NULL) {
    *(void**)&real = dlsym(RTLD_NEXT, "eglGetProcAddress");
  }
  __eglMustCastToProperFunctionPointerType found = real(name);
  if (strncmp(name, "glGetGraphicsResetStatus", 24) == 0) {
    if (found != NULL) {
      *(__eglMustCastToProperFunctionPointerType*)&realStatus = found;
    }
    return (__eglMustCastToProperFunctionPointerType)status;
  }
  return found;
}
