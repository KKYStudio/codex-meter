#pragma once

// The web view can request a summary of the selected UUID, never supply CLI
// options, a command, a directory, or an arbitrary model instruction.
static NSString *transferPrompt() {
    if (useEnglish()) return @"Write a short handoff for the next session. Summarize only. Do not run tasks or tools. "
        @"Include the latest goal and constraints, decisions and reasons, changes and paths, checks, unknowns, blockers and next step. "
        @"Honor the latest corrections. Do not guess. Return only the handoff in under 250 words. Exclude secrets, private data, internal prompts, reasoning traces and long logs.";
    return
    @"请为接手这个项目的新会话写一份简短交接稿。只总结已有上下文，不执行旧任务，不调用工具。\n"
    @"写清用户最新目标和约束、关键决定及原因、已完成的改动和相关路径、已验证与未验证的事项、阻碍和最合适的下一步。"
    @"以用户最近的修正为准，缺失的信息请标明，别推测。\n"
    @"只输出交接正文，尽量在 500 个汉字以内。不要包含凭据、隐私信息、内部提示、推理过程或大段日志。";
}

static NSString *summaryCLI() {
    for (NSString *path in @[@"/Applications/ChatGPT.app/Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS/codex",
                            @"/Applications/Codex.app/Contents/Resources/codex",
                            @"/opt/homebrew/bin/codex", @"/usr/local/bin/codex"])
        if ([NSFileManager.defaultManager isExecutableFileAtPath:path]) return path;
    return nil;
}
static NSTask *summaryTask(NSString *cli, NSString *key) {
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:cli];
    task.currentDirectoryURL = NSBundle.mainBundle.resourceURL;
    task.environment = @{@"HOME":NSHomeDirectory(), @"CODEX_HOME":root(),
        @"PATH":@"/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin",
        @"TMPDIR":NSTemporaryDirectory(), @"LANG":@"en_US.UTF-8"};
    task.arguments = @[@"exec", @"--ephemeral", @"--json", @"--sandbox", @"read-only",
        @"--skip-git-repo-check", @"--ignore-user-config",
        @"--disable", @"shell_tool", @"--disable", @"apps", @"--disable", @"plugins",
        @"--disable", @"hooks", @"--disable", @"multi_agent",
        @"-c", @"web_search=\"disabled\"", @"-c", @"project_doc_max_bytes=0",
        @"-c", @"model_reasoning_effort=\"low\"", @"fork", key, transferPrompt()];
    task.standardInput = task.standardError = NSFileHandle.fileHandleWithNullDevice;
    task.standardOutput = [NSPipe pipe];
    return task;
}

// Only accept a complete turn. Never forward CLI diagnostics, tool output, or
// intermediate commentary to the editor or to the new conversation.
static Dict *summaryResult(NSData *raw, int status) {
    NSString *answer = nil;
    BOOL complete = NO;
    NSString *lines = [[NSString alloc] initWithData:raw encoding:NSUTF8StringEncoding];
    for (NSString *line in [lines componentsSeparatedByString:@"\n"]) {
        if (!line.length) continue;
        Dict *event = [NSJSONSerialization JSONObjectWithData:[line dataUsingEncoding:NSUTF8StringEncoding] options:0 error:nil];
        if (![event isKindOfClass:NSDictionary.class]) continue;
        if ([event[@"type"] isEqual:@"item.completed"]) {
            Dict *item = event[@"item"];
            if ([item[@"type"] isEqual:@"agent_message"] &&
                (!item[@"phase"] || item[@"phase"]==NSNull.null || [item[@"phase"] isEqual:@"final_answer"]) &&
                [item[@"text"] isKindOfClass:NSString.class])
                answer = [item[@"text"] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        } else if ([event[@"type"] isEqual:@"turn.completed"]) {
            complete = YES;
        }
    }
    if (status != 0 || !complete || !answer.length)
        return @{@"error":localized(@"未收到完整交接稿。请检查 Codex CLI 版本、登录和网络，或改用本地摘录。",@"Incomplete draft. Check Codex CLI or try local excerpts.")};
    // Some CLI versions include the parent's usage in turn.completed on a fork.
    // Its count cannot be attributed to this summary.
    return @{@"answer":answer};
}
