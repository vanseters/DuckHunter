// macOS "open file" dialog for the first-run import.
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
}  // namespace host
