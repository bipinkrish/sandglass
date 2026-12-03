/* Sandglass.app's launcher (make app).
 *
 * macOS hands a file to an app as an event, not as an argument, so the app
 * needs this small Cocoa program; the real work is done by the sandglass tool
 * next to it in Contents/MacOS, the same binary as on the command line:
 *
 *   a .sand file         is unpacked next to the archive, which is kept
 *   a folder (or file)   is packed into NAME.sand next to it, and kept
 *
 * Nothing already there is ever replaced: an unpack goes into a new folder
 * first, and every name that is taken gets " 2", " 3", ...  The results are
 * shown in Finder.  Opened with nothing, it says how to use the tool from
 * Terminal.
 */
#import <Cocoa/Cocoa.h>

static NSString *const NoteTitle = @"Sandglass";

/* lstat, not stat: a dangling link still takes the name */
static BOOL taken(NSString *path)
{
    return [NSFileManager.defaultManager attributesOfItemAtPath:path error:nil] != nil;
}

/* "base", "base 2", ... (with ext if given) that is free in dir, also as .part */
static NSString *freeName(NSString *dir, NSString *base, NSString *ext)
{
    for (int i = 1;; i++) {
        NSString *n = i == 1 ? base : [NSString stringWithFormat:@"%@ %d", base, i];
        if (ext)
            n = [n stringByAppendingPathExtension:ext];
        NSString *p = [dir stringByAppendingPathComponent:n];
        if (!taken(p) && !taken([p stringByAppendingString:@".part"]))
            return n;
    }
}

@interface Launcher : NSObject <NSApplicationDelegate>
@end

@implementation Launcher {
    NSMutableArray<NSURL *> *queue, *results;
    BOOL gotFiles, busy, cancelled;
    NSTask *task;
    NSPanel *panel;
    NSTextField *label;
    NSProgressIndicator *bar;
}

- (instancetype)init
{
    if ((self = [super init])) {
        queue = [NSMutableArray new];
        results = [NSMutableArray new];
    }
    return self;
}

/* ---- the window shown while working ------------------------------------- */

- (void)makePanel
{
    panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 440, 118)
                                       styleMask:NSWindowStyleMaskTitled
                                         backing:NSBackingStoreBuffered
                                           defer:YES];
    panel.title = NoteTitle;
    panel.releasedWhenClosed = NO;
    NSView *v = panel.contentView;
    label = [NSTextField labelWithString:@""];
    label.frame = NSMakeRect(20, 76, 400, 20);
    label.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [v addSubview:label];
    bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(20, 50, 400, 20)];
    bar.indeterminate = YES;
    bar.style = NSProgressIndicatorStyleBar;
    [v addSubview:bar];
    NSButton *stop = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancel:)];
    stop.frame = NSMakeRect(330, 10, 96, 32);
    stop.keyEquivalent = @"\033";
    [v addSubview:stop];
    [panel center];
}

- (void)cancel:(id)sender
{
    cancelled = YES;
    [task interrupt];   /* SIGINT: sandglass stops cleanly and exits 130 */
}

/* ---- the queue ---------------------------------------------------------- */

- (void)application:(NSApplication *)app openURLs:(NSArray<NSURL *> *)urls
{
    gotFiles = YES;
    [queue addObjectsFromArray:urls];
    if (!busy)
        [self next];
}

- (void)next
{
    if (queue.count == 0) {
        busy = NO;
        [panel orderOut:nil];
        if (results.count)
            [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:results];
        [NSApp terminate:nil];
        return;
    }
    busy = YES;
    NSURL *url = queue.firstObject;
    [queue removeObjectAtIndex:0];
    if ([url.pathExtension.lowercaseString isEqualToString:@"sand"])
        [self unpack:url];
    else
        [self pack:url];
}

- (void)pack:(NSURL *)src
{
    NSString *dir = src.URLByDeletingLastPathComponent.path, *name = src.lastPathComponent;
    NSString *out = freeName(dir, name, @"sand");
    NSString *outPath = [dir stringByAppendingPathComponent:out];
    [self run:@[@"pack", name, @"--keep", @"-o", out, @"-q"]
           in:dir
        doing:[NSString stringWithFormat:@"Packing %@…", name]
       failed:[NSString stringWithFormat:@"%@ could not be packed", name]
         then:^(BOOL ok) {
             if (ok)
                 [self->results addObject:[NSURL fileURLWithPath:outPath]];
             else
                 [NSFileManager.defaultManager removeItemAtPath:[outPath stringByAppendingString:@".part"] error:nil];
         }];
}

- (void)unpack:(NSURL *)archive
{
    NSString *dir = archive.URLByDeletingLastPathComponent.path, *name = archive.lastPathComponent;
    NSString *base = name.stringByDeletingPathExtension;
    /* a new folder first: unpack replaces what has the same name */
    NSString *tmp = [dir stringByAppendingPathComponent:
                             freeName(dir, [base stringByAppendingString:@" (unpacking)"], nil)];
    [self run:@[@"unpack", name, @"--keep", @"-C", tmp, @"-q"]
           in:dir
        doing:[NSString stringWithFormat:@"Unpacking %@…", name]
       failed:[NSString stringWithFormat:@"%@ could not be unpacked", name]
         then:^(BOOL ok) {
             NSFileManager *fm = NSFileManager.defaultManager;
             if (!ok) {
                 [fm removeItemAtPath:tmp error:nil];
                 return;
             }
             NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:tmp error:nil];
             NSString *final = nil;
             if (items.count == 1) {   /* one folder or file: put it next to the archive */
                 NSString *item = items[0], *from = [tmp stringByAppendingPathComponent:item];
                 BOOL isDir = NO;
                 [fm fileExistsAtPath:from isDirectory:&isDir];
                 NSString *ext = isDir ? @"" : item.pathExtension;   /* photos 2, notes 2.txt */
                 NSString *name = ext.length ? freeName(dir, item.stringByDeletingPathExtension, ext)
                                             : freeName(dir, item, nil);
                 NSString *to = [dir stringByAppendingPathComponent:name];
                 if ([fm moveItemAtPath:from toPath:to error:nil]) {
                     [fm removeItemAtPath:tmp error:nil];
                     final = to;
                 }
             }
             if (!final) {             /* several: keep them together */
                 NSString *folder = [dir stringByAppendingPathComponent:freeName(dir, base, nil)];
                 final = [fm moveItemAtPath:tmp toPath:folder error:nil] ? folder : tmp;
             }
             [self->results addObject:[NSURL fileURLWithPath:final]];
         }];
}

/* Run the tool in dir; show the panel if it takes a moment; on an error show
 * what the tool said, then go on with the next item. */
- (void)run:(NSArray<NSString *> *)args
         in:(NSString *)dir
      doing:(NSString *)doing
     failed:(NSString *)failed
       then:(void (^)(BOOL ok))then
{
    NSString *tool = [NSBundle.mainBundle pathForAuxiliaryExecutable:@"sandglass"];
    NSPipe *err = [NSPipe pipe];
    task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:tool];
    task.arguments = args;
    task.currentDirectoryURL = [NSURL fileURLWithPath:dir isDirectory:YES];
    task.standardOutput = NSFileHandle.fileHandleWithNullDevice;
    task.standardError = err;
    cancelled = NO;

    NSError *e = nil;
    if (![task launchAndReturnError:&e]) {
        then(NO);
        [self alert:failed info:e.localizedDescription];
        [self next];
        return;
    }
    [err.fileHandleForWriting closeFile];

    NSTask *t = task;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 400 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        if (self->task != t || !t.running)
            return;
        if (!self->panel)
            [self makePanel];
        self->label.stringValue = doing;
        [self->bar startAnimation:nil];
        [NSApp activateIgnoringOtherApps:YES];
        [self->panel makeKeyAndOrderFront:nil];
    });

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSData *said = [err.fileHandleForReading readDataToEndOfFile];   /* never fills up */
        [t waitUntilExit];
        dispatch_async(dispatch_get_main_queue(), ^{
            self->task = nil;
            [self->bar stopAnimation:nil];
            [self->panel orderOut:nil];
            BOOL ok = t.terminationReason == NSTaskTerminationReasonExit && t.terminationStatus == 0;
            then(ok);
            if (!ok && !self->cancelled) {
                NSString *text = [[NSString alloc] initWithData:said encoding:NSUTF8StringEncoding] ?: @"";
                text = [text stringByReplacingOccurrencesOfString:@"sandglass: " withString:@""];
                text = [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
                [self alert:failed info:text.length ? text : @"sandglass stopped without saying why."];
            }
            if (self->cancelled)
                [self->queue removeAllObjects];
            [self next];
        });
    });
}

- (void)alert:(NSString *)message info:(NSString *)info
{
    NSAlert *a = [NSAlert new];
    a.alertStyle = NSAlertStyleWarning;
    a.messageText = message;
    a.informativeText = info;
    [NSApp activateIgnoringOtherApps:YES];
    [a runModal];
}

/* ---- opened with nothing ------------------------------------------------ */

- (void)applicationDidFinishLaunching:(NSNotification *)n
{
    /* files opened at launch arrive just after this */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        if (!self->gotFiles)
            [self about];
    });
}

- (void)about
{
    NSString *tool = [NSBundle.mainBundle pathForAuxiliaryExecutable:@"sandglass"];
    NSString *link = [NSString stringWithFormat:@"sudo ln -sf '%@' /usr/local/bin/sandglass", tool];
    NSString *version = NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"];
    NSAlert *a = [NSAlert new];
    a.messageText = [NSString stringWithFormat:@"Sandglass %@", version ?: @""];
    a.informativeText = [NSString stringWithFormat:
        @"Open a .sand file to unpack it next to the archive, or drop a folder on "
        @"Sandglass to pack it. Both keep the original.\n\n"
        @"The sandglass command is inside this app. To use it in Terminal "
        @"(for --delete and the other options), link it once:\n\n%@", link];
    [a addButtonWithTitle:@"OK"];
    [a addButtonWithTitle:@"Copy Command"];
    [NSApp activateIgnoringOtherApps:YES];
    if ([a runModal] == NSAlertSecondButtonReturn) {
        [NSPasteboard.generalPasteboard clearContents];
        [NSPasteboard.generalPasteboard setString:link forType:NSPasteboardTypeString];
    }
    /* files dropped while the alert was open arrive after it closes */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        if (!self->gotFiles)
            [NSApp terminate:nil];
    });
}

@end

int main(void)
{
    @autoreleasepool {
        NSApplication *app = NSApplication.sharedApplication;
        NSMenu *bar = [NSMenu new], *menu = [NSMenu new];
        NSMenuItem *top = [NSMenuItem new];
        [menu addItemWithTitle:@"Quit Sandglass" action:@selector(terminate:) keyEquivalent:@"q"];
        top.submenu = menu;
        [bar addItem:top];
        app.mainMenu = bar;
        Launcher *launcher = [Launcher new];
        app.delegate = launcher;
        [app run];
    }
    return 0;
}
