/* GLES2 cursor overlay for the logical touchscreen pointer. */
#define _GNU_SOURCE

#include <GLES2/gl2.h>
#include <SDL.h>
#include <stdint.h>

#include "zv_cursor.h"
#include "zv_input.h"

typedef void (*ZvBindFramebufferFn)(GLenum target, GLuint framebuffer);
typedef void (*ZvClearFn)(GLbitfield mask);
typedef void (*ZvClearColorFn)(GLfloat red, GLfloat green, GLfloat blue,
                               GLfloat alpha);
typedef void (*ZvColorMaskFn)(GLboolean red, GLboolean green, GLboolean blue,
                              GLboolean alpha);
typedef void (*ZvDisableFn)(GLenum cap);
typedef void (*ZvEnableFn)(GLenum cap);
typedef void (*ZvGetBooleanvFn)(GLenum pname, GLboolean *data);
typedef void (*ZvGetFloatvFn)(GLenum pname, GLfloat *data);
typedef void (*ZvGetIntegervFn)(GLenum pname, GLint *data);
typedef GLboolean (*ZvIsEnabledFn)(GLenum cap);
typedef void (*ZvScissorFn)(GLint x, GLint y, GLsizei width, GLsizei height);

typedef struct ZvCursorGl {
  ZvBindFramebufferFn bind_framebuffer;
  ZvClearFn clear;
  ZvClearColorFn clear_color;
  ZvColorMaskFn color_mask;
  ZvDisableFn disable;
  ZvEnableFn enable;
  ZvGetBooleanvFn get_boolean;
  ZvGetFloatvFn get_float;
  ZvGetIntegervFn get_integer;
  ZvIsEnabledFn is_enabled;
  ZvScissorFn scissor;
  int ready;
} ZvCursorGl;

static ZvCursorGl g_cursor_gl;
static int g_cursor_gl_initialized;

static ZvCursorGl cursor_gl_load(void) {
  ZvCursorGl gl;
  gl.bind_framebuffer =
      (ZvBindFramebufferFn)SDL_GL_GetProcAddress("glBindFramebuffer");
  gl.clear = (ZvClearFn)SDL_GL_GetProcAddress("glClear");
  gl.clear_color =
      (ZvClearColorFn)SDL_GL_GetProcAddress("glClearColor");
  gl.color_mask =
      (ZvColorMaskFn)SDL_GL_GetProcAddress("glColorMask");
  gl.disable = (ZvDisableFn)SDL_GL_GetProcAddress("glDisable");
  gl.enable = (ZvEnableFn)SDL_GL_GetProcAddress("glEnable");
  gl.get_boolean =
      (ZvGetBooleanvFn)SDL_GL_GetProcAddress("glGetBooleanv");
  gl.get_float = (ZvGetFloatvFn)SDL_GL_GetProcAddress("glGetFloatv");
  gl.get_integer =
      (ZvGetIntegervFn)SDL_GL_GetProcAddress("glGetIntegerv");
  gl.is_enabled =
      (ZvIsEnabledFn)SDL_GL_GetProcAddress("glIsEnabled");
  gl.scissor = (ZvScissorFn)SDL_GL_GetProcAddress("glScissor");
  gl.ready = gl.bind_framebuffer && gl.clear && gl.clear_color &&
             gl.color_mask && gl.disable && gl.enable && gl.get_boolean &&
             gl.get_float && gl.get_integer && gl.is_enabled && gl.scissor;
  return gl;
}

static void clear_rect(const ZvCursorGl *gl, int x, int y, int width,
                       int height, int framebuffer_width,
                       int framebuffer_height) {
  int x0 = x < 0 ? 0 : x;
  int y0 = y < 0 ? 0 : y;
  int x1 = x + width > framebuffer_width ? framebuffer_width : x + width;
  int y1 = y + height > framebuffer_height ? framebuffer_height : y + height;
  if (x1 <= x0 || y1 <= y0)
    return;
  gl->scissor(x0, y0, x1 - x0, y1 - y0);
  gl->clear(GL_COLOR_BUFFER_BIT);
}

static void draw_pattern(const ZvCursorGl *gl, const char *const *pattern,
                         int rows, char pixel, int x, int y, int scale,
                         int framebuffer_width, int framebuffer_height) {
  for (int row = 0; row < rows; row++) {
    const char *line = pattern[row];
    for (int begin = 0; line[begin];) {
      while (line[begin] && line[begin] != pixel)
        begin++;
      if (!line[begin])
        break;
      int end = begin + 1;
      while (line[end] == pixel)
        end++;
      clear_rect(gl, x + begin * scale, y - row * scale,
                 (end - begin) * scale, scale, framebuffer_width,
                 framebuffer_height);
      begin = end;
    }
  }
}

void zv_cursor_draw(int framebuffer_width, int framebuffer_height) {
  float pointer_x = 0.0f;
  float pointer_y = 0.0f;
  int visible = 0;
  int logical_width = 640;
  int logical_height = 480;
  GLint previous_framebuffer = 0;
  GLint previous_scissor[4] = {0, 0, 0, 0};
  GLfloat previous_clear[4] = {0, 0, 0, 0};
  GLboolean previous_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  GLboolean previous_scissor_enabled;
  int scale;
  int x;
  int y;

  zv_input_pointer_position(&pointer_x, &pointer_y, &visible, &logical_width,
                            &logical_height);
  if (!visible || framebuffer_width <= 0 || framebuffer_height <= 0)
    return;
  if (!g_cursor_gl_initialized) {
    g_cursor_gl = cursor_gl_load();
    g_cursor_gl_initialized = 1;
  }
  if (!g_cursor_gl.ready)
    return;

  g_cursor_gl.get_integer(GL_FRAMEBUFFER_BINDING, &previous_framebuffer);
  g_cursor_gl.get_integer(GL_SCISSOR_BOX, previous_scissor);
  g_cursor_gl.get_float(GL_COLOR_CLEAR_VALUE, previous_clear);
  g_cursor_gl.get_boolean(GL_COLOR_WRITEMASK, previous_mask);
  previous_scissor_enabled = g_cursor_gl.is_enabled(GL_SCISSOR_TEST);

  g_cursor_gl.bind_framebuffer(GL_FRAMEBUFFER, 0);
  g_cursor_gl.enable(GL_SCISSOR_TEST);
  g_cursor_gl.color_mask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  scale = framebuffer_width / logical_width;
  if (framebuffer_height / logical_height < scale)
    scale = framebuffer_height / logical_height;
  if (scale < 1)
    scale = 1;
  x = (int)(pointer_x * (float)framebuffer_width / (float)logical_width);
  y = framebuffer_height - 1 -
      (int)(pointer_y * (float)framebuffer_height / (float)logical_height);

  static const char *const pointer[] = {
      "#..............", "##.............", "#o#............",
      "#oo#...........", "#ooo#..........", "#oooo#.........",
      "#ooooo#........", "#oooooo#.......", "#ooooooo#......",
      "#oooooooo#.....", "#ooooo#####....", "#oo#oo#........",
      "#o#.#oo#.......", "##..#oo#.......", "#....#oo#......",
      ".....#oo#......", "......##.......",
  };
  const int pointer_rows = (int)(sizeof(pointer) / sizeof(pointer[0]));

  g_cursor_gl.clear_color(0.0f, 0.0f, 0.0f, 1.0f);
  draw_pattern(&g_cursor_gl, pointer, pointer_rows, '#', x, y, scale,
               framebuffer_width, framebuffer_height);
  g_cursor_gl.clear_color(0.82f, 0.96f, 1.0f, 1.0f);
  draw_pattern(&g_cursor_gl, pointer, pointer_rows, 'o', x, y, scale,
               framebuffer_width, framebuffer_height);

  g_cursor_gl.clear_color(previous_clear[0], previous_clear[1],
                          previous_clear[2], previous_clear[3]);
  g_cursor_gl.color_mask(previous_mask[0], previous_mask[1], previous_mask[2],
                         previous_mask[3]);
  g_cursor_gl.scissor(previous_scissor[0], previous_scissor[1],
                      previous_scissor[2], previous_scissor[3]);
  if (!previous_scissor_enabled)
    g_cursor_gl.disable(GL_SCISSOR_TEST);
  g_cursor_gl.bind_framebuffer(GL_FRAMEBUFFER, (GLuint)previous_framebuffer);
}
