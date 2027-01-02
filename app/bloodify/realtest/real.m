// A window nobody sees, and events as macOS makes them.
#import <Cocoa/Cocoa.h>
#include <stdatomic.h>
#include <sys/stat.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

extern int32_t bl_testing;
extern double bl_test_up;
static NSWindow *g_w;
static NSInteger g_number;

// No Dock icon, no way to the front, whatever the program asks for.
static BOOL no_policy(id s, SEL c, NSInteger p) { (void)s; (void)c; (void)p; return YES; }
static void no_front(id s, SEL c, BOOL b) { (void)s; (void)c; (void)b; }
static void quietly(NSWindow *w, SEL c, id from) { (void)c; (void)from; [w orderFrontRegardless]; }
static NSWindow *the_window(id s, SEL c) { (void)s; (void)c; return g_w; }
// With REAL_PLAIN the window is as on a screen with one pixel to a point, however large, whichever is there.
static CGFloat one(id s, SEL c) { (void)s; (void)c; return 1; }
static NSRect as_asked(id s, SEL c, NSRect r, NSScreen *x) { (void)s; (void)c; (void)x; return r; }
__attribute__((constructor)) static void keep_down(void) {
    if (getenv("REAL_PLAIN")) {
        method_setImplementation(class_getInstanceMethod(NSWindow.class, @selector(backingScaleFactor)), (IMP)one);
        method_setImplementation(class_getInstanceMethod(NSWindow.class, @selector(constrainFrameRect:toScreen:)), (IMP)as_asked);
    }
    method_setImplementation(class_getInstanceMethod(NSApplication.class, @selector(setActivationPolicy:)), (IMP)no_policy);
    method_setImplementation(class_getInstanceMethod(NSApplication.class, @selector(activateIgnoringOtherApps:)), (IMP)no_front);
    method_setImplementation(class_getInstanceMethod(NSWindow.class, @selector(makeKeyAndOrderFront:)), (IMP)quietly);
    // A key event finds its window by asking which one is in front.
    method_setImplementation(class_getInstanceMethod(NSApplication.class, @selector(keyWindow)), (IMP)the_window);
    method_setImplementation(class_getInstanceMethod(NSEvent.class, @selector(window)), (IMP)the_window);
    bl_testing = 1;
}

// Lets the window lie under the desktop picture, clear as glass, deaf to the person's own mouse.
int32_t brt_ready(void) {
    if (g_w) return 1;
    bl_test_up = -1;
    for (NSWindow *w in NSApp.windows) if ((w.styleMask & NSWindowStyleMaskTitled) && ![w isKindOfClass:NSPanel.class]) g_w = w;
    if (!g_w) return 0;
    g_w.alphaValue = 0; g_w.ignoresMouseEvents = YES; g_w.level = CGWindowLevelForKey(kCGDesktopWindowLevelKey) - 1;
    // Really put together with the rest of the screen, behind every other window and hardly to be seen.
    if (getenv("TUG_SEE")) g_w.alphaValue = 1; // to be read back whole; the desktop picture covers it
    if (getenv("REAL_SEEN")) { g_w.alphaValue = 0.02; g_w.level = NSNormalWindowLevel; [g_w orderBack:nil]; } else [g_w orderFrontRegardless];
    g_number = g_w.windowNumber;
    // As if it were the one in front: keys go to that one only.
    [g_w.delegate windowDidBecomeKey:[NSNotification notificationWithName:NSWindowDidBecomeKeyNotification object:g_w]];
    return 1;
}
// Lets the program come round every `ms` without anything to draw.
extern void bl_wake(void);
void brt_beat(int32_t ms) {
    static dispatch_source_t t;
    if (t) return;
    t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(0, 0));
    dispatch_source_set_timer(t, DISPATCH_TIME_NOW, (uint64_t)ms * NSEC_PER_MSEC, 0);
    dispatch_source_set_event_handler(t, ^{ bl_wake(); });
    dispatch_resume(t);
}
// ---- what is really shown: every picture that is presented, and every change of the layers above it
//
// Of each picture the row in the middle of the line is read, and where its red (or the knob) ends.
#import <Metal/Metal.h>
typedef struct { double ms; int32_t what; double end; } Seen; // what: 0 a picture, 1 the layer moved, 2 it went, 3 it came
static Seen g_seen[20000];
static _Atomic int32_t g_n;
static double g_t0;
static double now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
static void note(int32_t what, double end) { int32_t i = atomic_fetch_add(&g_n, 1); if (i < 20000) g_seen[i] = (Seen){ now_ms() - g_t0, what, end }; }
static id (*g_next)(id, SEL);
static double line_end(id<MTLTexture> t) {
    NSUInteger w = t.width, y = t.height - (NSUInteger)(86 * g_w.backingScaleFactor) - 1;
    uint8_t *row = malloc(w * 4);
    [t getBytes:row bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, y, w, 1) mipmapLevel:0];
    double end = -1;
    for (NSUInteger x = 0; x < w; x++) if (row[4 * x + 2] > 70) end = (double)x;
    free(row);
    return end / g_w.backingScaleFactor;
}
static id next_seen(CAMetalLayer *l, SEL c) {
    id<CAMetalDrawable> d = g_next(l, c);
    if (l.framebufferOnly) l.framebufferOnly = NO;
    else [d addPresentedHandler:^(id<MTLDrawable> x) { note(0, line_end(((id<CAMetalDrawable>)x).texture)); }];
    return d;
}
static void (*g_frame)(id, SEL, CGRect), (*g_hide)(id, SEL, BOOL);
static void seen_frame(CALayer *l, SEL c, CGRect r) { g_frame(l, c, r); if ([l.name isEqual:@"line"] && !l.hidden && !l.superlayer.hidden) note(1, r.size.width); }
static void seen_hide(CALayer *l, SEL c, BOOL h) { BOOL was = l.hidden; g_hide(l, c, h); if (was != h && ([l.name isEqual:@"line"] || [l.name isEqual:@"song"])) note(h ? 2 : 3, 0); }
extern double bl_cpu(void), bl_memory(void);
double brt_cpu(void) { return bl_cpu(); }
double brt_memory(void) { return bl_memory(); }
// Millions of instructions since the start: the same whatever else the Mac does, unlike time.
#include <libproc.h>
double brt_work(void) {
    struct rusage_info_v4 u = {0};
    proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&u);
    return (double)u.ri_instructions / 1e6;
}
void brt_watch(void) {
    if (g_next) return;
    g_t0 = now_ms();
    g_next = (id (*)(id, SEL))method_setImplementation(class_getInstanceMethod(CAMetalLayer.class, @selector(nextDrawable)), (IMP)next_seen);
    g_frame = (void (*)(id, SEL, CGRect))method_setImplementation(class_getInstanceMethod(CALayer.class, @selector(setFrame:)), (IMP)seen_frame);
    g_hide = (void (*)(id, SEL, BOOL))method_setImplementation(class_getInstanceMethod(CALayer.class, @selector(setHidden:)), (IMP)seen_hide);
}
// Entry `i`, or 0 when there is none yet.
int32_t brt_seen(int32_t i, double *out) {
    if (i >= g_n) return 0;
    out[0] = g_seen[i].ms; out[1] = g_seen[i].what; out[2] = g_seen[i].end;
    return 1;
}
double brt_ms(void) { return now_ms() - g_t0; }

// ---- the window's size, and the pictures for it
//
// In the order in which it happens on the window's thread: 0 its size changed, 1 a picture of this size was handed over,
// 3 AppKit goes on.
// From other threads: 2 what a picture shows, that is the distance of the loudness from the right edge and the bar's
// colour in the corner.
typedef struct { double ms; int32_t what; double w, h, gap; } Sized;
static Sized g_sized[20000];
static _Atomic int32_t g_sizes;
static void size_note(int32_t what, double w, double h, double gap) { int32_t i = atomic_fetch_add(&g_sizes, 1); if (i < 20000) g_sized[i] = (Sized){ now_ms(), what, w, h, gap }; }
static void (*g_size)(id, SEL, NSSize);
static void sized(NSView *v, SEL c, NSSize s) { if (!NSEqualSizes(v.frame.size, s)) size_note(0, s.width, s.height, 0); g_size(v, c, s); }
static double right_gap(id<MTLTexture> t, double k) {
    NSUInteger w = t.width, y = t.height - (NSUInteger)(43 * k);
    uint8_t *row = malloc(w * 4);
    [t getBytes:row bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, y, w, 1) mipmapLevel:0];
    double gap = -1;
    for (NSUInteger x = w; x > w / 2; x--) if (row[4 * x - 2] > 90) { gap = (double)(w - x); break; }
    free(row);
    return gap / k;
}
static id next_sized(CAMetalLayer *l, SEL c) {
    id<CAMetalDrawable> d = g_next(l, c);
    double k = l.contentsScale;
    if (l.framebufferOnly) l.framebufferOnly = NO;
    else {
        size_note(1, d.texture.width / k, d.texture.height / k, 0);
        // Reading a picture back holds up this thread: for the times, a run without it.
        if (!getenv("REAL_TIMES")) [d addPresentedHandler:^(id<MTLDrawable> x) { id<MTLTexture> t = ((id<CAMetalDrawable>)x).texture; size_note(2, t.width / k, t.height / k, right_gap(t, k)); }];
    }
    return d;
}
void brt_watch_size(void) {
    if (g_next) return;
    g_next = (id (*)(id, SEL))method_setImplementation(class_getInstanceMethod(CAMetalLayer.class, @selector(nextDrawable)), (IMP)next_sized);
    [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidResizeNotification object:g_w queue:nil usingBlock:^(NSNotification *x) { (void)x; size_note(3, 0, 0, 0); }];
    for (NSView *v in g_w.contentView.subviews) if ([v.layer isKindOfClass:CAMetalLayer.class] && !g_size)
        g_size = (void (*)(id, SEL, NSSize))method_setImplementation(class_getInstanceMethod(v.class, @selector(setFrameSize:)), (IMP)sized);
}
// Forgets what was seen before; then tells of the sizes since: how many, how many got their picture before the next one,
// and of the pictures the smallest and the largest distance of the loudness from the right edge.
void brt_size_from(void) { g_sizes = 0; }
void brt_sizes(double *out) {
    int32_t n = MIN(g_sizes, 20000), all = 0, good = 0;
    double low = getenv("REAL_TIMES") ? 0 : 1e9, high = getenv("REAL_TIMES") ? 0 : -1e9, wait = 0, took[2000];
    int32_t steps = 0;
    for (int32_t i = 0; i < n; i++) {
        if (g_sized[i].what == 2 && g_sized[i].w >= 960) { low = MIN(low, g_sized[i].gap); high = MAX(high, g_sized[i].gap); }
        if (g_sized[i].what != 0) continue;
        all++;
        for (int32_t j = i + 1; j < n && steps < 2000; j++) if (g_sized[j].what == 3) { took[steps++] = g_sized[j].ms - g_sized[i].ms; break; }
        for (int32_t j = i + 1; j < n && g_sized[j].what != 0; j++) if (g_sized[j].what == 1 && fabs(g_sized[j].w - g_sized[i].w) < 1 && fabs(g_sized[j].h - g_sized[i].h) < 1) { good++; wait = MAX(wait, g_sized[j].ms - g_sized[i].ms); break; }
    }
    if (getenv("T_LOG")) for (int32_t i = 0; i < n; i++) fprintf(stderr, "%.1f:%d %.0fx%.0f %.0f\n", g_sized[i].ms - g_sized[0].ms, g_sized[i].what, g_sized[i].w, g_sized[i].h, g_sized[i].gap);
    qsort_b(took, (size_t)steps, sizeof *took, ^(const void *a, const void *b) { double d = *(const double *)a - *(const double *)b; return d < 0 ? -1 : d > 0; });
    out[7] = steps ? took[steps / 2] : 0; out[8] = steps ? took[steps - 1] : 0; out[9] = 0;
    for (int32_t i = 0; i < steps; i++) out[9] += took[i] > 8;
    out[0] = all; out[1] = good; out[2] = low; out[3] = high; out[4] = wait; out[5] = g_w.contentView.bounds.size.width; out[6] = g_w.contentView.bounds.size.height;
}
// Presses the lower right corner and pulls it by `dx`, `dy` in 30 steps, one every 16 ms, and lets go. The pointer of this
// Mac stays where it is: AppKit is told of another place while this lasts.
static NSPoint g_pull;
static bool g_pulling;
static NSPoint (*g_mouse)(id, SEL);
static NSUInteger (*g_buttons)(id, SEL);
static NSPoint pull_place(id s, SEL c) { return g_pulling ? g_pull : g_mouse(s, c); }
static NSUInteger pull_buttons(id s, SEL c) { return g_pulling ? 1 : g_buttons(s, c); }
int32_t brt_pulling(void) { return g_pulling; }
void brt_pull(double fx, double fy, double dx, double dy) {
    static dispatch_source_t t;
    if (!g_mouse) {
        g_mouse = (NSPoint (*)(id, SEL))method_setImplementation(class_getClassMethod(NSEvent.class, @selector(mouseLocation)), (IMP)pull_place);
        g_buttons = (NSUInteger (*)(id, SEL))method_setImplementation(class_getClassMethod(NSEvent.class, @selector(pressedMouseButtons)), (IMP)pull_buttons);
    }
    NSRect f = g_w.frame;
    NSPoint from = NSMakePoint(f.origin.x + fx * f.size.width, f.origin.y + (1 - fy) * f.size.height);
    __block int step = 0;
    g_pull = from;
    g_pulling = true;
    void (^tell)(NSEventType) = ^(NSEventType what) {
        CGEventRef e = CGEventCreateMouseEvent(NULL, what == NSEventTypeLeftMouseDown ? kCGEventLeftMouseDown : what == NSEventTypeLeftMouseUp ? kCGEventLeftMouseUp : kCGEventLeftMouseDragged, CGPointMake(g_pull.x, NSScreen.screens[0].frame.size.height - g_pull.y), kCGMouseButtonLeft);
        (void)e;
        NSPoint p = NSMakePoint(g_pull.x - g_w.frame.origin.x, g_pull.y - g_w.frame.origin.y);
        [NSApp postEvent:[NSEvent mouseEventWithType:what location:p modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:g_number context:nil eventNumber:0 clickCount:1 pressure:what == NSEventTypeLeftMouseUp ? 0 : 1] atStart:NO];
        CFRelease(e);
    };
    tell(NSEventTypeLeftMouseDown);
    t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(t, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), 16 * NSEC_PER_MSEC, 0);
    dispatch_source_set_event_handler(t, ^{
        step++;
        if (step > 45) { dispatch_source_cancel(t); return; }
        if (step == 45) { tell(NSEventTypeLeftMouseUp); g_pulling = false; }
        if (step > 30) return;
        g_pull = NSMakePoint(from.x + dx * step / 30, from.y - dy * step / 30);
        tell(NSEventTypeLeftMouseDragged);
    });
    dispatch_resume(t);
}
// ---- how long a pull at the edge takes, step by step
//
// A thread moves the pretended pointer to and fro 180 times a second, as a fast screen's mouse does, and never waits for
// the window. Of every size: how long until AppKit goes on, and how much of that went by waiting for a picture to draw on
// (`next`) and for the GPU to take the commands (`sched`).
typedef struct { double at, whole, next, sched; } Step;
static Step g_steps[8000], g_step;
static int g_stepn, g_told;
static bool g_timing;
static double g_most;
static void (*g_sched)(id, SEL);
static struct { double at; char what; double took; } g_log[60000];
static int g_logs;
static void logs(char what, double at) { if (getenv("TUG_LOG") && g_timing && g_logs < 60000) { g_log[g_logs].at = at; g_log[g_logs].what = what; g_log[g_logs++].took = now_ms() - at; } }
static void sched_timed(id b, SEL c) { double t = now_ms(); g_sched(b, c); g_step.sched += now_ms() - t; logs('g', t); }
static id next_timed(CAMetalLayer *l, SEL c) { double t = now_ms(); id d = g_next(l, c); g_step.next += now_ms() - t; logs(l.presentsWithTransaction ? 'N' : 'n', t); return d; }
static void sized_timed(NSView *v, SEL c, NSSize s) { if (g_timing && g_step.at == 0 && v == g_w.contentView && !NSEqualSizes(v.frame.size, s)) g_step = (Step){ .at = now_ms() }; g_size(v, c, s); }
// The window as the screen's own program puts it together, layers and all.
#include <dlfcn.h>
static CGImageRef seen_window(void) {
    CGImageRef (*take)(CGRect, uint32_t, uint32_t, uint32_t) = dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    return take ? take(CGRectNull, 1u << 3, (uint32_t)g_number, 1u << 0) : NULL;
}
static void keep_seen(CGImageRef i, NSString *name) {
    if (i) [[[[NSBitmapImageRep alloc] initWithCGImage:i] representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithFormat:@"/tmp/bloodify-tests/tug-%@.png", name] atomically:YES];
}
void brt_tug(double seconds, double dx, double dy) {
    if (!g_next) {
        g_next = (id (*)(id, SEL))method_setImplementation(class_getInstanceMethod(CAMetalLayer.class, @selector(nextDrawable)), (IMP)next_timed);
        id<MTLCommandBuffer> b = [[MTLCreateSystemDefaultDevice() newCommandQueue] commandBuffer];
        Class k = [b class];
        while (class_getInstanceMethod(class_getSuperclass(k), @selector(waitUntilScheduled))) k = class_getSuperclass(k);
        Method m = class_getInstanceMethod([b class], @selector(waitUntilScheduled));
        g_sched = (void (*)(id, SEL))method_setImplementation(m, (IMP)sched_timed);
        [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidResizeNotification object:g_w queue:nil usingBlock:^(NSNotification *x) { (void)x;
            if (!g_timing || g_step.at == 0) return;
            g_step.whole = now_ms() - g_step.at;
            logs('S', g_step.at);
            if (g_stepn < 8000) g_steps[g_stepn++] = g_step;
            g_step.at = 0;
            g_most = MAX(g_most, brt_memory());
        }];
        {
            Class c = g_w.contentView.class;
            g_size = (void (*)(id, SEL, NSSize))class_getMethodImplementation(c, @selector(setFrameSize:));
            class_replaceMethod(c, @selector(setFrameSize:), (IMP)sized_timed, method_getTypeEncoding(class_getInstanceMethod(c, @selector(setFrameSize:))));
        }
    }
    if (!g_mouse) {
        g_mouse = (NSPoint (*)(id, SEL))method_setImplementation(class_getClassMethod(NSEvent.class, @selector(mouseLocation)), (IMP)pull_place);
        g_buttons = (NSUInteger (*)(id, SEL))method_setImplementation(class_getClassMethod(NSEvent.class, @selector(pressedMouseButtons)), (IMP)pull_buttons);
    }
    NSRect f = g_w.frame;
    NSPoint from = NSMakePoint(NSMaxX(f) - 0.5, f.origin.y + 0.5);
    g_stepn = 0; g_told = 0; g_step.at = 0; g_most = brt_memory(); g_pull = from; g_pulling = g_timing = true;
    void (^tell)(NSEventType) = ^(NSEventType what) {
        NSRect n = g_w.frame;
        [NSApp postEvent:[NSEvent mouseEventWithType:what location:NSMakePoint(g_pull.x - n.origin.x, g_pull.y - n.origin.y) modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:g_number context:nil eventNumber:0 clickCount:1 pressure:what == NSEventTypeLeftMouseUp ? 0 : 1] atStart:NO];
    };
    tell(NSEventTypeLeftMouseDown);
    [NSThread detachNewThreadWithBlock:^{
        usleep(150000);
        double began = now_ms();
        for (int i = 1; now_ms() - began < seconds * 1000; i++) {
            double t = (now_ms() - began) / 1000, p = fabs(remainder(t * 0.8, 2)); // evenly, without a rest at the turns
            g_pull = NSMakePoint(from.x + round(dx * p), from.y - round(dy * p));
            @autoreleasepool { tell(NSEventTypeLeftMouseDragged); }
            g_told++;
            double left = began + i * 1000 / 180.0 - now_ms();
            if (left > 0) usleep((useconds_t)(left * 1000));
        }
        g_timing = false;
        if (getenv("TUG_SEE")) @autoreleasepool {
            mkdir("/tmp/bloodify-tests", 0755);
            // Moving on, and the last size before and after the button is let go.
            for (int i = 0; i < 40; i++) {
                g_pull = NSMakePoint(from.x + round(dx * i / 40), from.y - round(dy * i / 40));
                tell(NSEventTypeLeftMouseDragged);
                usleep(5500);
                if (i % 13 == 12) { CGImageRef a = seen_window(); keep_seen(a, [NSString stringWithFormat:@"moving-%d", i / 13]); }
            }
            usleep(300000);
            CGImageRef a = seen_window();
            tell(NSEventTypeLeftMouseUp);
            g_pulling = false;
            usleep(30000);
            CGImageRef b = seen_window();
            usleep(500000);
            CGImageRef c = seen_window();
            keep_seen(a, @"held"); keep_seen(b, @"just-let-go"); keep_seen(c, @"after");
            return;
        }
        @autoreleasepool { tell(NSEventTypeLeftMouseUp); }
        g_pulling = false;
    }];
}
// Tells it all in one line; `out` is how many steps there were, then the whole step's half, 95 of 100, and the longest.
void brt_tugged(double *out) {
    g_timing = false;
    int n = g_stepn, over5 = 0, over16 = 0, gap16 = 0;
    double *v = calloc((size_t)n * 5 + 5, sizeof *v);
    int (^up)(const void *, const void *) = ^(const void *a, const void *b) { double d = *(const double *)a - *(const double *)b; return d < 0 ? -1 : d > 0; };
    for (int i = 0; i < n; i++) {
        Step s = g_steps[i];
        v[i] = s.whole; v[n + i] = s.next; v[2 * n + i] = s.sched; v[3 * n + i] = s.whole - s.next - s.sched;
        v[4 * n + i] = i ? s.at + s.whole - g_steps[i - 1].at - g_steps[i - 1].whole : 0;
        over5 += s.whole > 5.5; over16 += s.whole > 16; gap16 += v[4 * n + i] > 16.7;
    }
    const char *names[] = { "step", "next picture", "GPU takes it", "the rest", "from one to the next" };
    for (NSView *q in g_w.contentView.subviews) if ([q.layer isKindOfClass:CAMetalLayer.class]) fprintf(stderr, "      %lu pictures, drawn on %.0fx%.0f\n", (unsigned long)((CAMetalLayer *)q.layer).maximumDrawableCount, ((CAMetalLayer *)q.layer).drawableSize.width, ((CAMetalLayer *)q.layer).drawableSize.height);
    fprintf(stderr, "      %d moves, %d sizes; over 5.5 ms %d, over 16 ms %d, more than 16.7 ms apart %d; %.0f Hz at %.0fx, now %.0f MB, at most %.0f\n     ", g_told, n, over5, over16, gap16, (double)g_w.screen.maximumFramesPerSecond, g_w.backingScaleFactor, brt_memory(), g_most);
    for (int k = 0; k < 5 && n; k++) {
        qsort_b(v + k * n, (size_t)n, sizeof *v, up);
        fprintf(stderr, " %s %.1f/%.1f/%.1f", names[k], v[k * n + n / 2], v[k * n + n * 95 / 100], v[k * n + n - 1]);
    }
    fprintf(stderr, "\n");
    for (int i = g_logs / 2; i < MIN(g_logs, g_logs / 2 + 90); i++) fprintf(stderr, "%c %.2f +%.2f\n", g_log[i].what, g_log[i].at - g_log[g_logs / 2].at, g_log[i].took);
    out[0] = n; if (n) { out[1] = v[n / 2]; out[2] = v[n * 95 / 100]; out[3] = v[n - 1]; }
    free(v);
}
// On the main screen (0) or on the one beside it (1), at this size.
void brt_place(int32_t which, double w, double h) {
    NSScreen *x = NSScreen.screens[MIN((NSUInteger)which, NSScreen.screens.count - 1)];
    [g_w setFrame:NSMakeRect(x.visibleFrame.origin.x + 40, NSMaxY(x.visibleFrame) - h - 20, w, h) display:YES];
}
// To the next screen, when there is one, and answers how many pixels it has to a point; 0 without one.
double brt_other_screen(void) {
    for (NSScreen *x in NSScreen.screens) if (x != g_w.screen) {
        [g_w setFrame:NSMakeRect(x.visibleFrame.origin.x + 20, x.visibleFrame.origin.y + 20, 1200, 700) display:YES];
        return x.backingScaleFactor;
    }
    return 0;
}
void brt_red_place(double *x, double *y) {
    NSButton *b = [g_w standardWindowButton:NSWindowCloseButton];
    NSRect r = [b convertRect:b.bounds toView:nil];
    *x = NSMidX(r); *y = g_w.contentView.bounds.size.height - NSMidY(r);
}
void brt_zoom(void) { [g_w performZoom:nil]; }

// ---- two squares of the window, in every picture: the colours in the middle of their four quarters
typedef struct { double ms; uint32_t c[8]; } Tiles;
static Tiles g_tiles[20000];
static _Atomic int32_t g_tiled;
static double g_square[6]; // x, y and side of each, in points; a side of 0 for none
void brt_squares(double x, double y, double side, double x2, double y2, double side2) {
    double s[6] = { x, y, side, x2, y2, side2 };
    memcpy(g_square, s, sizeof s);
}
static uint32_t colour_at(id<MTLTexture> t, double x, double y) {
    uint8_t p[4] = { 0 };
    if (x < 0 || y < 0 || x >= t.width || y >= t.height) return 0;
    [t getBytes:p bytesPerRow:4 fromRegion:MTLRegionMake2D((NSUInteger)x, (NSUInteger)y, 1, 1) mipmapLevel:0];
    return (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}
static id next_tiled(CAMetalLayer *l, SEL c) {
    id<CAMetalDrawable> d = g_next(l, c);
    double k = l.contentsScale;
    if (l.framebufferOnly) l.framebufferOnly = NO;
    else [d addPresentedHandler:^(id<MTLDrawable> x) {
        Tiles s = { .ms = now_ms() - g_t0 };
        for (int i = 0; i < 8; i++) {
            double *q = g_square + (i / 4) * 3;
            if (q[2] > 0) s.c[i] = colour_at(((id<CAMetalDrawable>)x).texture, (q[0] + q[2] * (i % 2 ? 0.78 : 0.22)) * k, (q[1] + q[2] * (i / 2 % 2 ? 0.78 : 0.22)) * k);
        }
        int32_t n = atomic_fetch_add(&g_tiled, 1);
        if (n < 20000) g_tiles[n] = s;
    }];
    return d;
}
void brt_watch_squares(void) {
    if (g_next) return;
    g_t0 = now_ms();
    g_next = (id (*)(id, SEL))method_setImplementation(class_getInstanceMethod(CAMetalLayer.class, @selector(nextDrawable)), (IMP)next_tiled);
}
int32_t brt_square(int32_t i, double *ms, uint64_t *out) {
    if (i >= g_tiled || i >= 20000) return 0;
    *ms = g_tiles[i].ms;
    for (int k = 0; k < 8; k++) out[k] = g_tiles[i].c[k];
    return 1;
}
// ---- the last picture, whole, for what is looked for in it
static uint8_t *g_last;
static size_t g_lw, g_lh;
static double g_lk = 1;
static id next_kept(CAMetalLayer *l, SEL c) {
    id<CAMetalDrawable> d = g_next(l, c);
    double k = l.contentsScale;
    if (l.framebufferOnly) l.framebufferOnly = NO;
    else [d addPresentedHandler:^(id<MTLDrawable> x) {
        id<MTLTexture> t = ((id<CAMetalDrawable>)x).texture;
        @synchronized (NSApp) {
            if (g_lw != t.width || g_lh != t.height) { free(g_last); g_last = malloc(t.width * t.height * 4); }
            g_lw = t.width; g_lh = t.height; g_lk = k;
            [t getBytes:g_last bytesPerRow:g_lw * 4 fromRegion:MTLRegionMake2D(0, 0, g_lw, g_lh) mipmapLevel:0];
        }
    }];
    return d;
}
void brt_keep_picture(void) {
    if (g_next) return;
    g_next = (id (*)(id, SEL))method_setImplementation(class_getInstanceMethod(CAMetalLayer.class, @selector(nextDrawable)), (IMP)next_kept);
}
// The tallest upright line of the caret's red (`what` 0) or, near the caret found before, of what is chosen in a field (1):
// its place and height in points.
int32_t brt_find(int32_t what, double *x, double *y, double *h) {
    size_t best = 0;
    double cx = *x, cy = *y;
    @synchronized (NSApp) {
        for (size_t c = 0; c < g_lw; c++) for (size_t r = 0, run = 0; r < g_lh; r++) {
            uint8_t *p = g_last + 4 * (r * g_lw + c);
            // The caret is thin: a red part of a cover is not.
            size_t off = (size_t)(3 * g_lk);
            if (!what && c + off < g_lw && p[4 * off + 2] > 200 && p[4 * off + 1] < 90) { run = 0; continue; }
            if (!what && c >= off && p[2 - 4 * (long)off] > 200 && p[1 - 4 * (long)off] < 90) { run = 0; continue; }
            bool is = what && (fabs(c / g_lk - cx) > 60 || fabs(r / g_lk - cy) > 40) ? false : what ? p[0] > p[2] + 25 && p[0] > p[1] + 12 && p[0] > 60 && p[0] < 190 : p[2] > 140 && p[1] > 20 && p[1] < 75 && p[0] > 35 && p[0] < 100 && p[0] > p[1];
            run = is ? run + 1 : 0;
            if (run > best) { best = run; *x = c / g_lk; *y = (double)(r + 1 - run) / g_lk; }
        }
        *h = best / g_lk;
    }
    return best > 0;
}
void brt_save(const uint8_t *path, uint64_t n) {
    mkdir("/tmp/bloodify-tests", 0755);
    @autoreleasepool {
        @synchronized (NSApp) {
            NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:(NSInteger)g_lw pixelsHigh:(NSInteger)g_lh bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:(NSInteger)g_lw * 4 bitsPerPixel:32];
            for (size_t i = 0; i < g_lw * g_lh; i++) { uint8_t *p = r.bitmapData + 4 * i, *q = g_last + 4 * i; p[0] = q[2]; p[1] = q[1]; p[2] = q[0]; p[3] = 255; }
            [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[[NSString alloc] initWithBytes:path length:n encoding:NSUTF8StringEncoding] atomically:YES];
        }
    }
}
// Another device changes the list: the pretended Spotify waits for this file.
void brt_copied(const uint8_t *s, uint64_t n) {
    NSPasteboard *b = [NSPasteboard pasteboardWithName:@"bloodify-test"];
    [b clearContents];
    [b setString:[[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding] forType:NSPasteboardTypeString];
    [NSNotificationCenter.defaultCenter postNotificationName:NSApplicationDidBecomeActiveNotification object:NSApp];
}
void brt_elsewhere(void) { const char *p = getenv("FAKE_GO"); if (p) { FILE *f = fopen(p, "w"); if (f) fclose(f); } }

// 0 move, 1 left down, 2 left up, 3 left drag, 4 right down, 5 right up; x and y from the window's top left, in points.
void brt_mouse(int32_t kind, double x, double y, int32_t clicks, uint64_t flags) {
    @autoreleasepool {
    static const NSEventType ts[] = { NSEventTypeMouseMoved, NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp, NSEventTypeLeftMouseDragged, NSEventTypeRightMouseDown, NSEventTypeRightMouseUp };
    NSPoint p = NSMakePoint(x, g_w.contentView.bounds.size.height - y);
    bl_test_up = p.y;
    [NSApp postEvent:[NSEvent mouseEventWithType:ts[kind] location:p modifierFlags:flags timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:g_number context:nil eventNumber:0 clickCount:clicks pressure:kind == 1 || kind == 3 ? 1 : 0] atStart:NO];
    }
}
static NSPoint g_at;
static NSPoint (*g_where)(id, SEL);
static NSPoint wheel_where(NSEvent *e, SEL c) { return e.type == NSEventTypeScrollWheel ? g_at : g_where(e, c); }
void brt_wheel(double x, double y, double dy) {
    @autoreleasepool {
    static dispatch_once_t once;
    dispatch_once(&once, ^{ g_where = (NSPoint (*)(id, SEL))method_setImplementation(class_getInstanceMethod(NSEvent.class, @selector(locationInWindow)), (IMP)wheel_where); });
    g_at = NSMakePoint(x, g_w.contentView.bounds.size.height - y);
    CGEventRef e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 1, (int32_t)-dy);
    [NSApp postEvent:[NSEvent eventWithCGEvent:e] atStart:NO];
    CFRelease(e);
    }
}
// Turns the wheel `n` times, once for each picture of the screen, and answers how many pictures it shows a second. What
// takes longer than a picture shows in the gaps between the turns that arrive.
int32_t brt_roll(double x, double y, double dy, int32_t n) {
    static dispatch_source_t t;
    static int32_t left;
    long rate = NSScreen.mainScreen.maximumFramesPerSecond;
    left = n;
    if (t) return (int32_t)rate;
    t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, DISPATCH_TIMER_STRICT, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(t, DISPATCH_TIME_NOW, NSEC_PER_SEC / (uint64_t)rate, 0);
    dispatch_source_set_event_handler(t, ^{ if (left > 0) { left--; brt_wheel(x, y, dy); } });
    dispatch_resume(t);
    return (int32_t)rate;
}
void brt_key(const uint8_t *s, uint64_t n, int32_t code, uint64_t flags) {
    @autoreleasepool {
    NSString *t = [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding];
    // As a keyboard has it: ⌥ and a letter write another sign.
    NSString *w = !(flags & NSEventModifierFlagOption) ? t : code == 38 ? @"∆" : code == 0 ? @"å" : t;
    for (int k = 0; k < 2; k++) [NSApp postEvent:[NSEvent keyEventWithType:k ? NSEventTypeKeyUp : NSEventTypeKeyDown location:NSZeroPoint modifierFlags:flags timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:g_number context:nil characters:w charactersIgnoringModifiers:t isARepeat:NO keyCode:(uint16_t)code] atStart:NO];
    }
}
// The red button, pressed.
void brt_red(void) { [[g_w standardWindowButton:NSWindowCloseButton] performClick:nil]; }
// A click on the Dock icon, as macOS tells the program of it.
void brt_dock(void) { [(id<NSApplicationDelegate>)NSApp.delegate applicationShouldHandleReopen:NSApp hasVisibleWindows:g_w.isVisible]; }
int32_t brt_shown(void) { return g_w.isVisible; }
// What macOS draws above the window's picture, as a picture.
void brt_layers(const uint8_t *path, uint64_t n) {
    @autoreleasepool {
        NSString *to = [[NSString alloc] initWithBytes:path length:n encoding:NSUTF8StringEncoding];
        {
            CALayer *x = g_w.contentView.layer;
            double k = g_w.backingScaleFactor;
            CGColorSpaceRef s = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CGContextRef c = CGBitmapContextCreate(NULL, (size_t)(x.bounds.size.width * k), (size_t)(x.bounds.size.height * k), 8, 0, s, kCGImageAlphaPremultipliedLast);
            CGColorSpaceRelease(s);
            CGContextScaleCTM(c, k, k);
            [x renderInContext:c];
            CGImageRef i = CGBitmapContextCreateImage(c);
            [[[[NSBitmapImageRep alloc] initWithCGImage:i] representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:to atomically:YES];
            CGImageRelease(i);
            CGContextRelease(c);
        }
    }
}
double brt_width(void) { return g_w.contentView.bounds.size.width; }
double brt_height(void) { return g_w.contentView.bounds.size.height; }
