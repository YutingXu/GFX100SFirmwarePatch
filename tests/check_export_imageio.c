/* SPDX-License-Identifier: GPL-2.0-only
 * Optional macOS 15+ display check on an actual stock/exported pair.
 * Decode one full raster at a time, sample unscaled strips in linear sRGB. */
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t width, height;
enum { ROWS=16, STRIPS=8 };

static float *decode(const char *file, int mode) {
    CFURLRef url=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)file,strlen(file),0);
    CGImageSourceRef src=CGImageSourceCreateWithURL(url,NULL);
    assert(src);
    CFDictionaryRef aux=CGImageSourceCopyAuxiliaryDataInfoAtIndex(src,0,kCGImageAuxiliaryDataTypeISOGainMap);
    if ((aux!=NULL)!=(mode!=0))
        fprintf(stderr,"Unexpected gain-map detection for decode mode %d\n",mode);
    assert((aux!=NULL)==(mode!=0));
    if (aux) CFRelease(aux);
    const void *keys[]={kCGImageSourceDecodeRequest, kCGImageSourceShouldCacheImmediately};
    const void *values[]={mode==2 ? kCGImageSourceDecodeToHDR : kCGImageSourceDecodeToSDR, kCFBooleanTrue};
    CFDictionaryRef options=CFDictionaryCreate(NULL,keys,values,2,&kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    CGImageRef img=CGImageSourceCreateImageAtIndex(src,0,options);
    assert(img);
    if (!mode) {
        width=CGImageGetWidth(img);
        height=CGImageGetHeight(img);
        assert(width && height>=ROWS*STRIPS && width<=11648 && height<=8736);
    }
    assert(CGImageGetWidth(img)==width && CGImageGetHeight(img)==height);
    if (mode==2) {
        printf("ImageIO recognized ISO gain map. Headroom %.2fx\n",CGImageGetContentHeadroom(img));
        assert(CGImageGetContentHeadroom(img)>7.9);
    }
    float *pixels=calloc(width*ROWS*STRIPS,4*sizeof(float));
    assert(pixels);
    CGColorSpaceRef linear=CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    for (unsigned i=0;i<STRIPS;i++) {
        CGContextRef ctx=CGBitmapContextCreate(pixels+4*width*i*ROWS,width,ROWS,32,width*16,linear,
            kCGImageAlphaPremultipliedLast|kCGBitmapFloatComponents|kCGBitmapByteOrder32Little);
        assert(ctx && CGContextSetEDRTargetHeadroom(ctx,8));
        CGFloat y=(CGFloat)((height-ROWS)*(2*i+1)/(2*STRIPS));
        CGContextDrawImage(ctx,CGRectMake(0,-y,width,height),img);
        CGContextRelease(ctx);
    }
    /* Sparse lights can fall between the strips. Check the whole frame
     * separately without comparing two potentially different resamplers. */
    if (mode==2) {
        size_t w=width/8,h=height/8;
        float *full=calloc(w*h,4*sizeof(float));
        assert(full);
        CGContextRef ctx=CGBitmapContextCreate(full,w,h,32,w*16,linear,
            kCGImageAlphaPremultipliedLast|kCGBitmapFloatComponents|kCGBitmapByteOrder32Little);
        assert(ctx && CGContextSetEDRTargetHeadroom(ctx,8));
        CGContextSetInterpolationQuality(ctx,kCGInterpolationHigh);
        CGContextDrawImage(ctx,CGRectMake(0,0,w,h),img);
        float peak=0;
        for (size_t i=0;i<w*h*4;i++)
            if ((i&3)!=3) peak=fmaxf(peak,full[i]);
        printf("Full-frame HDR peak at %zu x %zu is %.4f\n",w,h,peak);
        assert(peak>1.01f);
        CGContextRelease(ctx);
        free(full);
    }
    CGColorSpaceRelease(linear);
    CGImageRelease(img);
    CFRelease(options);
    CFRelease(src);
    CFRelease(url);
    return pixels;
}

int main(int argc,char **argv) {
    assert(argc==3);
    setbuf(stdout,NULL);
    float *original=decode(argv[1],0);
    float *sdr=decode(argv[2],1);
    float max_error=0;
    double total=0;
    size_t pixels=width*ROWS*STRIPS;
    for (size_t i=0;i<pixels*4;i++) {
        float error=fabsf(original[i]-sdr[i]);
        total+=error;
        max_error=fmaxf(max_error,error);
    }
    printf("SDR comparison on %zu pixels. Maximum %.6f, mean %.8f\n",pixels,max_error,total/(pixels*3));
    /* One sRGB code near white is approximately 0.009 in linear light. */
    assert(max_error<0.011 && total/(pixels*3)<0.002);
    free(original);
    float *hdr=decode(argv[2],2);
    float peak=0, delta=0;
    for (size_t i=0;i<pixels*4;i++) {
        assert(isfinite(sdr[i]) && isfinite(hdr[i]));
        if ((i&3)==3) {
            assert(hdr[i]>.99f && sdr[i]>.99f);
            continue;
        }
        peak=fmaxf(peak,hdr[i]);
        delta=fmaxf(delta,hdr[i]-sdr[i]);
    }
    printf("Sampled HDR strip peak %.4f, maximum increase %.4f\n",peak,delta);
    free(hdr);
    free(sdr);
}
