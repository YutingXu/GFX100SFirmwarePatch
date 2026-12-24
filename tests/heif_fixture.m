// SPDX-License-Identifier: GPL-2.0-only
// Optional macOS software encoder fixture for tests/test_heif_mux.py.
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#define CHECK(x) do { OSStatus rc = (x); if (rc) { fprintf(stderr, "%s failed (%d)\n", #x, (int)rc); exit(1); } } while (0)

static void sample(void *ctx, void *frame, OSStatus status, VTEncodeInfoFlags flags,
                   CMSampleBufferRef buffer) {
    CHECK(status);
    assert(buffer && !(flags & kVTEncodeInfo_FrameDropped));
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(buffer);
    NSDictionary *atoms = (__bridge NSDictionary *)CMFormatDescriptionGetExtension(
        fmt, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    NSData *hvcc = atoms[@"hvcC"];
    assert([hvcc writeToFile:@"config.bin" atomically:NO]);
    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(buffer);
    NSMutableData *item = [NSMutableData dataWithLength:CMBlockBufferGetDataLength(block)];
    CHECK(CMBlockBufferCopyDataBytes(block, 0, item.length, item.mutableBytes));
    assert([item writeToFile:@"item.bin" atomically:NO]);
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        assert(argc == 2);
        const int width = 128, height = 96;
        VTCompressionSessionRef session = NULL;
        NSDictionary *spec = @{(__bridge id)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: @NO};
        CHECK(VTCompressionSessionCreate(NULL, width, height, kCMVideoCodecType_HEVC,
            (__bridge CFDictionaryRef)spec, NULL, NULL, sample, NULL, &session));
        CHECK(VTSessionSetProperty(session, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main10_AutoLevel));
        CHECK(VTSessionSetProperty(session, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse));
        CHECK(VTSessionSetProperty(session, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_2020));
        CHECK(VTSessionSetProperty(session, kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_2020));
        CHECK(VTSessionSetProperty(session, kVTCompressionPropertyKey_TransferFunction, atoi(argv[1]) == 18 ?
            kCVImageBufferTransferFunction_ITU_R_2100_HLG : kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ));
        CVPixelBufferRef image;
        CHECK(CVPixelBufferCreate(NULL, width, height, kCVPixelFormatType_420YpCbCr10BiPlanarFullRange, NULL, &image));
        CVBufferSetAttachment(image, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(image, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(image, kCVImageBufferTransferFunctionKey, atoi(argv[1]) == 18 ?
            kCVImageBufferTransferFunction_ITU_R_2100_HLG : kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ,
            kCVAttachmentMode_ShouldPropagate);
        CHECK(CVPixelBufferLockBaseAddress(image, 0));
        for (int plane = 0; plane < 2; plane++) {
            uint8_t *start = CVPixelBufferGetBaseAddressOfPlane(image, plane);
            for (int y = 0; y < (height >> plane); y++) {
                uint16_t *row = (void *)(start + y * CVPixelBufferGetBytesPerRowOfPlane(image, plane));
                for (int x = 0; x < width; x++) row[x] = (plane ? 512 : x * 8) << 6;
            }
        }
        CHECK(CVPixelBufferUnlockBaseAddress(image, 0));
        CHECK(VTCompressionSessionEncodeFrame(session, image, kCMTimeZero, CMTimeMake(1, 30), NULL, NULL, NULL));
        CHECK(VTCompressionSessionCompleteFrames(session, kCMTimeInvalid));
        VTCompressionSessionInvalidate(session);
        CFRelease(session);
        CFRelease(image);
    }
}
