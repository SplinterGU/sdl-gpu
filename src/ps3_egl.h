/* PS3: SDL2 does not create OpenGL contexts there, RSXGL provides them through EGL. The SDL_GL_*
 * calls of the GL renderer are mapped to these. SDL2 has to leave the RSX alone (hint
 * PS3_VIDEO_OPENGL); its window keeps delivering the events. */
#ifndef PS3_EGL_H
#define PS3_EGL_H

#include <EGL/egl.h>
#define GL3_PROTOTYPES
#include <GL3/gl3.h>
#include "SDL.h"

static EGLDisplay ps3_display = EGL_NO_DISPLAY;
static EGLSurface ps3_surface = EGL_NO_SURFACE;

static SDL_GLContext ps3_GL_CreateContext(SDL_Window* window)
{
    static const EGLint attribs[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                                      EGL_DEPTH_SIZE, 16, EGL_NONE };
    EGLConfig config;
    EGLint count = 0;
    EGLContext context;
    (void)window;

    if(ps3_display == EGL_NO_DISPLAY)
    {
        ps3_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if(!eglInitialize(ps3_display, NULL, NULL))
            return NULL;
    }
    if(!eglChooseConfig(ps3_display, attribs, &config, 1, &count) || count < 1)
        return NULL;
    if(ps3_surface == EGL_NO_SURFACE)
        ps3_surface = eglCreateWindowSurface(ps3_display, config, 0, 0);
    context = eglCreateContext(ps3_display, config, 0, 0);
    if(context == EGL_NO_CONTEXT || !eglMakeCurrent(ps3_display, ps3_surface, ps3_surface, context))
        return NULL;
    return (SDL_GLContext)context;
}

static int ps3_GL_MakeCurrent(SDL_Window* window, SDL_GLContext context)
{
    (void)window;
    return eglMakeCurrent(ps3_display, ps3_surface, ps3_surface, (EGLContext)context) ? 0 : -1;
}

static void ps3_GL_DeleteContext(SDL_GLContext context)
{
    eglDestroyContext(ps3_display, (EGLContext)context);
}

static void ps3_GL_SwapWindow(SDL_Window* window)
{
    (void)window;
    eglSwapBuffers(ps3_display, ps3_surface);
}

/* RSXGL has no eglSwapInterval: it always waits for the vertical retrace */
static int ps3_GL_SetSwapInterval(int interval)
{
    return interval == 1 ? 0 : -1;
}

/* Not implemented by RSXGL: reading a uniform back leaves the values untouched */
static void ps3_glGetUniformfv(GLuint program, GLint location, GLfloat* values)
{
    (void)program; (void)location; (void)values;
}
#define glGetUniformfv ps3_glGetUniformfv

/* The surface has the size of the video mode of the console */
static void ps3_GL_GetDrawableSize(SDL_Window* window, int* w, int* h)
{
    EGLint value = 0;
    if(ps3_surface == EGL_NO_SURFACE)
    {
        SDL_GetWindowSize(window, w, h);
        return;
    }
    eglQuerySurface(ps3_display, ps3_surface, EGL_WIDTH, &value);
    if(w != NULL) *w = value;
    eglQuerySurface(ps3_display, ps3_surface, EGL_HEIGHT, &value);
    if(h != NULL) *h = value;
}

static int ps3_GL_SetAttribute(SDL_GLattr attr, int value)
{
    (void)attr; (void)value;
    return 0;
}

static int ps3_GL_GetAttribute(SDL_GLattr attr, int* value)
{
    *value = attr == SDL_GL_ALPHA_SIZE ? 8 : attr == SDL_GL_DEPTH_SIZE ? 16 : 0;
    return 0;
}

#define SDL_GL_CreateContext    ps3_GL_CreateContext
#define SDL_GL_MakeCurrent      ps3_GL_MakeCurrent
#define SDL_GL_DeleteContext    ps3_GL_DeleteContext
#define SDL_GL_SwapWindow       ps3_GL_SwapWindow
#define SDL_GL_SetSwapInterval  ps3_GL_SetSwapInterval
#define SDL_GL_GetDrawableSize  ps3_GL_GetDrawableSize
#define SDL_GL_SetAttribute     ps3_GL_SetAttribute
#define SDL_GL_GetAttribute     ps3_GL_GetAttribute
#define SDL_WINDOW_OPENGL       0      /* the window is a plain one */

#endif
