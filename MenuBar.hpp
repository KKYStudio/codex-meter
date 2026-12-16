#import <AppKit/AppKit.h>

// Main-thread view of the latest snapshot. No file I/O or periodic updates.
@interface MeterMenuBar : NSObject <NSMenuDelegate>
@property(nonatomic) BOOL enabled;
@property(nonatomic,copy) void (^onOpen)(void);
@property(nonatomic,copy) void (^onRefresh)(void);
@property(nonatomic,copy) void (^onDisable)(void);
- (void)updateQuota:(Dict *)quota;
@end

@implementation MeterMenuBar {
    NSStatusItem *_item;
    NSMenuItem *_balance, *_countdown, *_fiveHour, *_observed;
    Dict *_quota;
    NSTimer *_expiry;
}
- (instancetype)init {
    if ((self = [super init])) {
        self.enabled = [NSUserDefaults.standardUserDefaults boolForKey:@"menuBarEnabled"];
    }
    return self;
}
- (BOOL)enabled { return _item != nil; }
- (void)setEnabled:(BOOL)enabled {
    if (enabled == self.enabled) return;
    [NSUserDefaults.standardUserDefaults setBool:enabled forKey:@"menuBarEnabled"];
    if (!enabled) {
        [_expiry invalidate];
        _expiry = nil;
        [NSStatusBar.systemStatusBar removeStatusItem:_item];
        _item = nil;
        return;
    }
    _item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    _item.button.image = [NSImage imageWithSystemSymbolName:@"cat.fill" accessibilityDescription:localized(@"Codex 用量计",@"Codex Meter")];
    _item.button.imagePosition = NSImageLeft;
    _item.button.font = [NSFont monospacedDigitSystemFontOfSize:13 weight:NSFontWeightMedium];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:localized(@"Codex 用量计",@"Codex Meter")];
    menu.delegate = self;
    _balance = [menu addItemWithTitle:@"" action:NULL keyEquivalent:@""];
    _countdown = [menu addItemWithTitle:@"" action:NULL keyEquivalent:@""];
    _fiveHour = [menu addItemWithTitle:@"" action:NULL keyEquivalent:@""];
    _observed = [menu addItemWithTitle:@"" action:NULL keyEquivalent:@""];
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:localized(@"打开用量面板",@"Open Meter") action:@selector(openPanel:) keyEquivalent:@""].target = self;
    [menu addItemWithTitle:localized(@"刷新额度",@"Refresh Quota") action:@selector(refreshQuota:) keyEquivalent:@""].target = self;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:localized(@"停用菜单栏模式",@"Disable Menu Bar Mode") action:@selector(disable:) keyEquivalent:@""].target = self;
    [menu addItemWithTitle:localized(@"退出用量计",@"Quit Meter") action:@selector(terminate:) keyEquivalent:@""].target = NSApp;
    _item.menu = menu;
    [self updateQuota:_quota];
}
- (void)renderQuota {
    if (!_item) return;
    NSDateFormatter *stamp = [NSDateFormatter new];
    stamp.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    stamp.dateFormat = @"MM/dd HH:mm";
    NSNumberFormatter *pct = [NSNumberFormatter new];
    pct.maximumFractionDigits = 1;
    NSDate *now = NSDate.date;
    NSDate *reset = [NSDate dateWithTimeIntervalSince1970:[_quota[@"reset"] doubleValue]];
    double left = [reset timeIntervalSinceDate:now];
    BOOL recorded = [_quota[@"used"] isKindOfClass:NSNumber.class] && _quota[@"reset"];
    BOOL valid = recorded && left > 0;
    NSString *mode = [NSUserDefaults.standardUserDefaults stringForKey:@"fiveHourDisplay"];
    Dict *five = [mode isEqual:@"hide"] ? nil : _quota[@"five"];
    BOOL hasFive = [five[@"used"] isKindOfClass:NSNumber.class] && five[@"reset"];
    NSDate *shortReset = [NSDate dateWithTimeIntervalSince1970:[five[@"reset"] doubleValue]];
    BOOL shortValid = hasFive && [shortReset timeIntervalSinceDate:now] > 0;
    _observed.hidden = !_quota[@"at"];
    if (!_observed.hidden) {
        NSDate *at = [NSDate dateWithTimeIntervalSince1970:[_quota[@"at"] doubleValue]];
        _observed.title = [localized(@"本地快照  ",@"Local snapshot  ") stringByAppendingString:[stamp stringFromDate:at]];
    }
    _balance.hidden = !recorded && hasFive;
    _countdown.hidden = !valid;
    if (valid) {
        double used = [_quota[@"used"] doubleValue];
        NSString *remaining = [[pct stringFromNumber:@(MAX(0.,100.-used))] stringByAppendingString:@"%"];
        _item.button.title = remaining;
        _balance.title = [NSString stringWithFormat:localized(@"周剩余 %@  ·  已用 %@%%",@"Weekly left %@  ·  used %@%%"),remaining,[pct stringFromNumber:@(used)]];
        long minutes = (long)ceil(left / 60.);
        NSString *duration = minutes >= 1440 ?
            [NSString stringWithFormat:localized(@"%ld 天 %ld 小时",@"%ldd %ldh"), minutes/1440, minutes/60%24] :
            [NSString stringWithFormat:localized(@"%ld 小时 %ld 分",@"%ldh %ldm"), minutes/60, minutes%60];
        _countdown.title = [NSString stringWithFormat:localized(@"%@ 后重置  ·  %@",@"Reset in %@  ·  %@"),duration,[stamp stringFromDate:reset]];
    } else {
        _item.button.title = @"—";
        _balance.title = recorded ? localized(@"已过周重置点，等待新快照",@"Weekly reset · waiting for data") : localized(@"暂未读取到周额度",@"No weekly quota reading");
    }
    _fiveHour.hidden = !hasFive && ![mode isEqual:@"show"];
    if (shortValid) {
        double used = [five[@"used"] doubleValue];
        NSString *remaining = [pct stringFromNumber:@(MAX(0.,100.-used))];
        _fiveHour.title = [NSString stringWithFormat:localized(@"5 小时剩余 %@%%  ·  已用 %@%%  ·  %@ 重置",@"5h left %@%%  ·  used %@%%  ·  resets %@"),
            remaining,[pct stringFromNumber:@(used)],[stamp stringFromDate:shortReset]];
        if (!valid) _item.button.title = [NSString stringWithFormat:@"5h %@%%",remaining];
    } else if (!_fiveHour.hidden) {
        _fiveHour.title = hasFive ? localized(@"5 小时额度已重置，等待新快照",@"5h reset · waiting for data") : localized(@"暂未读取到 5 小时额度",@"No 5h reading");
    }
    NSString *summary = !valid && hasFive ? _fiveHour.title : _balance.title;
    _item.button.toolTip = [localized(@"Codex 用量计  ·  ",@"Codex Meter  ·  ") stringByAppendingString:summary];

    // Wake only at a visible reset, then arm the other window if still valid.
    [_expiry invalidate];
    _expiry = nil;
    NSDate *next = valid ? reset : nil;
    if (shortValid) next = next ? [next earlierDate:shortReset] : shortReset;
    if (next) {
        __weak MeterMenuBar *weakSelf = self;
        _expiry = [[NSTimer alloc] initWithFireDate:next interval:0 repeats:NO block:^(NSTimer *timer) {
            [weakSelf renderQuota];
        }];
        [NSRunLoop.mainRunLoop addTimer:_expiry forMode:NSRunLoopCommonModes];
    }
}
- (void)updateQuota:(Dict *)quota {
    _quota = quota;
    [self renderQuota];
}
- (void)menuNeedsUpdate:(NSMenu *)menu { [self renderQuota]; }
- (void)openPanel:(id)sender { if (_onOpen) _onOpen(); }
- (void)refreshQuota:(id)sender { if (_onRefresh) _onRefresh(); }
- (void)disable:(id)sender {
    self.enabled = NO;
    if (_onDisable) _onDisable();
}
@end
