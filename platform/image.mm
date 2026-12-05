// Images: decoding with ImageIO, and the browser's decoded copies to
// draw with.

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>

#include <map>

#include "platform/internal.h"
#include "platform/platform.h"

namespace platform {

namespace {

std::map<paint::ImageId, CGImageRef>& images() {
    static std::map<paint::ImageId, CGImageRef> map;
    return map;
}

// 8-bit RGBA, alpha premultiplied, in sRGB.
CGContextRef bitmap(int width, int height, void* pixels) {
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(pixels, width, height, 8, static_cast<size_t>(width) * 4, space,
                                                 static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big));
    CGColorSpaceRelease(space);
    return context;
}

}  // namespace

static std::optional<DecodedImage> pixels_of(CGImageRef image) {
    DecodedImage out;
    out.width = static_cast<int>(CGImageGetWidth(image));
    out.height = static_cast<int>(CGImageGetHeight(image));
    out.pixels.assign(static_cast<size_t>(out.width) * out.height * 4, '\0');
    CGContextRef context = bitmap(out.width, out.height, out.pixels.data());
    if (!context) return std::nullopt;
    CGContextDrawImage(context, CGRectMake(0, 0, out.width, out.height), image);
    CGContextRelease(context);
    return out;
}

std::optional<DecodedFrames> decode_image(std::string_view bytes) {
    CFDataRef data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(bytes.data()), static_cast<CFIndex>(bytes.size()));
    CGImageSourceRef source = CGImageSourceCreateWithData(data, nullptr);
    CFRelease(data);
    if (!source) return std::nullopt;
    DecodedFrames out;
    size_t count = CGImageSourceGetCount(source);
    bool gif = [(__bridge NSString*)CGImageSourceGetType(source) isEqualToString:@"com.compuserve.gif"];
    if (gif && count > 1) {
        // ImageIO composites each frame over the ones before, as their
        // disposal says.
        NSDictionary* props = CFBridgingRelease(CGImageSourceCopyProperties(source, nullptr));
        NSNumber* loops = props[(id)kCGImagePropertyGIFDictionary][(id)kCGImagePropertyGIFLoopCount];
        // ImageIO gives the plays: 1 with no loop extension, N+1 for a
        // loop count of N, 0 (forever) for 0.
        out.plays = loops ? loops.intValue : 1;
        for (size_t i = 0; i < count; i++) {
            CGImageRef image = CGImageSourceCreateImageAtIndex(source, i, nullptr);
            if (!image) break;
            auto pixels = pixels_of(image);
            CGImageRelease(image);
            if (!pixels) break;
            NSDictionary* frame = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, i, nullptr));
            // ImageIO's clamped delay: 10ms or less is 100ms.
            NSNumber* delay = frame[(id)kCGImagePropertyGIFDictionary][(id)kCGImagePropertyGIFDelayTime];
            out.frames.push_back({std::move(*pixels), delay.doubleValue * 1000});
        }
    } else if (count > 0) {
        // Its orientation applied, as Chrome applies EXIF orientation by
        // default (image-orientation: from-image).
        NSDictionary* options = @{
            (id)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
            (id)kCGImageSourceCreateThumbnailWithTransform : @YES,
            (id)kCGImageSourceThumbnailMaxPixelSize : @(1 << 30),
        };
        CGImageRef image = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
        if (image) {
            if (auto pixels = pixels_of(image)) out.frames.push_back({std::move(*pixels), 0});
            CGImageRelease(image);
        }
    }
    CFRelease(source);
    if (out.frames.empty()) return std::nullopt;
    return out;
}

paint::ImageId add_image(const DecodedImage& image) {
    static paint::ImageId next = 1;
    std::string pixels = image.pixels;
    CGContextRef context = bitmap(image.width, image.height, pixels.data());
    CGImageRef ref = context ? CGBitmapContextCreateImage(context) : nullptr;
    if (context) CGContextRelease(context);
    images()[next] = ref;
    return next++;
}

void remove_image(paint::ImageId image) {
    auto it = images().find(image);
    if (it == images().end()) return;
    if (it->second) CGImageRelease(it->second);
    images().erase(it);
}

CGImageRef image_ref(paint::ImageId image) {
    auto it = images().find(image);
    return it == images().end() ? nullptr : it->second;
}

}  // namespace platform
