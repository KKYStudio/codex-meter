#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "Language.hpp"
#include "Usage.hpp"
#include "MenuBar.hpp"
#include "Export.hpp"
#include "MCP.hpp"
#include "Showcase.hpp"
#include "AIHandoff.hpp"

static NSString *csv(Dict *session, Dict *detail) {
    NSMutableString *out = [NSMutableString stringWithString:
        @"\uFEFF会话 ID,索引累计 Token,任务序号,任务 ID,开始时间,结束时间,状态,用时毫秒,模型,总 Token,输入,其中缓存,输出,其中推理,数据来源,思考强度,开始套餐,结束套餐,首个周快照时间,末个周快照时间,期初周已用百分比,期末周已用百分比,账户期间变化百分点,周重置时间,本轮周额度推算百分比,存在本机并行,计入子代理轮数,套餐名称,期初5小时已用百分比,期末5小时已用百分比,5小时账户变化百分点,5小时重置时间,本轮5小时额度推算百分比\r\n"];
    NSDateFormatter *fmt = [NSDateFormatter new];
    fmt.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    fmt.dateFormat = @"yyyy-MM-dd HH:mm:ss Z";
    NSString *(^stamp)(NSNumber *) = ^NSString *(NSNumber *t) {
        return t.longLongValue ? [fmt stringFromDate:[NSDate dateWithTimeIntervalSince1970:t.doubleValue]] : @"";
    };
    int number = 0;
    for (Dict *row in detail[@"turns"]) {
        NSArray *cells = @[session[@"id"],session[@"total"],@(++number),row[@"id"],stamp(row[@"start"]),
            stamp(row[@"end"]),row[@"status"],row[@"ms"],row[@"model"],row[@"total"],row[@"input"],
            row[@"cached"],row[@"output"],row[@"reasoning"],row[@"basis"],row[@"effort"],
            row[@"first"][@"plan"] ?: row[@"firstFive"][@"plan"] ?: @"",row[@"last"][@"plan"] ?: row[@"lastFive"][@"plan"] ?: @"",
            stamp(row[@"first"][@"at"]),stamp(row[@"last"][@"at"]),
            row[@"first"][@"used"] ?: missing(),row[@"last"][@"used"] ?: missing(),
            row[@"change"] ?: missing(),stamp(row[@"last"][@"reset"]),row[@"estimate"] ?: missing(),
            row[@"parallel"] ?: missing(),row[@"includedChildren"] ?: missing(),
            row[@"last"][@"planName"] ?: row[@"lastFive"][@"planName"] ?: @"",
            row[@"firstFive"][@"used"] ?: missing(),row[@"lastFive"][@"used"] ?: missing(),
            row[@"changeFive"] ?: missing(),stamp(row[@"lastFive"][@"reset"]),row[@"estimateFive"] ?: missing()];
        NSMutableArray *fields = [NSMutableArray array];
        for (id value in cells) {
            NSString *text = value == missing() ? @"" : [value description];
            if ([text rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"=+-@\t\r\n"]].location == 0)
                text = [@"'" stringByAppendingString:text];
            [fields addObject:[NSString stringWithFormat:@"\"%@\"",
                [text stringByReplacingOccurrencesOfString:@"\"" withString:@"\"\""]]];
        }
        [out appendFormat:@"%@\r\n",[fields componentsJoinedByString:@","]];
    }
    return out;
}

// The official deep link opens a composer draft. There is no send action.
static NSURL *draftURL(NSString *prompt, NSString *path) {
    NSURLComponents *url=[NSURLComponents componentsWithString:@"codex://threads/new"];
    NSMutableArray *fields=[NSMutableArray array];
    if (prompt.length) [fields addObject:[NSURLQueryItem queryItemWithName:@"prompt" value:prompt]];
    if (path.length) [fields addObject:[NSURLQueryItem queryItemWithName:@"path" value:path]];
    if (fields.count) {
        url.queryItems=fields;
        url.percentEncodedQuery=[url.percentEncodedQuery stringByReplacingOccurrencesOfString:@"+" withString:@"%2B"];
    }
    return url.URL;
}
// Only the explicit Hermes control uses the client's CLI. Never parse or
// overwrite its YAML here, and never run commands supplied by the web view.
static NSString *hermesPath() {
    return [NSHomeDirectory() stringByAppendingPathComponent:@".local/bin/hermes"];
}
static NSData *hermesCommand(NSArray *arguments) {
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:hermesPath()];
    task.currentDirectoryURL = [NSURL fileURLWithPath:NSHomeDirectory()];
    task.arguments = arguments;
    NSPipe *out = [NSPipe pipe];
    task.standardOutput = out;
    task.standardInput = task.standardError = NSFileHandle.fileHandleWithNullDevice;
    if (![task launchAndReturnError:nil]) return nil;
    NSData *data = out.fileHandleForReading.readDataToEndOfFile;
    [task waitUntilExit];
    return task.terminationStatus == 0 ? data : nil;
}
static Dict *hermesAccess(NSNumber *desired) {
    NSData *data = hermesCommand(@[@"mcp",@"get",@"codex_meter",@"--json"]);
    Dict *config = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
    if (![config isKindOfClass:NSDictionary.class] || ![config[@"transport"] isEqual:@"stdio"] ||
        ![config[@"command"] isEqual:NSBundle.mainBundle.executablePath] ||
        ![config[@"args"] isEqual:@[@"--mcp"]])
        return @{@"error":localized(@"未找到指向此应用的 codex_meter 配置。请检查 Hermes 的本机 MCP 设置。",@"No codex_meter entry for this app")};
    if (desired && ![desired isEqual:config[@"enabled"]]) {
        if (!hermesCommand(@[@"mcp",desired.boolValue ? @"enable" : @"disable",@"codex_meter"]))
            return @{@"error":localized(@"Hermes 未能保存开关，请检查客户端配置。",@"Hermes could not save this setting. Check the client.")};
    }
    return @{@"enabled":desired ?: config[@"enabled"]};
}

@interface Meter : NSObject <NSApplicationDelegate, NSWindowDelegate, WKScriptMessageHandler, WKNavigationDelegate>
@end

static constexpr CGFloat sidebarWidth = 218;

@implementation Meter {
    NSWindow *_window;
    MeterMenuBar *_mini;
    NSMenuItem *_miniToggle;
    NSSet *_launchable;
    WKWebView *_web;
    NSOperationQueue *_work;
    Row *_paths, *_sessions, *_estimates;
    Dict *_selected, *_result, *_handoff;
    NSString *_theme;
    BOOL _checkingHermes;
    NSTask *_summary;
}

- (void)appearance:(NSString *)mode {
    _theme=mode ?: @"auto";
    _window.appearance=[mode isEqual:@"dark"]?[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua]:
        [mode isEqual:@"light"]?[NSAppearance appearanceNamed:NSAppearanceNameAqua]:nil;
}
- (void)setupMenu {
    NSMenu *bar = [NSMenu new];
    NSMenu *app = [NSMenu new];
    [bar addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = app;
    [app addItemWithTitle:localized(@"项目与会话…",@"Projects & Sessions…") action:@selector(projectPicker:) keyEquivalent:@"k"].target = self;
    _miniToggle = [app addItemWithTitle:localized(@"菜单栏迷你模式",@"Menu Bar Mode") action:@selector(toggleMini:) keyEquivalent:@""];
    _miniToggle.target = self;
    _miniToggle.state = _mini.enabled ? NSControlStateValueOn : NSControlStateValueOff;
    [app addItemWithTitle:localized(@"刷新用量",@"Refresh Usage") action:@selector(refresh:) keyEquivalent:@"r"].target = self;
    [app addItemWithTitle:localized(@"导出当前会话…",@"Export Session…") action:@selector(save:) keyEquivalent:@"s"].target = self;
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:localized(@"隐藏用量计",@"Hide Meter") action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:localized(@"关闭窗口",@"Close Window") action:@selector(performClose:) keyEquivalent:@"w"];
    [app addItemWithTitle:localized(@"退出用量计",@"Quit Meter") action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu *edit = [NSMenu new];
    [bar addItemWithTitle:localized(@"编辑",@"Edit") action:nil keyEquivalent:@""].submenu = edit;
    [edit addItemWithTitle:localized(@"撤销",@"Undo") action:@selector(undo:) keyEquivalent:@"z"];
    [edit addItemWithTitle:localized(@"重做",@"Redo") action:@selector(redo:) keyEquivalent:@"Z"];
    [edit addItemWithTitle:localized(@"剪切",@"Cut") action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:localized(@"拷贝",@"Copy") action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:localized(@"粘贴",@"Paste") action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:localized(@"全选",@"Select All") action:@selector(selectAll:) keyEquivalent:@"a"];
    NSMenu *languages = [NSMenu new];
    [bar addItemWithTitle:@"Language / 语言" action:nil keyEquivalent:@""].submenu = languages;
    NSDictionary *labels = @{@"auto":localized(@"跟随系统",@"System"), @"zh":@"简体中文", @"en":@"English"};
    for (NSString *mode in @[@"auto",@"zh",@"en"]) {
        NSMenuItem *item = [languages addItemWithTitle:labels[mode] action:@selector(changeLanguage:) keyEquivalent:@""];
        item.target = self;
        item.representedObject = mode;
        item.state = [mode isEqual:languageMode()] ? NSControlStateValueOn : NSControlStateValueOff;
    }
    NSApp.mainMenu = bar;
}
- (void)loadPanel:(BOOL)stats restore:(NSString *)key {
    NSString *path = [NSBundle.mainBundle pathForResource:(useEnglish() ? @"index.en" : @"index") ofType:@"html"];
    NSString *html = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil];
    NSString *policy = @"<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; img-src data:; base-uri 'none'; form-action 'none'\">";
    html = [html stringByReplacingOccurrencesOfString:@"<head>" withString:[@"<head>" stringByAppendingString:policy]];
    NSString *night=[NSString stringWithContentsOfFile:[NSBundle.mainBundle pathForResource:@"night" ofType:@"css"] encoding:NSUTF8StringEncoding error:nil];
    html=[html stringByReplacingOccurrencesOfString:@"</style>" withString:[night stringByAppendingString:@"</style>"]];
    NSString *restore = [[NSUUID alloc] initWithUUIDString:key] ? key : @"";
    NSString *body = [NSString stringWithFormat:@"<body data-page='%@' data-restore='%@'>",stats ? @"stats" : @"home",restore];
    html = [html stringByReplacingOccurrencesOfString:@"<body>" withString:body];
    [_web loadHTMLString:html baseURL:nil];
}
- (void)changeLanguage:(NSMenuItem *)item {
    NSString *mode = item.representedObject;
    [_web callAsyncJavaScript:@"if (document.getElementById('overlay').hidden) send('language',{mode,stats:page==='stats',id:selected?.id})"
        arguments:@{@"mode":mode} inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
}
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    _work = [NSOperationQueue new];
    _work.maxConcurrentOperationCount = 1;
    _work.qualityOfService = NSQualityOfServiceUtility;
    _paths = [NSMutableDictionary dictionary];
    _sessions = [NSMutableDictionary dictionary];
    _mini = [MeterMenuBar new];
    __weak Meter *weakSelf = self;
    _mini.onOpen = ^{ [weakSelf revealPanel]; };
    _mini.onRefresh = ^{ [weakSelf refreshMini]; };
    _mini.onDisable = ^{ [weakSelf revealPanel]; [weakSelf syncMini]; };
    [self setupMenu];
    BOOL collapsed = [NSUserDefaults.standardUserDefaults boolForKey:@"hideSessions"];
    CGFloat panel = collapsed ? 0 : sidebarWidth;
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,444+panel,610)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable|NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.title = localized(@"Codex 用量计",@"Codex Meter");
    _window.contentMinSize = NSMakeSize(360+panel,460);
    [_window center];
    [self appearance:[NSUserDefaults.standardUserDefaults stringForKey:@"theme"]];
    WKWebViewConfiguration *cfg = [WKWebViewConfiguration new];
    cfg.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    [cfg.userContentController addScriptMessageHandler:self name:@"meter"];
    _web = [[WKWebView alloc] initWithFrame:_window.contentView.bounds configuration:cfg];
    _web.navigationDelegate = self;
    _window.contentView = _web;
    [self loadPanel:NO restore:@""];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activate];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
    if (!_mini.enabled) return YES;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    return NO;
}
- (BOOL)applicationShouldHandleReopen:(NSApplication *)application hasVisibleWindows:(BOOL)visible {
    if (!visible) [self revealPanel];
    return YES;
}
- (void)revealPanel {
    if (NSApp.activationPolicy != NSApplicationActivationPolicyRegular)
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activate];
}
- (void)projectPicker:(id)sender {
    [self revealPanel];
    [_web evaluateJavaScript:@"window.showProjects()" completionHandler:nil];
}
- (void)syncMini {
    _miniToggle.state = _mini.enabled ? NSControlStateValueOn : NSControlStateValueOff;
    [_web callAsyncJavaScript:@"window.receiveMini(enabled)" arguments:@{@"enabled":@(_mini.enabled)}
        inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
}
- (void)toggleMini:(id)sender {
    _mini.enabled = !_mini.enabled;
    [self syncMini];
}
- (void)refreshMini {
    if (_window.isVisible) { [self refresh:nil]; return; }
    [_work addOperationWithBlock:^{
        try {
            Dict *sample = overview([NSMutableDictionary dictionary],Scope::Quota,true);
            dispatch_async(dispatch_get_main_queue(), ^{
                [self->_mini updateQuota:sample[@"quota"]];
                [self->_web callAsyncJavaScript:@"window.receiveSample(sample)"
                    arguments:@{@"sample":@{@"quota":sample[@"quota"],@"history":sample[@"history"]}}
                    inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
            });
        } catch (const exception &) {
            dispatch_async(dispatch_get_main_queue(), ^{ [self->_mini updateQuota:@{}]; });
        }
    }];
}

- (void)webView:(WKWebView *)view decidePolicyForNavigationAction:(WKNavigationAction *)action
decisionHandler:(void (^)(WKNavigationActionPolicy))reply {
    reply([action.request.URL.scheme isEqual:@"about"] ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)refresh:(id)sender {
    [_web evaluateJavaScript:@"window.refresh()"
        completionHandler:nil];
}
- (void)save:(id)sender {
    if (![accessSettings()[@"csv"] boolValue]) { [self notify:localized(@"CSV 导出已关闭",@"CSV export is off")]; return; }
    if (!_result || !_selected) { NSBeep(); return; }
    NSSavePanel *panel = [NSSavePanel savePanel];
    panel.allowedContentTypes = @[UTTypeCommaSeparatedText];
    panel.nameFieldStringValue = [NSString stringWithFormat:@"Codex-%@.csv",[_selected[@"id"] substringToIndex:8]];
    panel.message = localized(@"保存当前会话的用量和任务编号，不含对话正文。",@"Save usage and task IDs without conversation text.");
    NSString *data = csv(_selected, _result);
    [panel beginSheetModalForWindow:_window completionHandler:^(NSModalResponse response) {
        if (response != NSModalResponseOK) return;
        NSError *error = nil;
        if (![data writeToURL:panel.URL atomically:YES encoding:NSUTF8StringEncoding error:&error])
            [NSApp presentError:error];
    }];
}
- (void)notify:(NSString *)text {
    [_web callAsyncJavaScript:@"window.notifyUser(text)" arguments:@{@"text":text}
        inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
}
- (void)saveJSON:(BOOL)full {
    if (![accessSettings()[@"json"] boolValue]) { [self notify:localized(@"JSON 导出已关闭",@"JSON export is off")]; return; }
    NSSavePanel *panel = [NSSavePanel savePanel];
    panel.allowedContentTypes = @[UTTypeJSON];
    panel.nameFieldStringValue = full ? @"codex-usage.json" : @"codex-quota.json";
    panel.message = full ? localized(@"导出账户额度、本月折算与本机 Token 分组汇总，不含会话标识或正文。",@"Export quota, monthly estimate and local token totals.") :
        localized(@"导出账户套餐、最近额度快照与重置时间，不含会话信息。",@"Export plan, latest quota and reset times.");
    [panel beginSheetModalForWindow:_window completionHandler:^(NSModalResponse response) {
        if (response != NSModalResponseOK) return;
        NSURL *url = panel.URL;
        [self->_work addOperationWithBlock:^{
            NSError *error = nil;
            try {
                NSData *data = exportData(full,true);
                [data writeToURL:url options:NSDataWritingAtomic error:&error];
            } catch (const exception &e) {
                error = [NSError errorWithDomain:@"Meter" code:1 userInfo:@{NSLocalizedDescriptionKey:@(e.what())}];
            }
            dispatch_async(dispatch_get_main_queue(),^{
                if (error) [NSApp presentError:error];
                else [self notify:localized(@"已保存 JSON",@"JSON saved")];
            });
        }];
    }];
}
- (void)deliver:(NSString *)method data:(Dict *)data generation:(int)request session:(Dict *)session {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (generation != request) return;
        if (data[@"sessions"]) {
            [self->_mini updateQuota:data[@"quota"]];
            NSMutableSet *keys = [NSMutableSet set];
            for (Dict *s in data[@"sessions"]) if (s[@"project"] && ![s[@"channel"] isEqual:@"cli"]) [keys addObject:s[@"id"]];
            self->_launchable = keys;
        }
        self->_selected = session;
        self->_result = session ? data : nil;
        NSString *script = [NSString stringWithFormat:@"window.%@(data)",method];
        [self->_web callAsyncJavaScript:script arguments:@{@"data":data} inFrame:nil
            inContentWorld:WKContentWorld.pageWorld completionHandler:^(id value, NSError *error) {
                if (error) NSLog(localized(@"无法更新用量视图，错误码 %ld",@"Cannot update view. Error %ld"),(long)error.code);
            }];
    });
}
// A summary is a one-shot task. No timer or process runs until the user asks.
- (void)cancelSummary {
    if (_summary.running) [_summary terminate];
    _summary = nil;
}
- (void)windowWillClose:(NSNotification *)note {
    [self cancelSummary];
    [_web evaluateJavaScript:@"window.closeSheet()" completionHandler:nil];
}
- (void)applicationWillTerminate:(NSNotification *)note {
    [self cancelSummary];
}
- (void)replySummary:(Dict *)result ticket:(NSNumber *)ticket {
    [_web callAsyncJavaScript:@"window.receiveSummary(ticket, data)" arguments:@{@"ticket":ticket,@"data":result}
        inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
}
- (void)startSummary:(NSString *)key ticket:(NSNumber *)ticket {
    if (![ticket isKindOfClass:NSNumber.class] || _summary) return;
    NSString *cli = summaryCLI();
    if (!cli || ![_selected[@"id"] isEqual:key] || ![_handoff[@"id"] isEqual:key] ||
        ![_launchable containsObject:key] || ![_handoff[@"openAI"] boolValue] || ![[NSUUID alloc] initWithUUIDString:key]) {
        [self replySummary:@{@"error":localized(@"此会话无法自动总结，请改用本地摘录。",@"Use local excerpts for this session.")} ticket:ticket];
        return;
    }
    NSTask *task = summaryTask(cli,key);
    if (![task launchAndReturnError:nil]) {
        [self replySummary:@{@"error":localized(@"无法启动 Codex CLI。可以复制指令到原会话。",@"Could not start Codex CLI. Copy the instruction to the original chat.")} ticket:ticket];
        return;
    }
    _summary = task;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0), ^{
        NSData *raw = [[task.standardOutput fileHandleForReading] readDataToEndOfFile];
        [task waitUntilExit];
        Dict *result = summaryResult(raw,task.terminationStatus);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self->_summary != task) return;
            self->_summary = nil;
            [self replySummary:result ticket:ticket];
        });
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 180 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (self->_summary != task) return;
        [self cancelSummary];
        [self replySummary:@{@"error":localized(@"等待已超时。你可以先使用本地摘录。",@"Timed out. Try local excerpts.")} ticket:ticket];
    });
}
- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)msg {
    if (!msg.frameInfo.isMainFrame || ![msg.body isKindOfClass:NSDictionary.class]) return;
    NSString *action = msg.body[@"action"], *key = msg.body[@"id"] ?: @"";
    if ([action isEqual:@"language"]) {
        NSString *mode = msg.body[@"mode"];
        if (![@[@"auto",@"zh",@"en"] containsObject:mode] || [mode isEqual:languageMode()]) return;
        BOOL previous = useEnglish();
        [NSUserDefaults.standardUserDefaults setObject:mode forKey:@"language"];
        [self setupMenu];
        if (previous == useEnglish()) {
            [_web callAsyncJavaScript:@"setLanguageMode(mode)" arguments:@{@"mode":mode}
                inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
            return;
        }
        ++generation;
        _window.title = localized(@"Codex 用量计",@"Codex Meter");
        if (_mini.enabled) { _mini.enabled = NO; _mini.enabled = YES; }
        [self loadPanel:[msg.body[@"stats"] boolValue] restore:key];
        return;
    }
    if ([action isEqual:@"theme"]) {
        [self appearance:msg.body[@"mode"]];
        [NSUserDefaults.standardUserDefaults setObject:_theme forKey:@"theme"];
        return;
    }
    if ([action isEqual:@"showcase"]) {
        [[GalleryReader new] fetch:msg.body[@"slug"] reply:^(Dict *data) {
            [self->_web callAsyncJavaScript:@"window.receiveGallery(data)" arguments:@{@"data":data}
                inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
        }];
        return;
    }
    if ([action isEqual:@"source"]) {
        NSString *slug=msg.body[@"slug"];
        if (validSlug(slug)) [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:
            [galleryBase stringByAppendingFormat:@"/%@",slug]]];
        return;
    }
    if ([action isEqual:@"summarize"]) {
        [self startSummary:key ticket:msg.body[@"ticket"]];
        return;
    }
    if ([action isEqual:@"cancelSummary"]) {
        [self cancelSummary];
        return;
    }
    if ([action isEqual:@"handoff"]) {
        if (![_selected[@"id"] isEqual:key]) return;
        int ticket = generation;
        [_work addOperationWithBlock:^{
            Dict *data=nil;
            try { data=handoff(key); }
            catch (const exception &e) { data=@{@"id":key,@"error":@(e.what())}; }
            dispatch_async(dispatch_get_main_queue(),^{
                if (ticket!=generation) return;
                self->_handoff=data;
                Row *payload = [data mutableCopy];
                payload[@"instruction"] = transferPrompt();
                if (![self->_launchable containsObject:key] || ![data[@"openAI"] boolValue])
                    payload[@"unavailable"] = localized(@"自动总结仅支持未归档的 OpenAI Codex 对话。可复制指令到原会话。",@"AI summaries require an active OpenAI chat.");
                else if (!summaryCLI())
                    payload[@"unavailable"] = localized(@"未找到 Codex CLI。可复制指令到原会话生成总结。",@"Codex CLI missing. Copy the instruction instead.");
                [self->_web callAsyncJavaScript:@"window.receiveHandoff(data)" arguments:@{@"data":payload}
                    inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
            });
        }];
        return;
    }
    if ([action isEqual:@"hermes"]) {
        if (_checkingHermes) return;
        NSNumber *desired = msg.body[@"enabled"];
        if (desired && ![desired isKindOfClass:NSNumber.class]) return;
        _checkingHermes = YES;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0), ^{
            Dict *data = hermesAccess(desired);
            dispatch_async(dispatch_get_main_queue(), ^{
                self->_checkingHermes = NO;
                [self->_web callAsyncJavaScript:@"window.receiveHermes(data)" arguments:@{@"data":data}
                    inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
            });
        });
        return;
    }
    if ([action isEqual:@"setAccess"]) {
        NSString *setting = msg.body[@"key"];
        Row *flags = [accessSettings() mutableCopy];
        if (![setting isKindOfClass:NSString.class] || !flags[setting]) return;
        flags[setting] = @([msg.body[@"enabled"] boolValue]);
        NSUserDefaults *prefs = NSUserDefaults.standardUserDefaults;
        [prefs setObject:flags forKey:@"access"];
        [prefs synchronize];
        [_web callAsyncJavaScript:@"window.receiveAccess(data)" arguments:@{@"data":flags}
            inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
        return;
    }
    if ([action isEqual:@"copyMCP"]) {
        Dict *config = @{@"mcpServers":@{@"codex_meter":@{@"command":NSBundle.mainBundle.executablePath,
            @"args":@[@"--mcp"]}}};
        NSPasteboard *board = NSPasteboard.generalPasteboard;
        [board clearContents];
        [self notify:[board setString:compactJSON(config) forType:NSPasteboardTypeString] ?
            localized(@"已复制 MCP 配置（JSON）",@"MCP configuration copied (JSON)") : localized(@"复制失败",@"Copy failed")];
        return;
    }
    if ([action isEqual:@"copyQuotaCommand"]) {
        if (![accessSettings()[@"cli"] boolValue]) return;
        NSString *path = [NSBundle.mainBundle.executablePath stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"];
        NSString *command = [NSString stringWithFormat:@"'%@' --quota",path];
        NSPasteboard *board = NSPasteboard.generalPasteboard;
        [board clearContents];
        [self notify:[board setString:command forType:NSPasteboardTypeString] ? localized(@"已复制额度查询命令",@"Quota command copied") : localized(@"复制失败",@"Copy failed")];
        return;
    }
    if ([action isEqual:@"exportQuota"] || [action isEqual:@"exportUsage"]) {
        [self saveJSON:[action isEqual:@"exportUsage"]];
        return;
    }
    if ([action isEqual:@"copy"] || [action isEqual:@"draft"]) {
        NSString *text=msg.body[@"text"];
        if (![text isKindOfClass:NSString.class]) return;
        BOOL ok=NO;
        NSString *feedback;
        if ([action isEqual:@"copy"]) {
            NSPasteboard *board=NSPasteboard.generalPasteboard;
            [board clearContents];
            ok=[board setString:text forType:NSPasteboardTypeString];
            feedback=ok?localized(@"已复制",@"Copied"):localized(@"复制失败，可选中文字手动拷贝",@"Copy failed. Select and copy manually.");
        } else {
            NSString *path=([_handoff[@"id"] isEqual:key] && [msg.body[@"usePath"] boolValue])?_handoff[@"path"]:nil;
            NSURL *url=draftURL(text,path);
            NSURL *app=[NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:url];
            if (app && [[NSBundle bundleWithURL:app].bundleIdentifier isEqual:@"com.openai.codex"])
                ok=[NSWorkspace.sharedWorkspace openURL:url];
            feedback=ok?localized(@"已打开新对话，未发送",@"Opened draft without sending"):localized(@"未找到可用的 Codex 客户端，请复制后手动粘贴",@"No compatible Codex client. Copy the draft manually.");
        }
        [self notify:feedback];
        return;
    }
    if ([action isEqual:@"sidebar"]) {
        BOOL hidden = [msg.body[@"hidden"] boolValue];
        NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
        if (hidden == [defaults boolForKey:@"hideSessions"]) return;
        [defaults setBool:hidden forKey:@"hideSessions"];
        _window.contentMinSize = NSMakeSize(360+(hidden ? 0 : sidebarWidth),460);
        if (!(_window.styleMask & NSWindowStyleMaskFullScreen)) {
            NSRect frame = _window.frame;
            NSRect bounds = _window.screen.visibleFrame;
            CGFloat newWidth = MIN(NSWidth(bounds), NSWidth(frame)+(hidden ? -sidebarWidth : sidebarWidth));
            frame.origin.x = MAX(NSMinX(bounds), NSMaxX(frame)-newWidth);
            frame.size.width = newWidth;
            [_window setFrame:frame display:YES];
        }
        return;
    }
    if ([action isEqual:@"mini"]) {
        [self toggleMini:nil];
        return;
    }
    if ([action isEqual:@"fiveHourDisplay"]) {
        NSString *mode = msg.body[@"mode"];
        if ([@[@"auto",@"show",@"hide"] containsObject:mode]) {
            [NSUserDefaults.standardUserDefaults setObject:mode forKey:@"fiveHourDisplay"];
            [self refresh:nil];
        }
        return;
    }
    if ([action isEqual:@"calibrate"]) {
        [NSUserDefaults.standardUserDefaults setBool:![msg.body[@"enabled"] boolValue] forKey:@"disableCalibration"];
        [self refresh:nil];
        return;
    }
    if ([action isEqual:@"history"]) {
        [NSUserDefaults.standardUserDefaults setBool:![msg.body[@"enabled"] boolValue] forKey:@"pauseHistory"];
        [self refresh:nil];
        return;
    }
    if ([action isEqual:@"organizer"]) {
        Dict *organizer = msg.body[@"value"];
        if ([organizer isKindOfClass:NSDictionary.class])
            [NSUserDefaults.standardUserDefaults setObject:organizer forKey:@"organizer"];
        return;
    }
    if ([action isEqual:@"openThread"]) {
        if (![_launchable containsObject:key] || ![[NSUUID alloc] initWithUUIDString:key]) {
            [self notify:localized(@"会话不可用，请刷新后重试",@"Session unavailable. Refresh and retry.")];
            return;
        }
        NSURL *url = [NSURL URLWithString:[@"codex://threads/" stringByAppendingString:key]];
        NSURL *app = [NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:url];
        if (!app || ![[NSBundle bundleWithURL:app].bundleIdentifier isEqual:@"com.openai.codex"] ||
            ![NSWorkspace.sharedWorkspace openURL:url])
            [self notify:localized(@"未找到可以打开此会话的 Codex 客户端",@"No Codex client can open this session.")];
        return;
    }
    if ([action isEqual:@"channel"]) {
        NSString *value = msg.body[@"value"];
        if ([@[@"all",@"desktop",@"cli"] containsObject:value])
            [NSUserDefaults.standardUserDefaults setObject:value forKey:@"meterChannel"];
        return;
    }
    if ([action isEqual:@"preferences"]) {
        NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
        [defaults setObject:msg.body[@"stars"] forKey:@"favorites"];
        [defaults setObject:key forKey:@"lastSession"];
        return;
    }
    if ([action isEqual:@"export"]) {
        if ([_selected[@"id"] isEqual:key]) [self save:nil];
        return;
    }
    BOOL refresh = [action isEqual:@"refresh"];
    if (!refresh && ![action isEqual:@"detail"]) return;
    [self cancelSummary];
    _selected = _result = _handoff = nil;
    int request = ++generation;
    [_work cancelAllOperations];
    [_work addOperationWithBlock:^{
        @autoreleasepool {
            try {
                if (refresh) {
                    [self->_sessions removeAllObjects];
                    [self->_paths removeAllObjects];
                    NSUserDefaults *prefs = NSUserDefaults.standardUserDefaults;
                    self->_estimates = [prefs boolForKey:@"disableCalibration"] ? nil : [NSMutableDictionary dictionary];
                    Row *data = [overview(self->_paths,Scope::Panel,true,self->_estimates) mutableCopy];
                    data[@"calibrate"] = @(self->_estimates != nil);
                    data[@"language"] = languageMode();
                    data[@"fiveHourDisplay"] = [prefs stringForKey:@"fiveHourDisplay"] ?: @"auto";
                    data[@"mini"] = @([prefs boolForKey:@"menuBarEnabled"]);
                    data[@"channel"] = [prefs stringForKey:@"meterChannel"] ?: @"desktop";
                    data[@"organizer"] = [prefs dictionaryForKey:@"organizer"] ?: @{};
                    data[@"access"] = accessSettings();
                    data[@"hasHermes"] = @([NSFileManager.defaultManager isExecutableFileAtPath:hermesPath()]);
                    data[@"theme"] = [prefs stringForKey:@"theme"] ?: @"auto";
                    data[@"collapsed"] = @([prefs boolForKey:@"hideSessions"]);
                    data[@"stars"] = [prefs arrayForKey:@"favorites"] ?: @[];
                    data[@"selected"] = [prefs stringForKey:@"lastSession"] ?: @"";
                    for (Dict *session in data[@"sessions"]) self->_sessions[session[@"id"]] = session;
                    [self deliver:@"receiveOverview" data:data generation:request session:nil];
                } else {
                    Dict *session = self->_sessions[key];
                    if (!session) throw runtime_error(useEnglish() ? "Session not indexed. Refresh." : "索引里没有这个会话，请刷新。");
                    Dict *data = details(session, self->_paths[key], request);
                    Dict *estimates = self->_estimates[key];
                    if (estimates) for (Row *t in data[@"turns"]) {
                        Dict *extra = estimates[t[@"id"]];
                        if (extra) [t addEntriesFromDictionary:extra];
                    }
                    if (data) [self deliver:@"receiveDetail" data:data generation:request session:session];
                }
            } catch (const exception &e) {
                [self deliver:@"receiveError" data:@{@"id":key,@"message":@(e.what())} generation:request session:nil];
            }
        }
    }];
}
@end

// A terminal check reports only counts. It never prints user text or paths.
static int check(NSString *key) {
    try {
        Row *paths = [NSMutableDictionary dictionary];
        Dict *result = overview(paths);
        NSArray *sessions = result[@"sessions"];
        printf("sessions=%lu indexed=%lld\n",(unsigned long)sessions.count,[result[@"total"] longLongValue]);
        Dict *q = result[@"quota"];
        if (q[@"used"]) printf("weekly=%g%% windows=%lu month_equivalent=%.2f%%\n",
            [q[@"used"] doubleValue],(unsigned long)[q[@"periods"] count],[q[@"monthly"] doubleValue]);
        if (!key) return 0;
        for (Dict *s in sessions) {
            if (![s[@"id"] isEqual:key]) continue;
            Dict *info = details(s, paths[key], 0);
            long long sum = 0;
            int count=0, completed=0, labeled=0, modes=0, weekly=0, deltas=0;
            for (Dict *r in info[@"turns"]) {
                if ([r[@"model"] length] && [r[@"effort"] length]) modes++;
                if (r[@"last"]) weekly++;
                if (r[@"change"]) deltas++;
                if ([r[@"prompt"] length]) labeled++;
                if (r[@"total"] == missing()) continue;
                sum += [r[@"total"] longLongValue]; count++;
                if ([r[@"status"] isEqual:@"completed"]) completed++;
            }
            printf("model_and_effort=%d weekly_samples=%d comparable_pairs=%d\n",modes,weekly,deltas);
            printf("turns=%lu counted=%d completed_counted=%d prompts=%d sum=%lld index=%lld csv_rows=%lu\n",
                (unsigned long)[info[@"turns"] count],count,completed,labeled,sum,[s[@"total"] longLongValue],
                (unsigned long)[csv(s,info) componentsSeparatedByString:@"\r\n"].count-2);
            return 0;
        }
        return 2;
    } catch (const exception &e) { fprintf(stderr,"%s\n",e.what()); return 1; }
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc > 1 && strcmp(argv[1],"--mcp")==0) return argc == 2 ? serveMCP() : 2;
        if (argc > 1 && (strcmp(argv[1],"--quota")==0 || strcmp(argv[1],"--usage")==0 ||
                strcmp(argv[1],"--check")==0) && ![accessSettings()[@"cli"] boolValue]) {
            fprintf(stderr,"已关闭 CLI 查询，可在统计页重新启用。\n");
            return 1;
        }
        if (argc > 1 && strcmp(argv[1],"--check")==0) return check(argc>2 ? @(argv[2]) : nil);
        if (argc > 1 && (strcmp(argv[1],"--quota")==0 || strcmp(argv[1],"--usage")==0)) {
            if (argc != 2) { fprintf(stderr,"用法：Meter --quota | --usage\n"); return 2; }
            return printReport(strcmp(argv[1],"--usage")==0);
        }
        if (argc > 1 && strcmp(argv[1],"--help")==0) {
            puts("Meter --mcp    通过标准输入输出提供已启用的只读 MCP 工具\n"
                 "Meter --quota  查询本地账户额度快照 (JSON)\n"
                 "Meter --usage  附加本机用量汇总与本月折算 (JSON)\n"
                 "Meter --check  检查本机索引");
            return 0;
        }
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        Meter *delegate = [Meter new];
        NSApp.delegate = delegate;
        [NSApp run];
    }
    return 0;
}
