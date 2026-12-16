#pragma once
#import <Foundation/Foundation.h>

static NSString *languageMode() {
    return [NSUserDefaults.standardUserDefaults stringForKey:@"language"] ?: @"auto";
}
static bool useEnglish() {
    NSString *mode = languageMode();
    if ([mode isEqual:@"auto"]) return ![NSLocale.preferredLanguages.firstObject hasPrefix:@"zh"];
    return [mode isEqual:@"en"];
}
static NSString *localized(NSString *zh, NSString *en) {
    return useEnglish() ? en : zh;
}
