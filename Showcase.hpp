#import <Foundation/Foundation.h>

// Public pages only. No local data is passed into this loader.
static NSString *const galleryBase = @"https://developers.openai.com/showcase";
static bool validSlug(NSString *slug) {
    return [slug isKindOfClass:NSString.class] &&
        [slug rangeOfString:@"^[a-z0-9][a-z0-9-]{0,95}$" options:NSRegularExpressionSearch].location==0;
}
static NSString *galleryText(NSString *text) {
    for (NSArray *pair in @[@[@"&quot;",@"\""],@[@"&#39;",@"'"],@[@"&apos;",@"'"],@[@"&amp;",@"&"]])
        text=[text stringByReplacingOccurrencesOfString:pair[0] withString:pair[1]];
    return text;
}
static NSArray *galleryCatalog(NSString *html) {
    NSMutableArray *items=[NSMutableArray array];
    NSMutableSet *seen=[NSMutableSet set];
    NSRegularExpression *links=[NSRegularExpression regularExpressionWithPattern:
        @"<a\\s+[^>]*href=\"/showcase/([a-z0-9-]+)\"[^>]*data-showcase-build-link=\"true\"[^>]*aria-label=\"([^\"<>]+)\""
        options:0 error:nil];
    for (NSTextCheckingResult *match in [links matchesInString:html options:0 range:NSMakeRange(0,html.length)]) {
        NSString *slug=[html substringWithRange:[match rangeAtIndex:1]];
        if (!validSlug(slug) || [seen containsObject:slug]) continue;
        NSString *label=galleryText([html substringWithRange:[match rangeAtIndex:2]]);
        NSString *name=[label componentsSeparatedByString:@", see how"].firstObject;
        [seen addObject:slug];
        [items addObject:@{@"slug":slug,@"name":name}];
    }
    return items;
}
static NSString *galleryStarter(NSString *html) {
    // Use the public "Try in Codex" link as plain text, never as a URL to open.
    NSRegularExpression *re=[NSRegularExpression regularExpressionWithPattern:
        @"href=\"https://chatgpt\\.com/codex/deeplink\\?([^\"<>]+)\"" options:0 error:nil];
    NSTextCheckingResult *m=[re firstMatchInString:html options:0 range:NSMakeRange(0,html.length)];
    if (!m) return nil;
    NSString *query=galleryText([html substringWithRange:[m rangeAtIndex:1]]);
    NSURLComponents *parts=[NSURLComponents componentsWithString:
        [@"https://chatgpt.com/?" stringByAppendingString:[query stringByReplacingOccurrencesOfString:@"+" withString:@"%20"]]];
    for (NSURLQueryItem *v in parts.queryItems)
        if ([v.name isEqual:@"prompt"] && v.value.length) return v.value;
    return nil;
}

@interface GalleryReader : NSObject <NSURLSessionTaskDelegate>
@end
@implementation GalleryReader
- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)task willPerformHTTPRedirection:(NSHTTPURLResponse *)r
        newRequest:(NSURLRequest *)req completionHandler:(void (^)(NSURLRequest *))callback {
    callback(nil);
}
- (void)fetch:(NSString *)slug reply:(void (^)(Dict *))reply {
    if (slug.length && !validSlug(slug)) return;
    NSString *address=slug.length?[galleryBase stringByAppendingFormat:@"/%@",slug]:galleryBase;
    NSURLSessionConfiguration *config=NSURLSessionConfiguration.ephemeralSessionConfiguration;
    config.HTTPCookieStorage=nil;
    config.URLCache=nil;
    config.URLCredentialStorage=nil;
    config.timeoutIntervalForResource=15;
    NSURLSession *s=[NSURLSession sessionWithConfiguration:config delegate:self delegateQueue:nil];
    NSMutableURLRequest *req=[NSMutableURLRequest requestWithURL:[NSURL URLWithString:address]];
    [req setValue:@"CodexMeter/1.3 Showcase reader" forHTTPHeaderField:@"User-Agent"];
    NSURLSessionDataTask *task=[s dataTaskWithRequest:req completionHandler:^(NSData *data,NSURLResponse *res,NSError *err){
        NSString *html=nil;
        if (!err && [(NSHTTPURLResponse *)res statusCode]==200)
            html=[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
        Row *result=[@{@"slug":slug} mutableCopy];
        if (html.length && slug.length) {
            NSString *prompt=galleryStarter(html);
            if (prompt) result[@"prompt"]=prompt;
        } else if (html.length) {
            NSArray *items=galleryCatalog(html);
            if (items.count) result[@"items"]=items;
        }
        if (result.count==1) result[@"error"]=err?localized(@"未能连接官方展厅，请稍后再试。",@"Could not connect to Showcase. Try later."):localized(@"暂时没有可读取的起始提示词或列表，可查看官方页面。",@"No prompts available. The public page may have changed.");
        dispatch_async(dispatch_get_main_queue(),^{ reply(result); });
    }];
    [task resume];
    [s finishTasksAndInvalidate];
}
@end
