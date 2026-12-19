// macOS: the "open file" dialog for the first-run import, and the .app's Finder icon.
#import <Cocoa/Cocoa.h>

#include <string>

#include "host.h"

namespace host {
std::string pickFile(const std::string& title) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        [panel setTitle:[NSString stringWithUTF8String:title.c_str()]];
        [panel setMessage:[NSString stringWithUTF8String:title.c_str()]];
        [panel setCanChooseFiles:YES];
        [panel setCanChooseDirectories:NO];
        [panel setAllowsMultipleSelection:NO];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [panel setAllowedFileTypes:@[ @"iso", @"ISO", @"cue", @"CUE", @"bin", @"BIN" ]];
#pragma clang diagnostic pop
        if ([panel runModal] != NSModalResponseOK) return "";
        NSURL* url = [[panel URLs] firstObject];
        if (!url) return "";
        return std::string([[url path] UTF8String]);
    }
}

// Gives the .app the game's icon in Finder (like pasting an icon in Get Info). Done once per app copy:
// Finder keeps the custom icon in an "Icon\r" file inside the bundle.
bool setAppFileIcon(const uint32_t* argb, int w, int h) {
    @autoreleasepool {
        NSString* bundle = [[NSBundle mainBundle] bundlePath];
        if (![bundle hasSuffix:@".app"]) return false;
        if ([[NSFileManager defaultManager] fileExistsAtPath:[bundle stringByAppendingPathComponent:@"Icon\r"]]) return true;
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                        pixelsWide:w
                                                                        pixelsHigh:h
                                                                     bitsPerSample:8
                                                                   samplesPerPixel:4
                                                                          hasAlpha:YES
                                                                          isPlanar:NO
                                                                    colorSpaceName:NSDeviceRGBColorSpace
                                                                      bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
                                                                       bytesPerRow:w * 4
                                                                      bitsPerPixel:32];
        if (!rep) return false;
        unsigned char* p = [rep bitmapData];
        for (int i = 0; i < w * h; i++) {
            uint32_t c = argb[i];
            p[4 * i] = (unsigned char)(c >> 16);
            p[4 * i + 1] = (unsigned char)(c >> 8);
            p[4 * i + 2] = (unsigned char)c;
            p[4 * i + 3] = (unsigned char)(c >> 24);
        }
        NSImage* img = [[NSImage alloc] initWithSize:NSMakeSize(w, h)];
        [img addRepresentation:rep];
        BOOL ok = [[NSWorkspace sharedWorkspace] setIcon:img forFile:bundle options:0];
        [img release];
        [rep release];
        return ok == YES;
    }
}
}  // namespace host
