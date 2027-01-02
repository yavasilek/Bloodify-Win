// What the window toolkit leaves out, in one small file: Now Playing and the media keys, the menu bar, dragging the window
// by its empty parts, remembering its place, choosing folders, textures for the visuals. All of it is called on the main
// thread but bl_wake, bl_visible and the textures.
#import <Cocoa/Cocoa.h>
#import <MediaPlayer/MediaPlayer.h>
#import <CoreAudio/CoreAudio.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <mach/mach.h>
#import <objc/runtime.h>
#include <stdatomic.h>
#include <malloc/malloc.h>
#include <notify.h>
#include <sys/mman.h>
#include <sys/resource.h>

uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);
float blood_ui_ui_scale(uint64_t host);

static _Atomic uint64_t g_host = 0;
static _Atomic bool g_visible = true;
static _Atomic bool g_pending = false;

// For a program without a window: called on whichever thread wakes.
static void (*_Atomic g_hook)(void) = NULL;
void bl_hook(void (*f)(void)) { atomic_store(&g_hook, f); }

// One wake at a time is enough: the window looks at everything when it comes round.
void bl_wake(void) {
    void (*f)(void) = atomic_load(&g_hook);
    if (f) f();
    uint64_t h = atomic_load(&g_host);
    if (h && !atomic_exchange(&g_pending, true)) blood_ui_post_event(h, 0x5001, 0, 0, 0);
}
void bl_awake(void) { atomic_store(&g_pending, false); }
void bl_host(uint64_t host) { atomic_store(&g_host, host); }
// For tests with a window that lies where nobody sees it: it counts as seen while it is open.
int32_t bl_testing = 0;
int32_t bl_visible(void) { return atomic_load(&g_visible) || (bl_testing == 1); }

// ---- what the menus, the media keys and the folder panel say, for the window to fetch

typedef struct { int32_t what; double value; } Said;
static Said g_said[64];
static uint32_t g_head, g_tail;
static NSMutableArray<NSString *> *g_paths;

static void say(int32_t what, double value) {
    if (g_tail - g_head < 64) g_said[g_tail++ % 64] = (Said){ what, value };
    bl_wake();
}
int32_t bl_next(double *value) {
    if (g_head == g_tail) return 0;
    Said s = g_said[g_head++ % 64];
    *value = s.value;
    return s.what;
}
uint64_t bl_path(uint8_t *out, uint64_t room) {
    if (g_paths.count == 0) return 0;
    const char *p = g_paths[0].fileSystemRepresentation;
    uint64_t n = strlen(p);
    if (n > room) n = 0;
    memcpy(out, p, n);
    [g_paths removeObjectAtIndex:0];
    return n;
}

static NSString *str(const uint8_t *s, uint64_t n) { return [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding] ?: @""; }

// ---- the menu bar. Each item's tag is the number that `bl_next` answers; see `mac.blood`.

void bl_front(void);
@interface BlMenu : NSObject
@end
@implementation BlMenu
- (void)licences:(id)from {
    (void)from;
    NSURL *u = [NSBundle.mainBundle URLForResource:@"NOTICES" withExtension:@"txt"];
    if (u) [NSWorkspace.sharedWorkspace openURL:u];
}
- (void)pick:(NSMenuItem *)i {
    // What shows in the window brings it back.
    if (i.tag >= 20) bl_front();
    say((int32_t)i.tag, 0);
}
- (void)front:(id)sender { (void)sender; bl_front(); }
- (void)seen:(NSNotification *)n {
    NSWindow *w = n.object;
    atomic_store(&g_visible, (w.occlusionState & NSWindowOcclusionStateVisible) != 0);
    bl_wake();
}
@end
static BlMenu *g_menu;
static NSWindow *g_window;

static NSMenuItem *add(NSMenu *m, NSString *title, int tag, NSString *key, NSEventModifierFlags mods) {
    NSMenuItem *i = [m addItemWithTitle:title action:@selector(pick:) keyEquivalent:key];
    i.target = g_menu;
    i.tag = tag;
    if (key.length) i.keyEquivalentModifierMask = mods;
    return i;
}

static void build_menus(void) {
    NSMenu *bar = NSApp.mainMenu;
    const NSEventModifierFlags cmd = NSEventModifierFlagCommand;
    // The program's own menu gets its first lines; the toolkit made the rest.
    NSMenu *app = [bar itemAtIndex:0].submenu;
    NSMenuItem *about = [[NSMenuItem alloc] initWithTitle:@"About Bloodify" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [app insertItem:about atIndex:0];
    NSMenuItem *from = [[NSMenuItem alloc] initWithTitle:@"Licences" action:@selector(licences:) keyEquivalent:@""];
    from.target = g_menu;
    [app insertItem:from atIndex:1];
    [app insertItem:[NSMenuItem separatorItem] atIndex:2];
    NSMenuItem *set = [[NSMenuItem alloc] initWithTitle:@"Settings…" action:@selector(pick:) keyEquivalent:@","];
    set.target = g_menu; set.tag = 20;
    [app insertItem:set atIndex:3];
    [app insertItem:[NSMenuItem separatorItem] atIndex:4];

    NSMenu *file = [[NSMenu alloc] initWithTitle:@"File"];
    add(file, @"New Playlist", 21, @"n", cmd);
    add(file, @"Add Folder of Songs…", 22, @"o", cmd);
    NSMenuItem *fi = [[NSMenuItem alloc] init]; fi.submenu = file;
    [bar insertItem:fi atIndex:1];

    NSMenu *view = [bar itemAtIndex:3].submenu;
    [view insertItem:[NSMenuItem separatorItem] atIndex:0];
    int at = 0;
    struct { __unsafe_unretained NSString *t; int tag; } vs[] = { { @"Visualizer", 30 }, { @"Lyrics", 31 }, { @"Queue", 32 }, { @"Equalizer", 33 }, { @"Commands", 34 } };
    NSString *zoom[] = { @"Larger", @"Smaller", @"Usual Size" }, *keys[] = { @"+", @"-", @"0" };
    for (int k = 0; k < 3; k++) {
        NSMenuItem *i = [[NSMenuItem alloc] initWithTitle:zoom[k] action:@selector(pick:) keyEquivalent:keys[k]];
        i.target = g_menu; i.tag = 36 + k;
        [view insertItem:i atIndex:k];
    }
    [view insertItem:[NSMenuItem separatorItem] atIndex:3];
    for (int k = 0; k < 5; k++) {
        NSMenuItem *i = [[NSMenuItem alloc] initWithTitle:vs[k].t action:@selector(pick:) keyEquivalent:k == 4 ? @"k" : @""];
        i.target = g_menu; i.tag = vs[k].tag;
        [view insertItem:i atIndex:at++];
    }

    // Without the arrow keys beside them: the menu bar would take those from a field that is written in.
    NSMenu *play = [[NSMenu alloc] initWithTitle:@"Playback"];
    add(play, @"Play or Pause", 1, @"", 0);
    add(play, @"Next Song", 2, @"", 0);
    add(play, @"Previous Song", 3, @"", 0);
    [play addItem:[NSMenuItem separatorItem]];
    add(play, @"Louder", 7, @"", 0);
    add(play, @"Quieter", 8, @"", 0);
    [play addItem:[NSMenuItem separatorItem]];
    add(play, @"Shuffle", 9, @"", 0);
    add(play, @"Repeat", 10, @"", 0);
    add(play, @"Like This Song", 11, @"", 0);
    NSMenuItem *pi = [[NSMenuItem alloc] init]; pi.submenu = play;
    [bar insertItem:pi atIndex:4];

    NSMenu *win = [bar itemAtIndex:5].submenu;
    [win insertItem:[NSMenuItem separatorItem] atIndex:0];
    NSMenuItem *w = [[NSMenuItem alloc] initWithTitle:@"Bloodify" action:@selector(front:) keyEquivalent:@""];
    w.target = g_menu;
    [win insertItem:w atIndex:0];
}

// ---- Now Playing and the media keys

static void take_media_keys(void) {
    MPRemoteCommandCenter *c = MPRemoteCommandCenter.sharedCommandCenter;
    struct { __unsafe_unretained MPRemoteCommand *k; int what; } ks[] = { { c.togglePlayPauseCommand, 1 }, { c.nextTrackCommand, 2 }, { c.previousTrackCommand, 3 }, { c.playCommand, 4 }, { c.pauseCommand, 5 } };
    for (int i = 0; i < 5; i++) {
        int what = ks[i].what;
        [ks[i].k addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *e) { (void)e; say(what, 0); return MPRemoteCommandHandlerStatusSuccess; }];
    }
    [c.changePlaybackPositionCommand addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *e) {
        say(6, ((MPChangePlaybackPositionCommandEvent *)e).positionTime);
        return MPRemoteCommandHandlerStatusSuccess;
    }];
}

void bl_media(void) { take_media_keys(); }

// ---- the other Bloodify: the app and the one inside Pi Roam. Whoever began last plays.

#define PLAYING "com.awesamarth.bloodify.playing"
static int g_token = NOTIFY_TOKEN_INVALID;
static void (*g_others)(void);

// This one plays now.
void bl_playing(void) {
    if (g_token == NOTIFY_TOKEN_INVALID && notify_register_check(PLAYING, &g_token) != NOTIFY_STATUS_OK) return;
    notify_set_state(g_token, (uint64_t)getpid());
    notify_post(PLAYING);
}
// `f` is called on the main queue when another one begins.
void bl_hear_others(void (*f)(void)) {
    static int t = NOTIFY_TOKEN_INVALID;
    g_others = f;
    if (t != NOTIFY_TOKEN_INVALID) return;
    notify_register_dispatch(PLAYING, &t, dispatch_get_main_queue(), ^(int which) {
        uint64_t who = 0;
        if (notify_get_state(which, &who) == NOTIFY_STATUS_OK && who && who != (uint64_t)getpid() && g_others) g_others();
    });
}
static void pause_for_others(void) { say(5, 0); }

static NSImage *g_art;
void bl_now(const uint8_t *name, uint64_t nn, const uint8_t *by, uint64_t bn, const uint8_t *album, uint64_t an, double length, double at, int32_t state) {
    @autoreleasepool {
        MPNowPlayingInfoCenter *c = MPNowPlayingInfoCenter.defaultCenter;
        if (state == 0) { c.nowPlayingInfo = nil; c.playbackState = MPNowPlayingPlaybackStateStopped; return; }
        NSMutableDictionary *d = [@{ MPMediaItemPropertyTitle: str(name, nn), MPMediaItemPropertyArtist: str(by, bn), MPMediaItemPropertyAlbumTitle: str(album, an),
            MPMediaItemPropertyPlaybackDuration: @(length), MPNowPlayingInfoPropertyElapsedPlaybackTime: @(at), MPNowPlayingInfoPropertyPlaybackRate: @(state == 1 ? 1.0 : 0.0) } mutableCopy];
        NSImage *art = g_art;
        if (art) d[MPMediaItemPropertyArtwork] = [[MPMediaItemArtwork alloc] initWithBoundsSize:art.size requestHandler:^NSImage *(CGSize s) { (void)s; return art; }];
        c.nowPlayingInfo = d;
        c.playbackState = state == 1 ? MPNowPlayingPlaybackStatePlaying : MPNowPlayingPlaybackStatePaused;
    }
}
void bl_art(const uint8_t *rgba, uint64_t n, uint32_t side) {
    @autoreleasepool {
        g_art = nil;
        if (n != (uint64_t)side * side * 4 || !side) return;
        NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:side pixelsHigh:side bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:side * 4 bitsPerPixel:32];
        memcpy(r.bitmapData, rgba, n);
        g_art = [[NSImage alloc] initWithSize:NSMakeSize(side, side)];
        [g_art addRepresentation:r];
    }
}

// ---- the window

// Closing puts the window away and the music plays on; the Dock, the Window menu or opening the app again brings it back.
// The toolkit would end the program, so its delegates' answers are ours for these two. ⌘Q stays the toolkit's.
static void away(bool gone);
static BOOL put_away(id self, SEL _cmd, NSWindow *w) {
    (void)self; (void)_cmd;
    if (w.styleMask & NSWindowStyleMaskFullScreen) [w toggleFullScreen:nil];
    else {
        [w orderOut:nil];
        atomic_store(&g_visible, false);
        away(true);
        if (bl_testing) bl_testing = 2;
    }
    return NO;
}
static BOOL bring_back(id self, SEL _cmd, NSApplication *a, BOOL any) { (void)self; (void)_cmd; (void)a; (void)any; bl_front(); return NO; }

// The toolkit passes the right button on to its view and leaves it there. Here it goes the way of the left one, as the
// toolkit reads it: 4 is down, 5 is up, the place in sixteenths of a point, the button from bit 16 on.
static void right_button(NSView *v, NSEvent *e, uint64_t kind) {
    uint64_t h = atomic_load(&g_host);
    NSPoint p = [v convertPoint:e.locationInWindow fromView:nil];
    double k = 16.0 / fmax(blood_ui_ui_scale(h), 0.1);
    NSEventModifierFlags f = e.modifierFlags;
    uint64_t mods = (f & NSEventModifierFlagCommand ? 1 : 0) | (f & NSEventModifierFlagShift ? 2 : 0) | (f & NSEventModifierFlagOption ? 4 : 0) | (f & NSEventModifierFlagControl ? 8 : 0);
    blood_ui_post_event(h, kind, mods | 1u << 16, lround(p.x * k), lround(p.y * k));
}
static void right_down(NSView *v, SEL _cmd, NSEvent *e) { (void)_cmd; right_button(v, e, 4); }
static void right_up(NSView *v, SEL _cmd, NSEvent *e) { (void)_cmd; right_button(v, e, 5); }

static BOOL not_by_itself(id self, SEL _cmd) { (void)self; (void)_cmd; return NO; }

// The toolkit's window is there: names it, puts it where it was, and takes the menus and keys. `ready` answers 0 when
// another Bloodify runs already; that one is brought to the front.
// Before the window opens: two pictures of its size instead of three, each 14.7 MB on a screen of 2560 x 1440. The toolkit
// asks for three before we get to see the layer, and one that was made is never given back.
static void (*g_count)(id, SEL, NSUInteger);
static void two(id s, SEL c, NSUInteger n) { (void)n; g_count(s, c, 2); }

// Letters and symbols go into the toolkit's atlases when they are first drawn, by copies on the GPU. For any such copy macOS
// lends a program 40 MB more than for drawing alone, for seconds, and while one scrolls nearly every picture has some. The
// processor puts them there itself, for less than it takes to ask the GPU.
@interface BlCopies : NSObject { @public id<MTLCommandBuffer> buffer; id<MTLBlitCommandEncoder> real; } @end
static id<MTLBlitCommandEncoder> (*g_blit)(id, SEL);
static id<MTLRenderCommandEncoder> (*g_render)(id, SEL, MTLRenderPassDescriptor *);
static void (*g_commit)(id, SEL);
static id<MTLTexture> (*g_texture)(id, SEL, MTLTextureDescriptor *) NS_RETURNS_RETAINED;
// What the window's thread asked of the GPU last: nothing is changed under a picture that is still being drawn.
static __weak id<MTLCommandBuffer> g_asked;
// So many lines of the letters' atlas are in use.
static NSUInteger g_lines;
@implementation BlCopies
- (void)copyFromBuffer:(id<MTLBuffer>)f sourceOffset:(NSUInteger)at sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)all sourceSize:(MTLSize)s
             toTexture:(id<MTLTexture>)t destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)o {
    if (t.buffer && f.contents) {
        [g_asked waitUntilCompleted];
        if (t.pixelFormat == MTLPixelFormatR8Unorm) g_lines = MAX(g_lines, o.y + s.height);
        [t replaceRegion:(MTLRegion){ o, s } mipmapLevel:level slice:slice withBytes:(const uint8_t *)f.contents + at bytesPerRow:row bytesPerImage:all];
    } else [[self forwardingTargetForSelector:_cmd] copyFromBuffer:f sourceOffset:at sourceBytesPerRow:row sourceBytesPerImage:all sourceSize:s toTexture:t destinationSlice:slice destinationLevel:level destinationOrigin:o];
}
- (void)endEncoding { [real endEncoding]; }
- (id)forwardingTargetForSelector:(SEL)c { (void)c; if (!real) real = g_blit(buffer, @selector(blitCommandEncoder)); return real; }
@end
static id copies(id<MTLCommandBuffer> b, SEL c) {
    if (!NSThread.isMainThread) return g_blit(b, c);
    BlCopies *x = [[BlCopies alloc] init];
    x->buffer = b;
    return x;
}
static void commit(id b, SEL c) { if (NSThread.isMainThread) g_asked = b; g_commit(b, c); }

// The atlases and the covers lie in plain memory, row after row. In the GPU's own order their sides are rounded up: a cover
// of 96 pixels would take 80 KB instead of 48.
static NS_RETURNS_RETAINED id<MTLTexture> texture(id<MTLDevice> d, SEL c, MTLTextureDescriptor *t) {
    NSUInteger bytes = t.pixelFormat == MTLPixelFormatR8Unorm ? 1 : t.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB || t.pixelFormat == MTLPixelFormatBGRA8Unorm ? 4 : 0;
    if (!NSThread.isMainThread || !bytes || t.textureType != MTLTextureType2D || t.mipmapLevelCount != 1 || t.sampleCount != 1) return g_texture(d, c, t);
    NSUInteger to = [d minimumLinearTextureAlignmentForPixelFormat:t.pixelFormat], row = (t.width * bytes + to - 1) / to * to;
    t = [t copy];
    t.storageMode = MTLStorageModeShared;
    return [[d newBufferWithLength:row * t.height options:MTLResourceStorageModeShared] newTextureWithDescriptor:t offset:0 bytesPerRow:row] ?: g_texture(d, c, t);
}
// The letters' atlas is cleared by a drawing without anything in it, which would come after our copies. A new one is clean,
// and later it is wiped as far as it was used.
static id render(id<MTLCommandBuffer> b, SEL c, MTLRenderPassDescriptor *p) {
    id<MTLTexture> t = p.colorAttachments[0].texture;
    if (NSThread.isMainThread && t.buffer && t.pixelFormat == MTLPixelFormatR8Unorm && p.colorAttachments[0].loadAction == MTLLoadActionClear) {
        static id<MTLTexture> none;
        if (!none) {
            MTLTextureDescriptor *n = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:t.pixelFormat width:1 height:1 mipmapped:NO];
            n.usage = MTLTextureUsageRenderTarget;
            none = g_texture(b.device, @selector(newTextureWithDescriptor:), n);
        }
        [g_asked waitUntilCompleted];
        memset(t.buffer.contents, 0, g_lines * t.bufferBytesPerRow);
        g_lines = 0;
        p = [p copy];
        p.colorAttachments[0].texture = none;
    }
    return g_render(b, c, p);
}
static void *instead(id of, SEL c, IMP f) {
    Method m = class_getInstanceMethod([of class], c);
    return (void *)class_replaceMethod([of class], c, f, method_getTypeEncoding(m)) ?: (void *)class_getMethodImplementation([of superclass], c);
}
void bl_before(void) {
    if (g_count) return;
    g_count = (void (*)(id, SEL, NSUInteger))method_setImplementation(class_getInstanceMethod(CAMetalLayer.class, @selector(setMaximumDrawableCount:)), (IMP)two);
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandBuffer> b = [[d newCommandQueue] commandBuffer];
        if (!b) return;
        g_commit = instead(b, @selector(commit), (IMP)commit);
        g_texture = instead(d, @selector(newTextureWithDescriptor:), (IMP)texture);
        g_render = instead(b, @selector(renderCommandEncoderWithDescriptor:), (IMP)render);
        g_blit = instead(b, @selector(blitCommandEncoder), (IMP)copies);
    }
}

// ---- while AppKit keeps the thread to itself
//
// As long as an edge of the window is pulled, or the window zooms, AppKit stays in a loop of its own, and ours would not
// come round until the button is up. So what starts such a loop waits until our round is over (`later`) and then runs on a
// stack of its own (`bl_follow`). At every new size, and sixty times a second in between, it steps back to our loop, which
// goes round once as always, draws, and lets AppKit go on where it was. To AppKit it looks like a call that returns.
#if __arm64__
static struct { void *ours, *its; bool there, busy; } g_aside;
static NSMutableArray<dispatch_block_t> *g_later;

// Leaves this stack, keeping its place in `*from`, and goes on where `to` was left.
__attribute__((naked, noinline)) static void cross(__unused void **from, __unused void *to) {
    __asm__("sub sp, sp, #160\n"
            "stp x19, x20, [sp]\n stp x21, x22, [sp, #16]\n stp x23, x24, [sp, #32]\n stp x25, x26, [sp, #48]\n"
            "stp x27, x28, [sp, #64]\n stp x29, x30, [sp, #80]\n"
            "stp d8, d9, [sp, #96]\n stp d10, d11, [sp, #112]\n stp d12, d13, [sp, #128]\n stp d14, d15, [sp, #144]\n"
            "mov x9, sp\n str x9, [x0]\n mov sp, x1\n"
            "ldp x19, x20, [sp]\n ldp x21, x22, [sp, #16]\n ldp x23, x24, [sp, #32]\n ldp x25, x26, [sp, #48]\n"
            "ldp x27, x28, [sp, #64]\n ldp x29, x30, [sp, #80]\n"
            "ldp d8, d9, [sp, #96]\n ldp d10, d11, [sp, #112]\n ldp d12, d13, [sp, #128]\n ldp d14, d15, [sp, #144]\n"
            "add sp, sp, #160\n ret");
}
static void aside(void) {
    for (;;) {
        @autoreleasepool {
            dispatch_block_t job = g_later.firstObject;
            [g_later removeObjectAtIndex:0];
            job();
        }
        g_aside.busy = g_aside.there = false;
        cross(&g_aside.its, g_aside.ours);
    }
}
// From within AppKit's loop: one round of ours.
static void round_now(void) {
    if (!g_aside.there) return;
    g_aside.there = false;
    cross(&g_aside.its, g_aside.ours);
}
static void later(dispatch_block_t job) { [g_later addObject:job]; bl_wake(); }
// Lets AppKit go on until it needs a round, or is done.
int32_t bl_follow(void) {
    static NSTimer *beat;
    if (!g_aside.busy) {
        if (g_later.count == 0) return 0;
        if (!g_aside.its) {
            size_t size = 8 << 20, guard = 16384;
            uint8_t *low = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (low == MAP_FAILED) { dispatch_block_t job = g_later[0]; [g_later removeObjectAtIndex:0]; job(); return 1; }
            mprotect(low, guard, PROT_NONE);
            void **top = (void **)(low + size - 160);
            top[11] = (void *)aside; // x30: where it begins
            g_aside.its = top;
        }
        g_aside.busy = true;
        beat = [NSTimer timerWithTimeInterval:1 / 60.0 repeats:YES block:^(NSTimer *t) { (void)t; round_now(); }];
        for (NSRunLoopMode m in @[NSRunLoopCommonModes, NSEventTrackingRunLoopMode]) [NSRunLoop.mainRunLoop addTimer:beat forMode:m];
    }
    g_aside.there = true;
    cross(&g_aside.ours, g_aside.its);
    if (!g_aside.busy) { [beat invalidate]; beat = nil; }
    return 1;
}
static bool ours_now(void) { return !g_aside.there; }
#else
static void round_now(void) {}
static void later(dispatch_block_t job) { job(); }
int32_t bl_follow(void) { return 0; }
static bool ours_now(void) { return false; }
#endif

// A press on what isn't ours, the window's edge or its three lights; and the pulls after it, as AppKit may keep the press
// back until it knows what becomes of it. When it comes to our view after all, the rest goes the usual way.
static bool g_pressed;
static void (*g_down)(id, SEL, NSEvent *);
static void our_press(NSView *v, SEL c, NSEvent *e) { g_pressed = false; g_down(v, c, e); }
static bool on_frame(NSEvent *e) {
    if (e.type == NSEventTypeLeftMouseDragged && g_pressed) return true;
    if (e.type == NSEventTypeLeftMouseDown || e.type == NSEventTypeLeftMouseUp) g_pressed = false;
    if (e.type != NSEventTypeLeftMouseDown || e.window != g_window || (g_window.styleMask & NSWindowStyleMaskFullScreen)) return false;
    NSPoint p = e.locationInWindow;
    NSView *all = g_window.contentView, *v = [all.superview hitTest:p];
    g_pressed = !NSPointInRect(p, NSInsetRect(all.bounds, 8, 8)) || (v && ![v isDescendantOf:all]);
    return g_pressed;
}
// The toolkit asks for the next event in the middle of our round. It gets none that AppKit would keep the thread for, and
// none while AppKit is only waiting for our round: those are AppKit's.
static NSEvent *(*g_next_event)(id, SEL, NSEventMask, NSDate *, NSRunLoopMode, BOOL);
static NSEvent *next_event(id app, SEL c, NSEventMask mask, NSDate *until, NSRunLoopMode mode, BOOL take) {
#if __arm64__
    if (ours_now() && take && [mode isEqual:NSDefaultRunLoopMode]) {
        if (g_aside.busy || g_later.count > 0) return nil;
        NSEvent *e = g_next_event(app, c, mask, until, mode, take);
        if (!e || !on_frame(e)) return e;
        later(^{ [NSApp sendEvent:e]; });
        return nil;
    }
#endif
    return g_next_event(app, c, mask, until, mode, take);
}
static void (*g_zoom)(id, SEL, id), (*g_full)(id, SEL, id);
static void zoom_later(NSWindow *w, SEL c, id from) { if (ours_now()) later(^{ g_zoom(w, c, from); }); else g_zoom(w, c, from); }
static void full_later(NSWindow *w, SEL c, id from) { if (ours_now()) later(^{ g_full(w, c, from); }); else g_full(w, c, from); }
static void line_look(void);
static void new_size(void) { line_look(); round_now(); }

// ---- pictures while an edge is pulled
//
// The window's layer makes its pictures anew for every size. Making them, and their first use on the GPU, held the thread up
// for longer than a fast screen takes from one picture to the next; and with two of them it waits until the screen gives one
// back. So as long as the pull lasts the toolkit draws on sheets of ours: as large as the screen, used in turn, of which a
// size takes the upper left part. The newest lies in a layer over the window's own until that one has drawn again.
@interface BlSheet : NSObject <CAMetalDrawable> {
@public IOSurfaceRef surface; size_t w, h; uint64_t used;
}
@property (nonatomic, strong) id<MTLTexture> texture;
@property (nonatomic, weak) CAMetalLayer *layer;
@end
static CALayer *g_sheet;
static NSMutableArray<BlSheet *> *g_sheets;
static bool g_live;
static int32_t bl_redraw;
static id (*g_picture)(id, SEL);

@implementation BlSheet
- (CFTimeInterval)presentedTime { return 0; }
- (NSUInteger)drawableID { return used; }
- (void)presentAtTime:(CFTimeInterval)t { (void)t; [self present]; }
- (void)presentAfterMinimumDuration:(CFTimeInterval)t { (void)t; [self present]; }
// For tests, which read it back: it isn't drawn on anew before they have.
- (void)addPresentedHandler:(MTLDrawablePresentedHandler)f {
    IOSurfaceIncrementUseCount(surface);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0), ^{ f(self); IOSurfaceDecrementUseCount(self->surface); });
}
// Becomes visible together with the window's new size.
- (void)present {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (!g_sheet) {
        g_sheet = [CALayer layer];
        g_sheet.opaque = YES;
        [_layer insertSublayer:g_sheet atIndex:0];
    }
    g_sheet.frame = _layer.bounds;
    g_sheet.contentsRect = CGRectMake(0, 0, (double)_texture.width / w, (double)_texture.height / h);
    g_sheet.contents = (__bridge id)surface;
    [CATransaction commit];
}
- (void)dealloc { if (surface) CFRelease(surface); }
@end

static id sheet_for(CAMetalLayer *l, size_t w, size_t h) {
    static uint64_t turn;
    if (!g_sheets) g_sheets = [NSMutableArray array];
    BlSheet *free_ = nil;
    for (int tries = 0; !free_; tries++) {
        for (BlSheet *s in g_sheets) if (s->w >= w && s->h >= h && !IOSurfaceIsInUse(s->surface) && g_sheet.contents != (__bridge id)s->surface && (!free_ || s->used < free_->used)) free_ = s;
        if (free_) break;
        // One shows, one waits for its turn, one is drawn on; the fourth is for a screen that is late.
        if (g_sheets.count < 4 || tries > 16) {
            NSSize room = [g_window convertRectToBacking:g_window.screen.frame].size;
            BlSheet *s = [[BlSheet alloc] init];
            s->w = MAX(w, (size_t)room.width); s->h = MAX(h, (size_t)room.height);
            size_t row = IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, s->w * 4);
            s->surface = IOSurfaceCreate((__bridge CFDictionaryRef)@{ (id)kIOSurfaceWidth: @(s->w), (id)kIOSurfaceHeight: @(s->h), (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfaceBytesPerRow: @(row), (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA') });
            if (!s->surface) return nil;
            CFPropertyListRef colours = l.colorspace ? CGColorSpaceCopyPropertyList(l.colorspace) : NULL;
            if (colours) { IOSurfaceSetValue(s->surface, kIOSurfaceColorSpace, colours); CFRelease(colours); }
            if (g_sheets.count >= 4) [g_sheets removeObjectAtIndex:0];
            [g_sheets addObject:s];
            free_ = s;
        } else usleep(500);
    }
    if (free_.texture.width != w || free_.texture.height != h) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:l.pixelFormat width:w height:h mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget;
        d.storageMode = MTLStorageModeShared;
        free_.texture = [l.device newTextureWithDescriptor:d iosurface:free_->surface plane:0];
        if (!free_.texture) return nil;
    }
    free_->used = ++turn;
    free_.layer = l;
    return free_;
}

// ---- pictures that nobody looks at
//
// The window keeps two or three pictures of its size, 19 MB each on a Retina screen, and shows one of them. When nothing was
// drawn for a second macOS may have the memory of the others; the next one that is drawn on is ours again, drawn anew whole.
static NSMutableArray *g_pictures; // IOSurfaces, the one that was drawn on last at the end
static NSMutableSet *g_lent;
static uint64_t g_drew;
static bool g_waits, g_away;
static bool lent(id s, bool on) {
    uint32_t was = kIOSurfacePurgeableNonVolatile;
    if (on) [g_lent addObject:s];
    else if ([g_lent containsObject:s]) [g_lent removeObject:s];
    else return true;
    IOSurfaceSetPurgeable((__bridge IOSurfaceRef)s, on ? kIOSurfacePurgeableVolatile : kIOSurfacePurgeableNonVolatile, &was);
    return was != kIOSurfacePurgeableEmpty;
}
static void lend(void) {
    uint64_t rest = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - g_drew;
    if (rest < NSEC_PER_SEC) { dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(NSEC_PER_SEC - rest)), dispatch_get_main_queue(), ^{ lend(); }); return; }
    g_waits = false;
    for (id s in g_pictures) if (g_away || (s != g_pictures.lastObject && !IOSurfaceIsInUse((__bridge IOSurfaceRef)s))) lent(s, true);
}
static void lend_soon(void) { if (!g_waits) { g_waits = true; lend(); } }
// The window went away, or comes back: then the picture it shows is lent too, or asked for again and drawn if it is gone.
static void away(bool gone) {
    if (g_away == gone) return;
    g_away = gone;
    if (gone) { lend_soon(); return; }
    if (g_pictures.count && !lent(g_pictures.lastObject, false)) bl_redraw = 1;
}
static id drew(id<CAMetalDrawable> d) {
    id s = (__bridge id)d.texture.iosurface;
    if (!s) return d;
    if (!g_pictures) { g_pictures = [NSMutableArray array]; g_lent = [NSMutableSet set]; }
    lent(s, false);
    [g_pictures removeObjectIdenticalTo:s];
    // Those of another size are the layer's no more.
    size_t w = d.texture.width, h = d.texture.height;
    for (NSUInteger i = g_pictures.count; i-- > 0;) if (IOSurfaceGetWidth((__bridge IOSurfaceRef)g_pictures[i]) != w || IOSurfaceGetHeight((__bridge IOSurfaceRef)g_pictures[i]) != h) { [g_lent removeObject:g_pictures[i]]; [g_pictures removeObjectAtIndex:i]; }
    [g_pictures addObject:s];
    g_drew = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    lend_soon();
    return d;
}
static id picture(CAMetalLayer *l, SEL c) {
    if (g_live && l.presentsWithTransaction && l.superlayer) {
        CGSize s = l.drawableSize;
        id d = sheet_for(l, (size_t)s.width, (size_t)s.height);
        if (d) return d;
    }
    // The window's own again: what lies over it goes once this one is there.
    if (g_sheet && !g_live && l == g_sheet.superlayer) {
        CALayer *old = g_sheet;
        g_sheet = nil;
        g_sheets = nil;
        dispatch_async(dispatch_get_main_queue(), ^{ [CATransaction begin]; [CATransaction setDisableActions:YES]; [old removeFromSuperlayer]; [CATransaction commit]; });
    }
    return drew(g_picture(l, c));
}
static void live(bool on) {
    if (g_live == on) return;
    g_live = on;
    // One last time, on the window's own.
    if (!on) { bl_redraw = 1; new_size(); bl_wake(); }
}
// 1 while an edge is pulled; 2 once after it: the window is to be drawn again, on its own pictures.
int32_t bl_live(void) { if (bl_redraw) { bl_redraw = 0; return 2; } return g_live; }

static void follow_appkit(void) {
    #if __arm64__
    g_later = [NSMutableArray array];
    #endif
    g_next_event = (void *)method_setImplementation(class_getInstanceMethod(NSApplication.class, @selector(nextEventMatchingMask:untilDate:inMode:dequeue:)), (IMP)next_event);
    Class w = g_window.class;
    g_zoom = (void *)class_getMethodImplementation(w, @selector(performZoom:));
    g_full = (void *)class_getMethodImplementation(w, @selector(toggleFullScreen:));
    class_replaceMethod(w, @selector(performZoom:), (IMP)zoom_later, "v@:@");
    class_replaceMethod(w, @selector(toggleFullScreen:), (IMP)full_later, "v@:@");
    g_picture = (void *)method_setImplementation(class_getInstanceMethod(CAMetalLayer.class, @selector(nextDrawable)), (IMP)picture);
    [NSNotificationCenter.defaultCenter addObserverForName:NSWindowWillStartLiveResizeNotification object:g_window queue:nil usingBlock:^(NSNotification *x) { (void)x; live(true); }];
    [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidEndLiveResizeNotification object:g_window queue:nil usingBlock:^(NSNotification *x) { (void)x; live(false); }];
    for (NSNotificationName n in @[NSWindowDidResizeNotification, NSWindowDidChangeBackingPropertiesNotification])
        [NSNotificationCenter.defaultCenter addObserverForName:n object:g_window queue:nil usingBlock:^(NSNotification *x) { (void)x; new_size(); }];
}

// The size of what we draw on, in points, for a round that comes before the toolkit tells of it.
void bl_size(double *w, double *h) {
    NSSize s = g_window.contentView.bounds.size;
    *w = s.width; *h = s.height;
}

// How many copies the clipboard had seen when the person went to get a key; -1 while nobody does.
static NSInteger g_copies = -1;

int32_t bl_setup(uint64_t host) {
    @autoreleasepool {
        atomic_store(&g_host, host);
        g_menu = [[BlMenu alloc] init];
        g_paths = [NSMutableArray array];
        for (NSWindow *w in NSApp.windows) if ((w.styleMask & NSWindowStyleMaskTitled) && ![w isKindOfClass:NSPanel.class]) g_window = w;  // it may not be on the screen yet
        if (!g_window) return 0;
        // The window moves only by the parts that say so (`bl_drag`): buttons may stand under its title bar.
        for (NSView *v in g_window.contentView.subviews) {
            class_addMethod(v.class, @selector(mouseDownCanMoveWindow), (IMP)not_by_itself, "c@:");
            if (![v.layer isKindOfClass:CAMetalLayer.class]) continue;
            g_down = (void *)class_getMethodImplementation(v.class, @selector(mouseDown:));
            class_replaceMethod(v.class, @selector(mouseDown:), (IMP)our_press, "v@:@");
            class_addMethod(v.class, @selector(rightMouseDown:), (IMP)right_down, "v@:@");
            class_addMethod(v.class, @selector(rightMouseUp:), (IMP)right_up, "v@:@");
        }
        g_window.minSize = NSMakeSize(960, 620);
        g_window.backgroundColor = [NSColor colorWithRed:10 / 255.0 green:7 / 255.0 blue:8 / 255.0 alpha:1];
        if (!bl_testing) {
            if (![g_window setFrameUsingName:@"Bloodify"]) [g_window center];
            [g_window setFrameAutosaveName:@"Bloodify"];
        }
        [NSNotificationCenter.defaultCenter addObserver:g_menu selector:@selector(seen:) name:NSWindowDidChangeOcclusionStateNotification object:g_window];
        [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidBecomeActiveNotification object:nil queue:nil usingBlock:^(NSNotification *x) { (void)x; if (g_copies >= 0) say(41, 0); }];
        class_replaceMethod([(NSObject *)g_window.delegate class], @selector(windowShouldClose:), (IMP)put_away, "c@:@");
        class_replaceMethod([(NSObject *)NSApp.delegate class], @selector(applicationShouldHandleReopen:hasVisibleWindows:), (IMP)bring_back, "c@:@c");
        // The two buttons on the side of a mouse: back and forward.
        [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskOtherMouseDown handler:^NSEvent *(NSEvent *e) {
            if (e.window != g_window || (e.buttonNumber != 3 && e.buttonNumber != 4)) return e;
            say(e.buttonNumber == 3 ? 42 : 43, 0);
            return nil;
        }];
        follow_appkit();
        build_menus();
        if (!bl_testing) { take_media_keys(); bl_hear_others(pause_for_others); }
        return 1;
    }
}

int32_t bl_alone(void) {
    @autoreleasepool {
        NSString *me = NSBundle.mainBundle.bundleIdentifier;
        if (!me) return 1;
        for (NSRunningApplication *a in [NSRunningApplication runningApplicationsWithBundleIdentifier:me]) {
            if (a.processIdentifier != getpid()) { [a activateWithOptions:0]; return 0; }
        }
        return 1;
    }
}

void bl_lights(int32_t on) {
    for (NSWindowButton b = NSWindowCloseButton; b <= NSWindowZoomButton; b++) [g_window standardWindowButton:b].hidden = !on;
}
void bl_drag(int32_t twice) {
    if (!g_window) return;
    if (twice) { [g_window performZoom:nil]; return; }
    NSEvent *e = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:g_window.mouseLocationOutsideOfEventStream modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:g_window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
    if ((NSEvent.pressedMouseButtons & 1) != 0) later(^{ [g_window performWindowDragWithEvent:e]; });
}
void bl_fullscreen(void) { [g_window toggleFullScreen:nil]; }
void bl_hide_pointer(void) { [NSCursor setHiddenUntilMouseMoves:YES]; }
void bl_front(void) {
    if (g_window.miniaturized) [g_window deminiaturize:nil];
    away(false);
    [g_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    atomic_store(&g_visible, true);
    if (bl_testing) bl_testing = 1;
    bl_wake();
}

void bl_copy(const uint8_t *s, uint64_t n) {
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:str(s, n) forType:NSPasteboardTypeString];
}
int32_t bl_still(void) { return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion; }

// ---- a key from the clipboard
//
// Since macOS 15.4 a program that reads the clipboard by itself makes macOS ask the person. The count of copies may be looked
// at without that: so nothing is read unless something was copied after they went to get a key, and then once.
// A test has a board of its own.
static NSPasteboard *board(void) { return bl_testing ? [NSPasteboard pasteboardWithName:@"bloodify-test"] : NSPasteboard.generalPasteboard; }
void bl_key_watch(void) { g_copies = board().changeCount; }
uint64_t bl_key_copied(uint8_t *out, uint64_t n) {
    NSPasteboard *b = board();
    if (g_copies < 0 || b.changeCount == g_copies) return 0;
    g_copies = b.changeCount;
    if (@available(macOS 15.4, *)) if (b.accessBehavior == NSPasteboardAccessBehaviorAlwaysDeny) return 0;
    if (![b availableTypeFromArray:@[NSPasteboardTypeString]]) return 0;
    NSString *t = [[b stringForType:NSPasteboardTypeString] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    if (!t || [t rangeOfString:@"^spak_[A-Za-z0-9_.~+/=-]{12,400}$" options:NSRegularExpressionSearch].location == NSNotFound) return 0;
    NSData *d = [t dataUsingEncoding:NSUTF8StringEncoding];
    if (d.length > n) return 0;
    memcpy(out, d.bytes, d.length);
    return d.length;
}

int32_t bl_pid(void) { return getpid(); }

// The last steps on the way to a song, and when: any thread may tell one.
static NSMutableArray *g_steps;
void bl_step(const uint8_t *s, uint64_t n) {
    @autoreleasepool {
        NSString *what = [str(s, n) stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"+ "]];
        NSRange colon = [what rangeOfString:@" ms: "];
        if (colon.length) what = [what substringFromIndex:NSMaxRange(colon)];
        @synchronized (NSCharacterSet.class) {
            if (!g_steps) g_steps = [NSMutableArray array];
            if (g_steps.count >= 40) [g_steps removeObjectAtIndex:0];
            [g_steps addObject:@[@(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9), what]];
        }
    }
}
static uint32_t device_word(AudioObjectID d, AudioObjectPropertySelector what) {
    AudioObjectPropertyAddress a = { what, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    uint32_t v = 0, size = sizeof v;
    return AudioObjectGetPropertyData(d, &a, 0, NULL, &size, &v) == noErr ? v : 0;
}
// Only what helps: no names, no account, no songs.
void bl_details(const uint8_t *why, uint64_t n) {
    NSMutableString *t = [NSMutableString stringWithFormat:@"Bloodify %@, macOS %@\n%@\n", NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"], NSProcessInfo.processInfo.operatingSystemVersionString, str(why, n)];
    AudioObjectID d = device_word(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice);
    uint32_t kind = CFSwapInt32HostToBig(device_word(d, kAudioDevicePropertyTransportType));
    AudioObjectPropertyAddress a = { kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    double rate = 0; uint32_t size = sizeof rate;
    AudioObjectGetPropertyData(d, &a, 0, NULL, &size, &rate);
    [t appendFormat:@"Sound output: %.4s, %.0f Hz\nSteps, in seconds before now:\n", d ? (const char *)&kind : "none", rate];
    double now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    @synchronized (NSCharacterSet.class) { for (NSArray *s in g_steps) [t appendFormat:@"%8.1f  %@\n", now - [s[0] doubleValue], s[1]]; }
    bl_copy((const uint8_t *)t.UTF8String, [t lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
}
void bl_reveal(const uint8_t *s, uint64_t n) { [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:str(s, n)] ]]; }
void bl_browse(const uint8_t *s, uint64_t n) {
    NSURL *u = [NSURL URLWithString:str(s, n)];
    if (u && [u.scheme isEqual:@"https"]) dispatch_async(dispatch_get_main_queue(), ^{ [NSWorkspace.sharedWorkspace openURL:u]; });
}
void bl_update_send(int32_t action, int32_t russian) { (void)action; (void)russian; }
uint64_t bl_update_read(uint8_t *out, size_t room) { (void)out; (void)room; return 0; }
void bl_taskbar_language(int32_t russian) { (void)russian; }

void bl_folder(int32_t russian) {
    (void)russian;
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseDirectories = YES; p.canChooseFiles = NO; p.allowsMultipleSelection = YES;
    p.prompt = @"Add"; p.message = @"Choose folders with songs";
    [p beginSheetModalForWindow:g_window completionHandler:^(NSModalResponse r) {
        if (r == NSModalResponseOK) for (NSURL *u in p.URLs) { [g_paths addObject:u.path]; say(40, 0); }
    }];
}
// Spotify's links open Bloodify on Windows only so far.
void bl_links(void) {}

// While something plays, macOS must not put the player to sleep.
static id<NSObject> g_busy;
void bl_busy(int32_t on) {
    if (on && !g_busy) g_busy = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep reason:@"Playing music"];
    if (!on && g_busy) { [NSProcessInfo.processInfo endActivity:g_busy]; g_busy = nil; }
}

// ---- the song's place while it plays
//
// The window's picture is drawn and sent whole, whatever moved in it, and while that goes on macOS keeps 50 to 90 MB of the
// GPU's memory for us. So the two things that move by themselves, the line and the clock, lie above it in layers of their
// own, and a timer here moves them. The window is only drawn when something else changes.

static struct { CALayer *all, *on, *knob, *time; CAGradientLayer *fade; CTFontRef font; dispatch_source_t timer; double at, total, zoom, wake; uint64_t since; int32_t what; long shown; } g_line;

static double lin(double c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
static double unlin(double c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055; }
static CGColorRef rgb(uint32_t c) { return [NSColor colorWithSRGBRed:(c >> 16) / 255.0 green:(c >> 8 & 255) / 255.0 blue:(c & 255) / 255.0 alpha:1].CGColor; }

// `text` right-aligned, as the window draws it: grey edges, mixed as light over the bar's colour.
static CGImageRef clock_picture(NSString *text, double size, size_t w, size_t h, double base) {
    static uint8_t mix[256][4];
    static bool made;
    if (!made) {
        made = true;
        const double fg[3] = { 0x8b, 0x7f, 0x81 }, bg[3] = { 0x0e, 0x0a, 0x0b };
        for (int a = 0; a < 256; a++) for (int k = 0; k < 3; k++) mix[a][k] = (uint8_t)lround(255 * unlin(lin(bg[k] / 255) + (lin(fg[k] / 255) - lin(bg[k] / 255)) * a / 255.0));
    }
    uint8_t *grey = calloc(w, h);
    CGColorSpaceRef g = CGColorSpaceCreateDeviceGray();
    CGContextRef c = CGBitmapContextCreate(grey, w, h, 8, w, g, kCGImageAlphaNone);
    CGColorSpaceRelease(g);
    CTFontRef f = CTFontCreateCopyWithAttributes(g_line.font, size, NULL, NULL);
    CGContextSetShouldSmoothFonts(c, false);
    CGContextSetAllowsFontSubpixelPositioning(c, true);
    CGContextSetShouldSubpixelPositionFonts(c, true);
    NSDictionary *how = @{ (id)kCTFontAttributeName: (__bridge id)f, (id)kCTForegroundColorAttributeName: (__bridge id)CGColorGetConstantColor(kCGColorWhite) };
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)[[NSAttributedString alloc] initWithString:text attributes:how]);
    CGContextSetTextPosition(c, (double)w - CTLineGetTypographicBounds(line, NULL, NULL, NULL), base);
    CTLineDraw(line, c);
    CFRelease(line);
    CFRelease(f);
    CGContextRelease(c);
    NSMutableData *d = [NSMutableData dataWithLength:w * h * 4];
    uint8_t *out = d.mutableBytes;
    for (size_t i = 0; i < w * h; i++) memcpy(out + 4 * i, mix[grey[i]], 4);
    free(grey);
    CGDataProviderRef p = CGDataProviderCreateWithCFData((__bridge CFDataRef)d);
    CGColorSpaceRef s = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef made_ = CGImageCreate(w, h, 8, 32, w * 4, s, kCGImageAlphaNoneSkipLast, p, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(s);
    CGDataProviderRelease(p);
    return made_;
}

static void line_look(void) {
    double passed = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - g_line.since) / 1e6;
    if (g_line.wake > 0 && passed >= g_line.wake) { g_line.wake = 0; bl_wake(); }
    if (!g_line.all || !g_line.what || !bl_visible()) return;
    @autoreleasepool {
        double at = MIN(g_line.at + passed, g_line.total), z = g_line.zoom, W = g_line.all.superlayer.bounds.size.width, k = g_line.all.superlayer.contentsScale;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        g_line.all.frame = g_line.all.superlayer.bounds;
        // On the pixels where the window puts them: it counts from above, and rounds.
        double H = g_line.all.bounds.size.height;
        double (^up)(double, double) = ^(double from_top, double high) { return H - (ceil((H - 94 * z + from_top * z) * k - 0.5) + round(high * z * k)) / k; };
        double x = g_line.total > 0 ? W * at / g_line.total : 0, r = round(7 * z * k) / k;
        g_line.on.hidden = !(g_line.what & 1);
        g_line.knob.hidden = g_line.on.hidden;
        g_line.on.frame = CGRectMake(0, up(6.5, 3), round(x * k) / k, round(3 * z * k) / k);
        g_line.fade.frame = g_line.on.bounds;
        g_line.knob.frame = CGRectMake(MIN(MAX(x - r / 2, 0), W - r), up(4.5, 7), r, r);
        g_line.knob.cornerRadius = r / 2;
        g_line.time.hidden = !(g_line.what & 2);
        size_t w = (size_t)lround(116 * z * k), h = (size_t)lround(21 * z * k);
        g_line.time.frame = CGRectMake(round((W - 432 * z) * k) / k, up(42.5, 21), w / k, h / k);
        long now = (long)(at / 1000) * 100000 + (long)(g_line.total / 1000);
        if ((g_line.what & 2) && now != g_line.shown) {
            g_line.shown = now;
            long s = (long)(at / 1000), t = (long)(g_line.total / 1000);
            NSString *(^say_)(long) = ^(long n) { return n >= 3600 ? [NSString stringWithFormat:@"%ld:%02ld:%02ld", n / 3600, n / 60 % 60, n % 60] : [NSString stringWithFormat:@"%ld:%02ld", n / 60, n % 60]; };
            CGImageRef i = clock_picture([NSString stringWithFormat:@"%@ / %@", say_(s), say_(t)], 14 * z * k, w, h, round(5 * z * k));
            g_line.time.contentsScale = k;
            g_line.time.contents = (__bridge id)i;
            CGImageRelease(i);
        }
        [CATransaction commit];
    }
}

// What the layers show: 1 the line, 2 the clock, 0 nothing. In `wake` ms the window wants to be asked again.
void bl_line(int32_t what, double at, double total, double wake, double zoom, const uint8_t *font, uint64_t n) {
    if (!g_line.all) {
        if (!what) return;
        CALayer *home = nil;
        for (NSView *v in g_window.contentView.subviews) if (!home && [v.layer isKindOfClass:CAMetalLayer.class]) home = v.layer;
        CGDataProviderRef p = CGDataProviderCreateWithFilename(str(font, n).fileSystemRepresentation);
        CGFontRef file = p ? CGFontCreateWithDataProvider(p) : NULL;
        CGDataProviderRelease(p);
        CTFontDescriptorRef like = CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)@{ (id)kCTFontFeatureSettingsAttribute: @[@{ (id)kCTFontOpenTypeFeatureTag: @"tnum", (id)kCTFontOpenTypeFeatureValue: @1 }] });
        g_line.font = file ? CTFontCreateWithGraphicsFont(file, 14, NULL, like) : CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 14, NULL);
        CFRelease(like);
        CGFontRelease(file);
        g_line.all = [CALayer layer]; g_line.on = [CALayer layer]; g_line.knob = [CALayer layer]; g_line.time = [CALayer layer]; g_line.fade = [CAGradientLayer layer];
        // Mixed as light, as the window does.
        NSMutableArray *mix = [NSMutableArray array];
        const double a[3] = { 0x5e, 0x07, 0x16 }, b[3] = { 0xff, 0x35, 0x50 };
        for (int i = 0; i <= 16; i++) {
            uint32_t c = 0;
            for (int q = 0; q < 3; q++) c = c << 8 | (uint32_t)lround(255 * unlin(lin(a[q] / 255) + (lin(b[q] / 255) - lin(a[q] / 255)) * i / 16));
            [mix addObject:(__bridge id)rgb(c)];
        }
        g_line.fade.colors = mix;
        g_line.on.name = @"line";
        g_line.fade.startPoint = CGPointMake(0, 0.5);
        g_line.fade.endPoint = CGPointMake(1, 0.5);
        g_line.knob.backgroundColor = rgb(0xff3550);
        g_line.knob.shadowOpacity = 0.6f;
        g_line.knob.shadowRadius = 5;
        g_line.knob.shadowOffset = CGSizeZero;
        [g_line.on addSublayer:g_line.fade];
        for (CALayer *x in @[g_line.on, g_line.knob, g_line.time]) [g_line.all addSublayer:x];
        g_line.all.zPosition = 1;
        g_line.all.name = @"song";
        [home addSublayer:g_line.all];
        // Upwards from the window's lower edge, whichever way the toolkit counts.
        if (g_line.all.contentsAreFlipped) g_line.all.geometryFlipped = YES;
        g_line.timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(g_line.timer, ^{ line_look(); });
        dispatch_source_set_timer(g_line.timer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0);
        dispatch_resume(g_line.timer);
    }
    if (zoom != g_line.zoom) g_line.shown = -1;
    bool runs = g_line.what || g_line.wake > 0, shall = what || wake > 0;
    g_line.what = what; g_line.at = at; g_line.total = total; g_line.wake = wake; g_line.zoom = zoom;
    g_line.since = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (runs != shall) dispatch_source_set_timer(g_line.timer, shall ? dispatch_time(DISPATCH_TIME_NOW, 0) : DISPATCH_TIME_FOREVER, shall ? 250 * NSEC_PER_MSEC : DISPATCH_TIME_FOREVER, 25 * NSEC_PER_MSEC);
    g_line.all.hidden = !what;
    if (what) line_look();
}

// How far the pointer is from the window's lower edge, in points; -1 when it is not in the window.
double bl_test_up = -1; // for tests, where no real pointer is over the window
double bl_pointer_up(void) {
    if (bl_testing) return bl_test_up;
    NSPoint p = g_window.mouseLocationOutsideOfEventStream;
    return !NSPointInRect(p, g_window.contentView.bounds) ? -1 : p.y;
}

// ---- textures the visuals are drawn on; the window shows them

// The window reads a picture as sRGB, and brightens it once more when it is not marked so. The visuals write finished sRGB
// values, so each of the n / 2 textures is made as sRGB for the window, and has a plain view to be drawn through: out holds
// the textures, then their views.
int32_t bl_textures(uint64_t w, uint64_t h, uint64_t *out, uint64_t n) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB width:w height:h mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
        t.storageMode = MTLStorageModePrivate;
        for (uint64_t i = 0; i < n / 2; i++) {
            id<MTLTexture> x = [d newTextureWithDescriptor:t];
            id<MTLTexture> plain = [x newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm];
            if (!x || !plain) return 0;
            out[i] = (uint64_t)(uintptr_t)(__bridge_retained void *)x;
            out[i + n / 2] = (uint64_t)(uintptr_t)(__bridge_retained void *)plain;
        }
        return 1;
    }
}
void bl_texture_free(uint64_t t) { if (t) { id x = (__bridge_transfer id)(void *)(uintptr_t)t; (void)x; } }

// ---- itself

// The bundle's Resources, "" outside a bundle.
uint64_t bl_resources(uint8_t *out, uint64_t room) {
    @autoreleasepool {
        if (!NSBundle.mainBundle.bundleIdentifier) return 0;
        const char *p = NSBundle.mainBundle.resourcePath.fileSystemRepresentation;
        uint64_t n = strlen(p);
        if (n > room) return 0;
        memcpy(out, p, n);
        return n;
    }
}
// Megabytes in use as Activity Monitor counts them, and the seconds of processor time so far.
double bl_memory(void) {
    task_vm_info_data_t i; mach_msg_type_number_t c = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&i, &c) == KERN_SUCCESS ? i.phys_footprint / 1048576.0 : 0;
}
double bl_cpu(void) {
    struct rusage r; getrusage(RUSAGE_SELF, &r);
    return r.ru_utime.tv_sec + r.ru_stime.tv_sec + (r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e6;
}
// Memory that was freed but kept for later goes back to macOS.
void bl_give_back(void) { malloc_zone_pressure_relief(NULL, 0); }
// Everything is saved: the threads that wait for the network need not be waited for.
void bl_leave(void) { [g_window saveFrameUsingName:@"Bloodify"]; [NSUserDefaults.standardUserDefaults synchronize]; _exit(0); }
