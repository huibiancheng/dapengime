#import <Cocoa/Cocoa.h>
#import <InputMethodKit/InputMethodKit.h>

/* 必须保持强引用，否则 IMKServer 会被释放，输入法直接失效 */
static IMKServer *g_server = nil;

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        NSString *connection = [[NSBundle mainBundle]
            objectForInfoDictionaryKey:@"InputMethodConnectionName"];
        g_server = [[IMKServer alloc]
            initWithName:connection
            bundleIdentifier:[[NSBundle mainBundle] bundleIdentifier]];
        (void)g_server;
        (void)argc;
        (void)argv;
        [[NSApplication sharedApplication] run];
    }
    return 0;
}
