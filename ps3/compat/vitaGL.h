// PS3 has no OpenGL: the engine's fixed-function GL calls are drawn by SoftGL.cpp
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef unsigned GLenum, GLuint, GLboolean, GLbitfield; typedef int GLint, GLsizei; typedef float GLfloat; typedef unsigned char GLubyte;
enum { GL_FALSE=0, GL_TRUE=1, GL_TRIANGLES=4, GL_SRC_ALPHA=0x302, GL_ONE_MINUS_SRC_ALPHA=0x303, GL_CULL_FACE=0xB44, GL_LIGHTING=0xB50,
 GL_DEPTH_TEST=0xB71, GL_BLEND=0xBE2, GL_DITHER=0xBD0, GL_TEXTURE_2D=0xDE1, GL_UNSIGNED_BYTE=0x1401, GL_UNSIGNED_SHORT=0x1403, GL_FLOAT=0x1406,
 GL_MODELVIEW=0x1700, GL_PROJECTION=0x1701, GL_TEXTURE=0x1702, GL_RGB=0x1907, GL_RGBA=0x1908, GL_NEAREST=0x2600, GL_LINEAR=0x2601,
 GL_TEXTURE_MAG_FILTER=0x2800, GL_TEXTURE_MIN_FILTER=0x2801, GL_TEXTURE_WRAP_S=0x2802, GL_TEXTURE_WRAP_T=0x2803, GL_CLAMP_TO_EDGE=0x812F,
 GL_UNSIGNED_SHORT_4_4_4_4=0x8033, GL_UNSIGNED_SHORT_5_5_5_1=0x8034, GL_UNSIGNED_SHORT_5_6_5=0x8363,
 GL_VERTEX_ARRAY=0x8074, GL_NORMAL_ARRAY=0x8075, GL_COLOR_ARRAY=0x8076, GL_TEXTURE_COORD_ARRAY=0x8078,
 GL_LIGHT0=0x4000, GL_AMBIENT=0x1200, GL_DIFFUSE=0x1201, GL_POSITION=0x1203,
 GL_DEPTH_BUFFER_BIT=0x100, GL_COLOR_BUFFER_BIT=0x4000,
 GL_FRAMEBUFFER=0x8D40, GL_FRAMEBUFFER_BINDING=0x8CA6, GL_COLOR_ATTACHMENT0=0x8CE0 };
void glEnable(GLenum); void glDisable(GLenum); void glEnableClientState(GLenum); void glDisableClientState(GLenum);
void glBlendFunc(GLenum,GLenum); void glClear(GLbitfield); void glClearColor(float,float,float,float); void glViewport(GLint,GLint,GLsizei,GLsizei);
void glGetIntegerv(GLenum,GLint*);
void glMatrixMode(GLenum); void glLoadIdentity(); void glLoadMatrixf(const float*); void glMultMatrixf(const float*); void glScalef(float,float,float);
void glPushMatrix(); void glPopMatrix(); void glOrthof(float,float,float,float,float,float);
void glVertexPointer(GLint,GLenum,GLsizei,const void*); void glTexCoordPointer(GLint,GLenum,GLsizei,const void*);
void glColorPointer(GLint,GLenum,GLsizei,const void*); void glNormalPointer(GLenum,GLsizei,const void*);
void glDrawElements(GLenum,GLsizei,GLenum,const void*);
void glGenTextures(GLsizei,GLuint*); void glDeleteTextures(GLsizei,const GLuint*); void glBindTexture(GLenum,GLuint);
void glTexImage2D(GLenum,GLint,GLint,GLsizei,GLsizei,GLint,GLenum,GLenum,const void*);
void glTexSubImage2D(GLenum,GLint,GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,const void*);
void glTexParameterf(GLenum,GLenum,float);
inline void glTexParameteri(GLenum t,GLenum p,GLint v){ glTexParameterf(t,p,(float)v); }
void glGenFramebuffers(GLsizei,GLuint*); void glDeleteFramebuffers(GLsizei,const GLuint*); void glBindFramebuffer(GLenum,GLuint);
void glFramebufferTexture2D(GLenum,GLenum,GLenum,GLuint,GLint);
void glLightfv(GLenum,GLenum,const float*);
// the Vita code path calls these; PS3Overlay.cpp provides them
#define PS3_W 640
#define PS3_H 360
#define SCE_GXM_MULTISAMPLE_NONE 0
void vglInitExtended(int,int,int,int,int);
inline void vglWaitVblankStart(int){}
void vglSwapBuffers(int);
namespace softgl { const uint8_t *screen(); void resize(int w,int h); } // RGBA bytes, bottom row first
