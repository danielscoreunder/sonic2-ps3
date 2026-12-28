// Small software rasteriser for the subset of OpenGL 1.x that RSDKv4 uses. Byte-order neutral.
#include <vitaGL.h>
#include <string.h>
#include <math.h>
#include <vector>
#include <map>
#include <algorithm>
namespace {
struct Tex { int w=0,h=0; bool linear=false; std::vector<uint8_t> px; };
std::map<GLuint,Tex> textures; std::map<GLuint,GLuint> fbos; GLuint nextId=1, boundTex=0, boundFbo=0;
int sw=PS3_W, sh=PS3_H; std::vector<uint8_t> color(sw*sh*4); std::vector<float> depth(sw*sh,1e30f);
struct M { float m[16]; };
M ident(){ M r={{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1}}; return r; }
M mul(const M&a,const float*b){ M r; for(int c=0;c<4;c++)for(int w=0;w<4;w++){ float s=0; for(int k=0;k<4;k++)s+=a.m[k*4+w]*b[c*4+k]; r.m[c*4+w]=s;} return r; }
std::vector<M> stack[3]={{ident()},{ident()},{ident()}}; int mode=0;
M &top(){ return stack[mode].back(); }
struct Arr { int n; GLenum type; int stride; const uint8_t*p; } va,ta,ca,na;
bool onTex,onBlend,onDepth,onCull,onLight,aTex,aColor,aNormal;
int vx,vy,vw=PS3_W,vh=PS3_H; float clearC[4]={0,0,0,1};
float lAmb[4]={0,0,0,1}, lDif[4]={1,1,1,1}, lPos[4]={0,0,1,0};
struct V { float x,y,z,w,u,v,r,g,b,a; };
V lerp(const V&a,const V&b,float t){ V o; const float*p=&a.x,*q=&b.x; float*d=&o.x; for(int i=0;i<10;i++)d[i]=p[i]+(q[i]-p[i])*t; return o; }
V fetch(int i){
  float p[3]={0,0,0}; memcpy(p, va.p+i*va.stride, va.n*4);
  const float*mv=stack[0].back().m, *pr=stack[1].back().m; float e[4],c[4];
  for(int r=0;r<4;r++)e[r]=mv[r]*p[0]+mv[4+r]*p[1]+mv[8+r]*p[2]+mv[12+r];
  for(int r=0;r<4;r++)c[r]=pr[r]*e[0]+pr[4+r]*e[1]+pr[8+r]*e[2]+pr[12+r]*e[3];
  V o={c[0],c[1],c[2],c[3],0,0,1,1,1,1};
  if(aTex){ float t[2]; memcpy(t,ta.p+i*ta.stride,8); const float*tm=stack[2].back().m; o.u=tm[0]*t[0]+tm[4]*t[1]+tm[12]; o.v=tm[1]*t[0]+tm[5]*t[1]+tm[13]; }
  if(aColor){ const uint8_t*k=ca.p+i*ca.stride; o.r=k[0]/255.f; o.g=k[1]/255.f; o.b=k[2]/255.f; o.a=k[3]/255.f; }
  if(onLight&&aNormal){ // default GL material
    float n[3],en[3]; memcpy(n,na.p+i*na.stride,12); for(int r=0;r<3;r++)en[r]=mv[r]*n[0]+mv[4+r]*n[1]+mv[8+r]*n[2];
    float nl=sqrtf(en[0]*en[0]+en[1]*en[1]+en[2]*en[2]), ll=sqrtf(lPos[0]*lPos[0]+lPos[1]*lPos[1]+lPos[2]*lPos[2]);
    float d=nl>0&&ll>0?std::max(0.f,(en[0]*lPos[0]+en[1]*lPos[1]+en[2]*lPos[2])/(nl*ll)):0;
    o.r=std::min(1.f,.04f+.2f*lAmb[0]+.8f*lDif[0]*d); o.g=std::min(1.f,.04f+.2f*lAmb[1]+.8f*lDif[1]*d); o.b=std::min(1.f,.04f+.2f*lAmb[2]+.8f*lDif[2]*d); o.a=1; }
  return o;
}
void sample(const Tex&t,float u,float v,float*o){
  auto at=[&](int x,int y){ x=x<0?0:x>=t.w?t.w-1:x; y=y<0?0:y>=t.h?t.h-1:y; return &t.px[(y*t.w+x)*4]; };
  float x=u*t.w,y=v*t.h;
  if(!t.linear){ const uint8_t*p=at((int)floorf(x),(int)floorf(y)); for(int i=0;i<4;i++)o[i]=p[i]/255.f; return; }
  x-=.5f;y-=.5f; int ix=(int)floorf(x),iy=(int)floorf(y); float fx=x-ix,fy=y-iy;
  const uint8_t*a=at(ix,iy),*b=at(ix+1,iy),*c=at(ix,iy+1),*d=at(ix+1,iy+1);
  for(int i=0;i<4;i++)o[i]=((a[i]*(1-fx)+b[i]*fx)*(1-fy)+(c[i]*(1-fx)+d[i]*fx)*fy)/255.f;
}
void raster(V a,V b,V c){
  uint8_t*dst=color.data(); float*zb=depth.data(); int tw=sw,th=sh;
  if(boundFbo){ Tex&f=textures[fbos[boundFbo]]; if(f.px.empty())return; dst=f.px.data(); tw=f.w; th=f.h; zb=0; }
  V*v[3]={&a,&b,&c}; float x[3],y[3],z[3],iw[3];
  for(int i=0;i<3;i++){ iw[i]=1/v[i]->w; x[i]=vx+(v[i]->x*iw[i]+1)*.5f*vw; y[i]=vy+(v[i]->y*iw[i]+1)*.5f*vh; z[i]=v[i]->z*iw[i]; }
  float area=(x[1]-x[0])*(y[2]-y[0])-(x[2]-x[0])*(y[1]-y[0]);
  if(area==0||(onCull&&area<0))return;
  int x0=std::max(std::max(0,vx),(int)floorf(std::min({x[0],x[1],x[2]}))), x1=std::min(std::min(tw,vx+vw),(int)ceilf(std::max({x[0],x[1],x[2]})));
  int y0=std::max(std::max(0,vy),(int)floorf(std::min({y[0],y[1],y[2]}))), y1=std::min(std::min(th,vy+vh),(int)ceilf(std::max({y[0],y[1],y[2]})));
  const Tex*t=0; if(onTex&&aTex){ auto it=textures.find(boundTex); if(it!=textures.end()&&!it->second.px.empty())t=&it->second; }
  float inv=1/area;
  float dx[3]={(y[1]-y[2])*inv,(y[2]-y[0])*inv,(y[0]-y[1])*inv};
  for(int py=y0;py<y1;py++){
    float cx=x0+.5f,cy=py+.5f, w[3];
    for(int i=0;i<3;i++){ int j=(i+1)%3,k=(i+2)%3; w[i]=((x[k]-x[j])*(cy-y[j])-(y[k]-y[j])*(cx-x[j]))*inv; }
    for(int px=x0;px<x1;px++,w[0]+=dx[0],w[1]+=dx[1],w[2]+=dx[2]){
      if(w[0]<-1e-5f||w[1]<-1e-5f||w[2]<-1e-5f)continue;
      int o=py*tw+px;
      if(onDepth&&zb){ float d=w[0]*z[0]+w[1]*z[1]+w[2]*z[2]; if(d>=zb[o])continue; zb[o]=d; }
      float p0=w[0]*iw[0],p1=w[1]*iw[1],p2=w[2]*iw[2], n=1/(p0+p1+p2); p0*=n;p1*=n;p2*=n;
      float s[4]={p0*a.r+p1*b.r+p2*c.r, p0*a.g+p1*b.g+p2*c.g, p0*a.b+p1*b.b+p2*c.b, p0*a.a+p1*b.a+p2*c.a};
      if(t){ float q[4]; sample(*t,p0*a.u+p1*b.u+p2*c.u,p0*a.v+p1*b.v+p2*c.v,q); for(int i=0;i<4;i++)s[i]*=q[i]; }
      uint8_t*d=dst+o*4; float al=onBlend?s[3]:1;
      if(al<=0)continue;
      for(int i=0;i<3;i++)d[i]=(uint8_t)(s[i]*al*255+d[i]*(1-al)+.5f);
      d[3]=255;
    }
  }
}
void upload(Tex&t,int X,int Y,int w,int h,GLenum type,const void*data){
  if(!data)return;
  for(int y=0;y<h;y++)for(int x=0;x<w;x++){
    if(X+x>=t.w||Y+y>=t.h)continue;
    uint8_t*d=&t.px[((Y+y)*t.w+X+x)*4]; int i=y*w+x;
    if(type==GL_UNSIGNED_BYTE){ memcpy(d,(const uint8_t*)data+i*4,4); continue; }
    unsigned p=((const uint16_t*)data)[i];
    if(type==GL_UNSIGNED_SHORT_4_4_4_4){ d[0]=(p>>12)*17; d[1]=(p>>8&15)*17; d[2]=(p>>4&15)*17; d[3]=(p&15)*17; }
    else if(type==GL_UNSIGNED_SHORT_5_5_5_1){ d[0]=(p>>11)*255/31; d[1]=(p>>6&31)*255/31; d[2]=(p>>1&31)*255/31; d[3]=p&1?255:0; }
    else { d[0]=(p>>11)*255/31; d[1]=(p>>5&63)*255/63; d[2]=(p&31)*255/31; d[3]=255; }
  }
}
void flag(GLenum c,bool on){ if(c==GL_TEXTURE_2D)onTex=on; else if(c==GL_BLEND)onBlend=on; else if(c==GL_DEPTH_TEST)onDepth=on; else if(c==GL_CULL_FACE)onCull=on; else if(c==GL_LIGHTING)onLight=on; }
void client(GLenum c,bool on){ if(c==GL_TEXTURE_COORD_ARRAY)aTex=on; else if(c==GL_COLOR_ARRAY)aColor=on; else if(c==GL_NORMAL_ARRAY)aNormal=on; }
Arr arr(int n,GLenum t,int s,const void*p,int size){ Arr a={n,t,s?s:n*size,(const uint8_t*)p}; return a; }
}
namespace softgl { const uint8_t*screen(){ return color.data(); } void resize(int w,int h){ sw=vw=w; sh=vh=h; color.assign(w*h*4,0); depth.assign(w*h,1e30f); } }
void glEnable(GLenum c){flag(c,true);} void glDisable(GLenum c){flag(c,false);}
void glEnableClientState(GLenum c){client(c,true);} void glDisableClientState(GLenum c){client(c,false);}
void glBlendFunc(GLenum,GLenum){} // the engine only ever asks for source alpha
void glClearColor(float r,float g,float b,float a){clearC[0]=r;clearC[1]=g;clearC[2]=b;clearC[3]=a;}
void glClear(GLbitfield m){
  if(m&GL_DEPTH_BUFFER_BIT)depth.assign(depth.size(),1e30f);
  if(m&GL_COLOR_BUFFER_BIT){ std::vector<uint8_t>&c=boundFbo?textures[fbos[boundFbo]].px:color; for(size_t i=0;i<c.size();i+=4)for(int k=0;k<4;k++)c[i+k]=(uint8_t)(clearC[k]*255); }
}
void glViewport(GLint x,GLint y,GLsizei w,GLsizei h){vx=x;vy=y;vw=w;vh=h;}
void glGetIntegerv(GLenum n,GLint*o){ if(n==GL_FRAMEBUFFER_BINDING)*o=boundFbo; }
void glMatrixMode(GLenum m){mode=m-GL_MODELVIEW;}
void glLoadIdentity(){top()=ident();} void glLoadMatrixf(const float*m){memcpy(top().m,m,64);} void glMultMatrixf(const float*m){top()=mul(top(),m);}
void glScalef(float x,float y,float z){ float m[16]={x,0,0,0, 0,y,0,0, 0,0,z,0, 0,0,0,1}; glMultMatrixf(m); }
void glOrthof(float l,float r,float b,float t,float n,float f){ float m[16]={2/(r-l),0,0,0, 0,2/(t-b),0,0, 0,0,-2/(f-n),0, -(r+l)/(r-l),-(t+b)/(t-b),-(f+n)/(f-n),1}; glMultMatrixf(m); }
void glPushMatrix(){stack[mode].push_back(top());} void glPopMatrix(){ if(stack[mode].size()>1)stack[mode].pop_back(); }
void glVertexPointer(GLint n,GLenum t,GLsizei s,const void*p){va=arr(n,t,s,p,4);}
void glTexCoordPointer(GLint n,GLenum t,GLsizei s,const void*p){ta=arr(n,t,s,p,4);}
void glColorPointer(GLint n,GLenum t,GLsizei s,const void*p){ca=arr(n,t,s,p,1);}
void glNormalPointer(GLenum t,GLsizei s,const void*p){na=arr(3,t,s,p,4);}
void glDrawElements(GLenum,GLsizei count,GLenum,const void*ix){
  const uint16_t*i=(const uint16_t*)ix;
  for(int k=0;k+2<count;k+=3){
    V in[3]={fetch(i[k]),fetch(i[k+1]),fetch(i[k+2])}, out[4]; int n=0; const float near=1e-3f;
    for(int e=0;e<3;e++){ const V&p=in[e],&q=in[(e+1)%3]; if(p.w>near)out[n++]=p; if((p.w>near)!=(q.w>near))out[n++]=lerp(p,q,(near-p.w)/(q.w-p.w)); }
    for(int t=2;t<n;t++)raster(out[0],out[t-1],out[t]);
  }
}
void glGenTextures(GLsizei n,GLuint*o){ while(n--)*o++=nextId++; }
void glDeleteTextures(GLsizei n,const GLuint*i){ while(n--)textures.erase(*i++); }
void glBindTexture(GLenum,GLuint t){boundTex=t;}
void glTexImage2D(GLenum,GLint,GLint,GLsizei w,GLsizei h,GLint,GLenum,GLenum type,const void*d){ Tex&t=textures[boundTex]; t.w=w;t.h=h; t.px.assign(w*h*4,0); upload(t,0,0,w,h,type,d); }
void glTexSubImage2D(GLenum,GLint,GLint x,GLint y,GLsizei w,GLsizei h,GLenum,GLenum type,const void*d){ upload(textures[boundTex],x,y,w,h,type,d); }
void glTexParameterf(GLenum,GLenum p,float v){ if(p==GL_TEXTURE_MAG_FILTER)textures[boundTex].linear=v==GL_LINEAR; }
void glGenFramebuffers(GLsizei n,GLuint*o){glGenTextures(n,o);}
void glDeleteFramebuffers(GLsizei n,const GLuint*i){ while(n--)fbos.erase(*i++); }
void glBindFramebuffer(GLenum,GLuint f){boundFbo=f;}
void glFramebufferTexture2D(GLenum,GLenum,GLenum,GLuint t,GLint){fbos[boundFbo]=t;}
void glLightfv(GLenum,GLenum n,const float*v){ float*d=n==GL_AMBIENT?lAmb:n==GL_DIFFUSE?lDif:lPos; memcpy(d,v,16); }
