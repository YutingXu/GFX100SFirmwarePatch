/* SPDX-License-Identifier: GPL-2.0-only
 * Render exact RGB0 LUT nodes as synthetic patches. Exercise the production
 * router and packager, then ask an independent OS decoder to render both
 * renditions. This does not simulate the XP4 demosaic or interpolation. */
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <time.h>
#include "pro_still_export.h"
#include <stdio.h>
#include <string.h>
#include "pro_hdr_heif_neon.h"
#include "pro_hw_lut_rawconv.h"

enum { W=512,H=128,N=W*H };
static u8 rgb[3*N],gray[N/64],gain[N],out[N*4];
static u16 grid[N/64],identity[16384];
static float pixels[4*N], ref[12], base[12], hdr[12];
static u32 film,custom;
u32 gfx_pro_native_menus_get_jpeg_hdr(void) { return 0; }
static u32 get_film(void) { return film; }
static u32 get_custom(void) { return custom; }
static void stock(const void *ctx,u32 live,u8 *bypass,u8 *id) {
    (void)ctx; (void)live;
    *bypass=1; *id=0;
}

static void inspect(const u8 *data,u32 len,int mode,float *samples) {
    CFDataRef file=CFDataCreate(NULL,data,len);
    CGImageSourceRef src=CGImageSourceCreateWithData(file,NULL);
    assert(src);
    CFDictionaryRef aux=CGImageSourceCopyAuxiliaryDataInfoAtIndex(src,0,kCGImageAuxiliaryDataTypeISOGainMap);
    assert((aux!=NULL)==(mode!=0));
    if (aux) CFRelease(aux);
    CFMutableDictionaryRef options=CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(options,kCGImageSourceDecodeRequest,
                         mode==2 ? kCGImageSourceDecodeToHDR : kCGImageSourceDecodeToSDR);
    CFDictionarySetValue(options,kCGImageSourceShouldCacheImmediately,kCFBooleanTrue);
    CGImageRef img=CGImageSourceCreateImageAtIndex(src,0,options);
    assert(img && CGImageGetWidth(img)==W && CGImageGetHeight(img)==H);
    if (mode==2) assert(CGImageGetContentHeadroom(img)>7.9);
    CGColorSpaceRef linear=CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    memset(pixels,0,sizeof pixels);
    CGContextRef ctx=CGBitmapContextCreate(pixels,W,H,32,W*16,linear,
        kCGImageAlphaPremultipliedLast|kCGBitmapFloatComponents|kCGBitmapByteOrder32Little);
    assert(ctx && CGContextSetEDRTargetHeadroom(ctx,8.0f));
    CGContextDrawImage(ctx,CGRectMake(0,0,W,H),img);
    for (int i=0;i<4;i++) {
        const float *p=pixels+4*((H/2)*W+i*128+64);
        assert(p[3]>.99f);
        memcpy(samples+3*i,p,3*sizeof(float));
    }
    CGContextRelease(ctx);
    CGColorSpaceRelease(linear);
    CGImageRelease(img);
    CFRelease(options);
    CFRelease(src);
    CFRelease(file);
}

static void check_look(const char *name,u32 render) {
    u8 bypass,id;
    void *ptr=identity;
    gfx_pro_hwlut_live_film_sim_to_lut(NULL,0,&bypass,&id);
    if (film || custom>=2) assert(!bypass && id==4 && gfx_pro_hwlut_live_get_ptr(&ptr,id));
    else assert(bypass && !id);
    const u16 *node=(const u16 *)ptr + 4*(11+8*16+6*256);
    for (int i=0;i<N;i++)
        for (int c=0;c<3;c++) rgb[i*3+c]=(node[c]*255u+2047u)/4095u;
    CGColorSpaceRef space=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef provider=CGDataProviderCreateWithData(NULL,rgb,sizeof rgb,NULL);
    CGImageRef image=CGImageCreate(W,H,8,24,3*W,space,kCGImageAlphaNone,provider,NULL,0,kCGRenderingIntentDefault);
    CFMutableDataRef jpg=CFDataCreateMutable(NULL,0);
    CGImageDestinationRef dest=CGImageDestinationCreateWithData(jpg,CFSTR("public.jpeg"),1,NULL);
    CGImageDestinationAddImage(dest,image,NULL);
    assert(CGImageDestinationFinalize(dest));
    const u8 *p=CFDataGetBytePtr(jpg);
    u32 n=CFDataGetLength(jpg);
    inspect(p,n,0,ref);
    ProUhdrSource src={{1,render,W,H},grid,sizeof grid,W/4,4096,8};
    ProUhdrMap map;
    assert(gfx_pro_uhdr_prepare(&src,gray,sizeof gray,gain,sizeof gain,&map));
    ProUhdrFragment parts[]={{p,3},{p+3,n-4},{p+n-1,1}};
    u32 len=gfx_pro_uhdr_finish(&src.frame,&map,parts,3,out,sizeof out);
    assert(len>n);
    ProStillInput input={src.frame,{p,n},&map,NULL};
    ProStillFile files[2];
    assert(pro_still_export(&input,PRO_RAWCONV_EXPORT_ULTRAHDR,1,out,sizeof out,files)==2);
    assert(files[1].bytes.data==p && files[1].bytes.length==n && files[0].bytes.length==len);
    inspect(out,len,1,base);
    inspect(out,len,2,hdr);
    float worst=0;
    for (int i=0;i<12;i++) {
        assert(ref[i]>0.05 && fabsf(ref[i]-base[i])<0.00001f);
        float error=fabsf(hdr[i]/(base[i]*(1<<(i/3)))-1.0f);
        if(error>worst) worst=error;
    }
    printf("%-14s SDR RGB %3u %3u %3u   max RGB gain error %.2f%%\n",name,rgb[0],rgb[1],rgb[2],100*worst);
    assert(worst<0.04f);
    CFRelease(dest); CFRelease(jpg); CGImageRelease(image);
    CGDataProviderRelease(provider); CGColorSpaceRelease(space);
}

/* No media access. Simulate a high-resolution SDR raster and a registered
 * linear grid. File sizes depend on entropy and compression settings. */
static void full_frame(void) {
    enum { width=11648,height=8736,cells=(width/8)*(height/8) };
    u8 *raster=malloc(3u*width*height), *codes=malloc(cells), *jpg=malloc(cells*2u);
    u16 *light=malloc(cells*sizeof(u16));
    assert(raster && codes && jpg && light);
    u32 seed=123;
    for (u32 i=0;i<cells;i++) {
        seed=seed*1664525u+1013904223u;
        light[i]=(u16)(1000+((i%(width/8))*20)+(seed>>23));
    }
    for (u32 y=0;y<height;y++) for (u32 x=0;x<width;x++) {
        seed=seed*1664525u+1013904223u;
        int noise=(int)(seed>>27)-16;
        u8 *p=raster+3*(y*width+x);
        p[0]=32+185*x/width+noise;
        p[1]=40+170*y/height+noise;
        p[2]=50+((x^y)%140)+noise;
    }
    CGColorSpaceRef space=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef provider=CGDataProviderCreateWithData(NULL,raster,3u*width*height,NULL);
    CGImageRef image=CGImageCreate(width,height,8,24,3*width,space,kCGImageAlphaNone,
                                  provider,NULL,0,kCGRenderingIntentDefault);
    CFMutableDataRef file=CFDataCreateMutable(NULL,0);
    CGImageDestinationRef dest=CGImageDestinationCreateWithData(file,CFSTR("public.jpeg"),1,NULL);
    double quality=0.90;
    CFNumberRef q=CFNumberCreate(NULL,kCFNumberDoubleType,&quality);
    CFDictionaryRef props=CFDictionaryCreate(NULL,(const void **)&kCGImageDestinationLossyCompressionQuality,
                                             (const void **)&q,1,&kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
    CGImageDestinationAddImage(dest,image,props);
    assert(CGImageDestinationFinalize(dest));
    CFRelease(props); CFRelease(q); CFRelease(dest); CGImageRelease(image);
    CGDataProviderRelease(provider); CGColorSpaceRelease(space);
    free(raster);
    u32 n=CFDataGetLength(file);
    ProUhdrSource src={{42,7,width,height},light,cells*2,width/4,4096,8};
    ProUhdrMap map;
    ProStillInput input={src.frame,{CFDataGetBytePtr(file),n},&map,NULL};
    ProStillFile files[2];
    u32 cap=n+cells*2+4096;
    u8 *packed=malloc(cap);
    assert(packed);
    double t=clock();
    assert(gfx_pro_uhdr_prepare(&src,codes,cells,jpg,cells*2,&map));
    double m=clock();
    assert(pro_still_export(&input,PRO_RAWCONV_EXPORT_ULTRAHDR,1,packed,cap,files)==2);
    double end=clock();
    u32 primary=files[0].bytes.length;
    assert(files[1].bytes.data==input.sdr.data && files[1].bytes.length==n);
    printf("102 MP bytes SDR %u Ultra HDR %u gain JPEG %u pair %u; host CPU map %.2f ms pack %.2f ms\n",
        n,primary,map.length,n+primary,1000*(m-t)/CLOCKS_PER_SEC,1000*(end-m)/CLOCKS_PER_SEC);
    free(packed); CFRelease(file); free(light); free(codes); free(jpg);
}

int main(int argc,char **argv) {
    const char *names[]={"Identity","Reala Ace","Forte Chrome","Warm Neg+","User .cube"};
    gfx_pro_hwlut_live_set_host_shims(get_film,stock);
    gfx_pro_hwlut_live_set_host_custom_lut_shim(get_custom);
    pro_hwlut_build_identity(identity);
    for(int i=0;i<N/64;i++) grid[i]=4096u<<((i%(W/8))/16);
    for(film=0;film<5;film++) check_look(names[film],film+1);
    assert(rgb[2]>rgb[0]);
    film=0;
    custom=1; check_look("Monitor",6); assert(rgb[0]>rgb[2]);
    custom=2; check_look("Bake+Mon",7); assert(rgb[2]>rgb[0]);
    custom=3; check_look("Natural",8);
    if (argc==2 && !strcmp(argv[1],"--full-frame")) full_frame();
}
