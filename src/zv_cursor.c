/* Low-overhead GLES2 cursor overlay for the logical touchscreen pointer. */
#define _GNU_SOURCE

#include <GLES2/gl2.h>
#include <SDL.h>
#include <stddef.h>
#include <stdint.h>

#include "ab_port.h"
#include "zv_cursor.h"
#include "zv_input.h"

typedef void (*ZvBindFramebufferFn)(GLenum target, GLuint framebuffer);
typedef void (*ZvBindBufferFn)(GLenum target, GLuint buffer);
typedef void (*ZvBlendFuncFn)(GLenum source, GLenum destination);
typedef void (*ZvColorMaskFn)(GLboolean red, GLboolean green, GLboolean blue,
                              GLboolean alpha);
typedef void (*ZvDisableFn)(GLenum cap);
typedef void (*ZvDrawArraysFn)(GLenum mode, GLint first, GLsizei count);
typedef void (*ZvEnableFn)(GLenum cap);
typedef void (*ZvDisableVertexAttribArrayFn)(GLuint index);
typedef void (*ZvEnableVertexAttribArrayFn)(GLuint index);
typedef void (*ZvGetBooleanvFn)(GLenum pname, GLboolean *data);
typedef void (*ZvGetIntegervFn)(GLenum pname, GLint *data);
typedef void (*ZvGetShaderivFn)(GLuint shader, GLenum pname, GLint *value);
typedef void (*ZvGetShaderInfoLogFn)(GLuint shader, GLsizei max_length,
                                     GLsizei *length, GLchar *info_log);
typedef void (*ZvGetUniform4fvFn)(GLuint program, GLint location, GLsizei count,
                                  const GLfloat *value);
typedef void (*ZvGetVertexAttribivFn)(GLuint index, GLenum pname, GLint *value);
typedef void (*ZvGetVertexAttribPointervFn)(GLuint index, GLenum pname,
                                            void **pointer);
typedef GLboolean (*ZvIsEnabledFn)(GLenum cap);
typedef void (*ZvShaderSourceFn)(GLuint shader, GLsizei count,
                                 const GLchar *const *string,
                                 const GLint *length);
typedef void (*ZvUniform2fFn)(GLint location, GLfloat x, GLfloat y);
typedef void (*ZvUniform4fFn)(GLint location, GLfloat x, GLfloat y, GLfloat z,
                              GLfloat w);
typedef void (*ZvUseProgramFn)(GLuint program);
typedef void (*ZvVertexAttribPointerFn)(GLuint index, GLint size, GLenum type,
                                        GLboolean normalized, GLsizei stride,
                                        const void *pointer);
typedef void (*ZvViewportFn)(GLint x, GLint y, GLsizei width, GLsizei height);
typedef GLuint (*ZvCreateProgramFn)(void);
typedef GLuint (*ZvCreateShaderFn)(GLenum type);
typedef void (*ZvAttachShaderFn)(GLuint program, GLuint shader);
typedef void (*ZvBindAttribLocationFn)(GLuint program, GLuint index,
                                       const GLchar *name);
typedef void (*ZvCompileShaderFn)(GLuint shader);
typedef void (*ZvDeleteProgramFn)(GLuint program);
typedef void (*ZvDeleteShaderFn)(GLuint shader);
typedef GLint (*ZvGetAttribLocationFn)(GLuint program, const GLchar *name);
typedef GLint (*ZvGetUniformLocationFn)(GLuint program, const GLchar *name);
typedef void (*ZvLinkProgramFn)(GLuint program);
typedef void (*ZvGetProgramivFn)(GLuint program, GLenum pname, GLint *value);
typedef void (*ZvGetProgramInfoLogFn)(GLuint program, GLsizei max_length,
                                      GLsizei *length, GLchar *info_log);
typedef void (*ZvUniform1iFn)(GLint location, GLint value);

typedef struct ZvCursorGl {
  ZvBindFramebufferFn bind_framebuffer;
  ZvBindBufferFn bind_buffer;
  ZvBlendFuncFn blend_func;
  ZvColorMaskFn color_mask;
  ZvDisableFn disable;
  ZvDrawArraysFn draw_arrays;
  ZvEnableFn enable;
  ZvDisableVertexAttribArrayFn disable_vertex_attrib_array;
  ZvEnableVertexAttribArrayFn enable_vertex_attrib_array;
  ZvGetBooleanvFn get_boolean;
  ZvGetIntegervFn get_integer;
  ZvGetShaderivFn get_shader;
  ZvGetShaderInfoLogFn get_shader_log;
  ZvGetVertexAttribivFn get_vertex_attrib;
  ZvGetVertexAttribPointervFn get_vertex_attrib_pointer;
  ZvIsEnabledFn is_enabled;
  ZvShaderSourceFn shader_source;
  ZvUniform2fFn uniform_2f;
  ZvUniform4fFn uniform_4f;
  ZvUseProgramFn use_program;
  ZvVertexAttribPointerFn vertex_attrib_pointer;
  ZvViewportFn viewport;
  ZvCreateProgramFn create_program;
  ZvCreateShaderFn create_shader;
  ZvAttachShaderFn attach_shader;
  ZvBindAttribLocationFn bind_attrib_location;
  ZvCompileShaderFn compile_shader;
  ZvDeleteProgramFn delete_program;
  ZvDeleteShaderFn delete_shader;
  ZvGetUniformLocationFn get_uniform_location;
  ZvLinkProgramFn link_program;
  ZvGetProgramivFn get_program;
  ZvGetProgramInfoLogFn get_program_log;
  int ready;
  int attempted;
  GLuint program;
  GLint viewport_location;
  GLint color_location;
} ZvCursorGl;

static ZvCursorGl g_cursor_gl;
static int g_cursor_gl_initialized;

static void *cursor_proc(const char *name) {
  return SDL_GL_GetProcAddress(name);
}

static ZvCursorGl cursor_gl_load(void) {
  ZvCursorGl gl;
  gl.bind_framebuffer = (ZvBindFramebufferFn)cursor_proc("glBindFramebuffer");
  gl.bind_buffer = (ZvBindBufferFn)cursor_proc("glBindBuffer");
  gl.blend_func = (ZvBlendFuncFn)cursor_proc("glBlendFunc");
  gl.color_mask = (ZvColorMaskFn)cursor_proc("glColorMask");
  gl.disable = (ZvDisableFn)cursor_proc("glDisable");
  gl.draw_arrays = (ZvDrawArraysFn)cursor_proc("glDrawArrays");
  gl.enable = (ZvEnableFn)cursor_proc("glEnable");
  gl.disable_vertex_attrib_array =
      (ZvDisableVertexAttribArrayFn)cursor_proc("glDisableVertexAttribArray");
  gl.enable_vertex_attrib_array =
      (ZvEnableVertexAttribArrayFn)cursor_proc("glEnableVertexAttribArray");
  gl.get_boolean = (ZvGetBooleanvFn)cursor_proc("glGetBooleanv");
  gl.get_integer = (ZvGetIntegervFn)cursor_proc("glGetIntegerv");
  gl.get_shader = (ZvGetShaderivFn)cursor_proc("glGetShaderiv");
  gl.get_shader_log =
      (ZvGetShaderInfoLogFn)cursor_proc("glGetShaderInfoLog");
  gl.get_vertex_attrib =
      (ZvGetVertexAttribivFn)cursor_proc("glGetVertexAttribiv");
  gl.get_vertex_attrib_pointer =
      (ZvGetVertexAttribPointervFn)cursor_proc("glGetVertexAttribPointerv");
  gl.is_enabled = (ZvIsEnabledFn)cursor_proc("glIsEnabled");
  gl.shader_source = (ZvShaderSourceFn)cursor_proc("glShaderSource");
  gl.uniform_2f = (ZvUniform2fFn)cursor_proc("glUniform2f");
  gl.uniform_4f = (ZvUniform4fFn)cursor_proc("glUniform4f");
  gl.use_program = (ZvUseProgramFn)cursor_proc("glUseProgram");
  gl.vertex_attrib_pointer =
      (ZvVertexAttribPointerFn)cursor_proc("glVertexAttribPointer");
  gl.viewport = (ZvViewportFn)cursor_proc("glViewport");
  gl.create_program = (ZvCreateProgramFn)cursor_proc("glCreateProgram");
  gl.create_shader = (ZvCreateShaderFn)cursor_proc("glCreateShader");
  gl.attach_shader = (ZvAttachShaderFn)cursor_proc("glAttachShader");
  gl.bind_attrib_location =
      (ZvBindAttribLocationFn)cursor_proc("glBindAttribLocation");
  gl.compile_shader = (ZvCompileShaderFn)cursor_proc("glCompileShader");
  gl.delete_program = (ZvDeleteProgramFn)cursor_proc("glDeleteProgram");
  gl.delete_shader = (ZvDeleteShaderFn)cursor_proc("glDeleteShader");
  gl.get_uniform_location =
      (ZvGetUniformLocationFn)cursor_proc("glGetUniformLocation");
  gl.link_program = (ZvLinkProgramFn)cursor_proc("glLinkProgram");
  gl.get_program = (ZvGetProgramivFn)cursor_proc("glGetProgramiv");
  gl.get_program_log =
      (ZvGetProgramInfoLogFn)cursor_proc("glGetProgramInfoLog");
  gl.ready = gl.bind_framebuffer && gl.bind_buffer && gl.blend_func &&
             gl.color_mask && gl.disable && gl.draw_arrays && gl.enable &&
             gl.disable_vertex_attrib_array &&
             gl.enable_vertex_attrib_array && gl.get_boolean &&
             gl.get_integer && gl.get_shader && gl.get_shader_log &&
             gl.get_vertex_attrib && gl.get_vertex_attrib_pointer &&
             gl.is_enabled && gl.shader_source && gl.uniform_2f &&
             gl.uniform_4f && gl.use_program && gl.vertex_attrib_pointer &&
             gl.viewport && gl.create_program && gl.create_shader &&
             gl.attach_shader && gl.bind_attrib_location && gl.compile_shader &&
             gl.delete_program && gl.delete_shader && gl.get_uniform_location &&
             gl.link_program && gl.get_program && gl.get_program_log;
  gl.attempted = 0;
  gl.program = 0;
  gl.viewport_location = -1;
  gl.color_location = -1;
  return gl;
}

static void log_shader_error(const ZvCursorGl *gl, GLuint shader,
                             const char *stage) {
  GLint length = 0;
  char message[512];
  gl->get_shader_log(shader, (GLsizei)sizeof(message), &length, message);
  if (length < 0)
    length = 0;
  if (length >= (GLint)sizeof(message))
    length = (GLint)sizeof(message) - 1;
  message[length] = 0;
  ab_log("[cursor] %s shader failed: %s", stage, message);
}

static void log_program_error(const ZvCursorGl *gl, GLuint program) {
  GLint length = 0;
  char message[512];
  gl->get_program_log(program, (GLsizei)sizeof(message), &length, message);
  if (length < 0)
    length = 0;
  if (length >= (GLint)sizeof(message))
    length = (GLint)sizeof(message) - 1;
  message[length] = 0;
  ab_log("[cursor] program link failed: %s", message);
}

static GLuint compile_shader(const ZvCursorGl *gl, GLenum type,
                             const char *source, const char *stage) {
  GLuint shader = gl->create_shader(type);
  GLint compiled = GL_FALSE;
  const GLchar *sources[] = {source};
  if (!shader)
    return 0;
  gl->shader_source(shader, 1, sources, NULL);
  gl->compile_shader(shader);
  gl->get_shader(shader, GL_COMPILE_STATUS, &compiled);
  if (compiled == GL_FALSE) {
    log_shader_error(gl, shader, stage);
    gl->delete_shader(shader);
    return 0;
  }
  return shader;
}

static int cursor_program_init(ZvCursorGl *gl) {
  static const char vertex_source[] =
      "attribute vec2 a_position;\n"
      "uniform vec2 u_viewport;\n"
      "void main() {\n"
      "  vec2 ndc = vec2(a_position.x / u_viewport.x * 2.0 - 1.0,\n"
      "                  1.0 - a_position.y / u_viewport.y * 2.0);\n"
      "  gl_Position = vec4(ndc, 0.0, 1.0);\n"
      "}\n";
  static const char fragment_source[] =
      "precision mediump float;\n"
      "uniform vec4 u_color;\n"
      "void main() { gl_FragColor = u_color; }\n";
  GLuint vertex_shader;
  GLuint fragment_shader;
  GLint linked = GL_FALSE;

  if (!gl->ready || gl->attempted)
    return gl->program != 0;
  gl->attempted = 1;
  vertex_shader = compile_shader(gl, GL_VERTEX_SHADER, vertex_source, "vertex");
  fragment_shader =
      compile_shader(gl, GL_FRAGMENT_SHADER, fragment_source, "fragment");
  if (!vertex_shader || !fragment_shader) {
    if (vertex_shader)
      gl->delete_shader(vertex_shader);
    if (fragment_shader)
      gl->delete_shader(fragment_shader);
    return 0;
  }
  gl->program = gl->create_program();
  if (!gl->program) {
    gl->delete_shader(vertex_shader);
    gl->delete_shader(fragment_shader);
    return 0;
  }
  gl->attach_shader(gl->program, vertex_shader);
  gl->attach_shader(gl->program, fragment_shader);
  gl->bind_attrib_location(gl->program, 0, "a_position");
  gl->link_program(gl->program);
  gl->get_program(gl->program, GL_LINK_STATUS, &linked);
  gl->delete_shader(vertex_shader);
  gl->delete_shader(fragment_shader);
  if (linked == GL_FALSE) {
    log_program_error(gl, gl->program);
    gl->delete_program(gl->program);
    gl->program = 0;
    return 0;
  }
  gl->viewport_location = gl->get_uniform_location(gl->program, "u_viewport");
  gl->color_location = gl->get_uniform_location(gl->program, "u_color");
  if (gl->viewport_location < 0 || gl->color_location < 0) {
    ab_log("[cursor] shader uniforms unavailable");
    gl->delete_program(gl->program);
    gl->program = 0;
    return 0;
  }
  return 1;
}

static void restore_enabled(const ZvCursorGl *gl, GLenum capability,
                            GLboolean enabled) {
  if (enabled)
    gl->enable(capability);
  else
    gl->disable(capability);
}

static void draw_geometry(const ZvCursorGl *gl, const GLfloat *vertices,
                          GLsizei vertex_count, GLfloat red, GLfloat green,
                          GLfloat blue) {
  gl->uniform_4f(gl->color_location, red, green, blue, 1.0f);
  gl->enable_vertex_attrib_array(0);
  gl->vertex_attrib_pointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertices);
  gl->draw_arrays(GL_TRIANGLES, 0, vertex_count);
}

void zv_cursor_draw(int framebuffer_width, int framebuffer_height) {
  float pointer_x = 0.0f;
  float pointer_y = 0.0f;
  int visible = 0;
  int logical_width = 640;
  int logical_height = 480;
  GLint previous_framebuffer = 0;
  GLint previous_array_buffer = 0;
  GLint previous_program = 0;
  GLint previous_viewport[4] = {0, 0, 0, 0};
  GLint previous_blend_source = GL_ONE;
  GLint previous_blend_destination = GL_ZERO;
  GLint previous_attribute_enabled = 0;
  GLint previous_attribute_size = 4;
  GLint previous_attribute_type = GL_FLOAT;
  GLint previous_attribute_normalized = GL_FALSE;
  GLint previous_attribute_stride = 0;
  GLint previous_attribute_buffer = 0;
  void *previous_attribute_pointer = NULL;
  GLboolean previous_blend;
  GLboolean previous_depth;
  GLboolean previous_cull;
  GLboolean previous_scissor;
  GLboolean previous_stencil;
  GLboolean previous_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  GLfloat x;
  GLfloat y;
  GLfloat sx;
  GLfloat sy;
  GLfloat outer[18];
  GLfloat inner[18];

  zv_input_pointer_position(&pointer_x, &pointer_y, &visible, &logical_width,
                            &logical_height);
  if (!visible || framebuffer_width <= 0 || framebuffer_height <= 0)
    return;
  if (!g_cursor_gl_initialized) {
    g_cursor_gl = cursor_gl_load();
    g_cursor_gl_initialized = 1;
  }
  if (!cursor_program_init(&g_cursor_gl))
    return;

  g_cursor_gl.get_integer(GL_FRAMEBUFFER_BINDING, &previous_framebuffer);
  g_cursor_gl.get_integer(GL_ARRAY_BUFFER_BINDING, &previous_array_buffer);
  g_cursor_gl.get_integer(GL_CURRENT_PROGRAM, &previous_program);
  g_cursor_gl.get_integer(GL_VIEWPORT, previous_viewport);
  g_cursor_gl.get_integer(GL_BLEND_SRC_ALPHA, &previous_blend_source);
  g_cursor_gl.get_integer(GL_BLEND_DST_ALPHA, &previous_blend_destination);
  g_cursor_gl.get_boolean(GL_COLOR_WRITEMASK, previous_mask);
  g_cursor_gl.get_vertex_attrib(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED,
                                &previous_attribute_enabled);
  g_cursor_gl.get_vertex_attrib(0, GL_VERTEX_ATTRIB_ARRAY_SIZE,
                                &previous_attribute_size);
  g_cursor_gl.get_vertex_attrib(0, GL_VERTEX_ATTRIB_ARRAY_TYPE,
                                &previous_attribute_type);
  g_cursor_gl.get_vertex_attrib(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,
                                &previous_attribute_normalized);
  g_cursor_gl.get_vertex_attrib(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE,
                                &previous_attribute_stride);
  g_cursor_gl.get_vertex_attrib(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,
                                &previous_attribute_buffer);
  g_cursor_gl.get_vertex_attrib_pointer(0, GL_VERTEX_ATTRIB_ARRAY_POINTER,
                                        &previous_attribute_pointer);
  previous_blend = g_cursor_gl.is_enabled(GL_BLEND);
  previous_depth = g_cursor_gl.is_enabled(GL_DEPTH_TEST);
  previous_cull = g_cursor_gl.is_enabled(GL_CULL_FACE);
  previous_scissor = g_cursor_gl.is_enabled(GL_SCISSOR_TEST);
  previous_stencil = g_cursor_gl.is_enabled(GL_STENCIL_TEST);

  g_cursor_gl.bind_framebuffer(GL_FRAMEBUFFER, 0);
  g_cursor_gl.viewport(0, 0, framebuffer_width, framebuffer_height);
  g_cursor_gl.disable(GL_DEPTH_TEST);
  g_cursor_gl.disable(GL_CULL_FACE);
  g_cursor_gl.disable(GL_SCISSOR_TEST);
  g_cursor_gl.disable(GL_STENCIL_TEST);
  g_cursor_gl.enable(GL_BLEND);
  g_cursor_gl.blend_func(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  g_cursor_gl.color_mask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  g_cursor_gl.bind_buffer(GL_ARRAY_BUFFER, 0);
  g_cursor_gl.use_program(g_cursor_gl.program);
  g_cursor_gl.uniform_2f(g_cursor_gl.viewport_location,
                         (GLfloat)framebuffer_width,
                         (GLfloat)framebuffer_height);

  x = pointer_x * (GLfloat)framebuffer_width / (GLfloat)logical_width;
  y = pointer_y * (GLfloat)framebuffer_height / (GLfloat)logical_height;
  sx = (GLfloat)framebuffer_width / (GLfloat)logical_width;
  sy = (GLfloat)framebuffer_height / (GLfloat)logical_height;

  /* Two small triangle lists avoid the old per-pixel glScissor/glClear loop,
   * which was dozens of synchronous clears per frame on the H700 GPU. */
  {
    static const GLfloat outer_shape[] = {
        0.0f, 0.0f,  0.0f, 28.0f, 8.0f, 20.0f,
        0.0f, 0.0f,  8.0f, 20.0f, 24.0f, 20.0f,
        8.0f, 20.0f, 15.0f, 35.0f, 21.0f, 32.0f,
    };
    static const GLfloat inner_shape[] = {
        3.0f, 5.0f,  3.0f, 23.0f, 8.0f, 18.0f,
        3.0f, 5.0f,  8.0f, 18.0f, 20.0f, 18.0f,
        8.0f, 18.0f, 14.0f, 30.0f, 18.0f, 28.0f,
    };
    for (size_t index = 0; index < sizeof(outer_shape) / sizeof(outer_shape[0]);
         index += 2) {
      outer[index] = x + outer_shape[index] * sx;
      outer[index + 1] = y + outer_shape[index + 1] * sy;
      inner[index] = x + inner_shape[index] * sx;
      inner[index + 1] = y + inner_shape[index + 1] * sy;
    }
  }
  draw_geometry(&g_cursor_gl, outer, 9, 0.0f, 0.0f, 0.0f);
  draw_geometry(&g_cursor_gl, inner, 9, 0.82f, 0.96f, 1.0f);

  g_cursor_gl.color_mask(previous_mask[0], previous_mask[1], previous_mask[2],
                         previous_mask[3]);
  g_cursor_gl.blend_func((GLenum)previous_blend_source,
                         (GLenum)previous_blend_destination);
  restore_enabled(&g_cursor_gl, GL_BLEND, previous_blend);
  restore_enabled(&g_cursor_gl, GL_DEPTH_TEST, previous_depth);
  restore_enabled(&g_cursor_gl, GL_CULL_FACE, previous_cull);
  restore_enabled(&g_cursor_gl, GL_SCISSOR_TEST, previous_scissor);
  restore_enabled(&g_cursor_gl, GL_STENCIL_TEST, previous_stencil);
  g_cursor_gl.viewport(previous_viewport[0], previous_viewport[1],
                       previous_viewport[2], previous_viewport[3]);
  g_cursor_gl.use_program((GLuint)previous_program);
  g_cursor_gl.bind_buffer(GL_ARRAY_BUFFER, (GLuint)previous_attribute_buffer);
  g_cursor_gl.vertex_attrib_pointer(
      0, previous_attribute_size, (GLenum)previous_attribute_type,
      (GLboolean)previous_attribute_normalized, previous_attribute_stride,
      previous_attribute_pointer);
  if (previous_attribute_enabled)
    g_cursor_gl.enable_vertex_attrib_array(0);
  else
    g_cursor_gl.disable_vertex_attrib_array(0);
  g_cursor_gl.bind_buffer(GL_ARRAY_BUFFER, (GLuint)previous_array_buffer);
  g_cursor_gl.bind_framebuffer(GL_FRAMEBUFFER, (GLuint)previous_framebuffer);
}
