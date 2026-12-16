// A stdio child, started by an MCP client. No event loop, listener or polling.
// Preferences belong to the GUI and are checked again on every tools/call.
static NSArray<NSString *> *toolNames() {
    return @[@"get_quota", @"get_usage", @"get_session_usage", @"get_usage_trend",
             @"get_model_stats", @"get_suggestions"];
}

static Dict *accessSettings() {
    NSUserDefaults *prefs = NSUserDefaults.standardUserDefaults;
    [prefs synchronize];
    Dict *stored = [prefs dictionaryForKey:@"access"];
    Row *flags = [@{@"mcp":@NO, @"cli":@YES, @"json":@YES, @"csv":@YES} mutableCopy];
    for (NSString *name in toolNames()) flags[name] = @([name isEqual:@"get_quota"]);
    for (NSString *name in flags.allKeys)
        if ([stored[name] isKindOfClass:NSNumber.class]) flags[name] = @([stored[name] boolValue]);
    return flags;
}

static bool usesSession(NSString *name) {
    return [name isEqual:@"get_session_usage"] || [name isEqual:@"get_usage_trend"] ||
           [name isEqual:@"get_suggestions"];
}

static NSArray *availableTools(Dict *access) {
    if (![access[@"mcp"] boolValue]) return @[];
    Dict *descriptions = @{
        @"get_quota":@"Codex subscription usage, remaining % and reset times. Local snapshot.",
        @"get_usage":@"All local Codex sessions and total tokens.",
        @"get_session_usage":@"Session token total and latest turn, default latest interactive session.",
        @"get_usage_trend":@"Token usage of up to six recent turns, default latest interactive session.",
        @"get_model_stats":@"Top local Codex models by session-index tokens.",
        @"get_suggestions":@"Local context-saving tips, default latest interactive session."};
    NSMutableArray *list = [NSMutableArray array];
    for (NSString *name in toolNames()) {
        if (![access[name] boolValue]) continue;
        Dict *properties = usesSession(name) ? @{@"session_id":@{@"type":@"string",@"minLength":@1}} : @{};
        [list addObject:@{@"name":name, @"description":descriptions[name],
            @"inputSchema":@{@"type":@"object",@"properties":properties,@"additionalProperties":@NO},
            @"annotations":@{@"readOnlyHint":@YES,@"openWorldHint":@NO}}];
    }
    return list;
}

static Dict *tipsJSON(NSArray<Dict *> *turns) {
    NSMutableArray *tips = [NSMutableArray array];
    Row *out = [@{@"sampled_turns":@(turns.count),@"tips":tips} mutableCopy];
    if (!turns.count) { [tips addObject:localized(@"缺少近期记录。",@"No recent records.")]; return out; }
    long long runInput = 0, cached = 0, input = 0;
    int run = 0, failures = 0;
    bool repeat = false;
    for (Dict *t in turns) {
        if ([t[@"status"] isEqual:@"failed"] || [t[@"status"] isEqual:@"interrupted"]) failures++;
        if (![t[@"input"] isKindOfClass:NSNumber.class]) { run = 0; runInput = 0; continue; }
        long long n = [t[@"input"] longLongValue];
        if ([t[@"hasUser"] boolValue]) { run = 0; runInput = 0; }
        else { runInput += n; if (++run >= 2 && runInput >= 100000) repeat = true; }
        if ([t[@"cached"] isKindOfClass:NSNumber.class]) { input += n; cached += [t[@"cached"] longLongValue]; }
    }
    for (Dict *t in turns.reverseObjectEnumerator) {
        double last = [t[@"lastInput"] doubleValue], window = [t[@"window"] doubleValue];
        if (last <= 0) continue;
        if (window > 0) out[@"context_percent_estimate"] = @(lround(last*100/window));
        if (window > 0 ? last/window >= .70 : last >= 100000)
            [tips addObject:localized(@"上下文较长，可在阶段结束后用精简交接稿新开对话。",@"Consider a handoff after this phase.")];
        break;
    }
    if (repeat) [tips addObject:localized(@"连续多轮未记录新需求且输入较多，检查是否重复执行。",@"Check for repeated work without new requests.")];
    if (failures >= 2) [tips addObject:localized(@"多次中断或失败，先定位报错再重试。",@"Check the first error before retrying.")];
    if (input && cached > .8*input) [tips addObject:localized(@"缓存复用率较高，同一任务可保留当前对话。",@"High cache reuse. Continue related work here.")];
    if (!tips.count) [tips addObject:localized(@"暂未发现明显的重复消耗信号。",@"No clear repeated usage.")];
    return out;
}

static Dict *sessionJSON(NSString *name, NSString *key) {
    Dict *session;
    NSString *path;
    {
        Query q(@"state_5.sqlite", key ?
            "SELECT id,tokens_used,rollout_path FROM threads WHERE id=?" :
            "SELECT id,tokens_used,rollout_path FROM threads WHERE archived=0 AND source NOT IN ('exec','cli') AND coalesce(originator,'') NOT LIKE 'codex_cli%' AND coalesce(originator,'')!='codex_exec' "
            "AND source NOT LIKE '%subagent%' ORDER BY updated_at DESC LIMIT 1",key);
        if (!q.next()) throw runtime_error(useEnglish() ? "Local session not found." : "没有找到对应的本机会话。");
        session = @{@"id":q.str(0), @"total":@(q.num(1))};
        path = q.str(2);
    }
    NSArray *turns = details(session,path,0,true)[@"turns"];
    if ([name isEqual:@"get_suggestions"]) return tipsJSON(turns);
    NSMutableArray *samples = [NSMutableArray array];
    for (Dict *t in turns) {
        [samples addObject:@{@"started_at":utcTime(t[@"start"]), @"status":t[@"status"],
            @"tokens":t[@"total"], @"estimated":@([t[@"basis"] isEqual:localized(@"累计差值",@"counter difference")])}];
    }
    if ([name isEqual:@"get_usage_trend"]) return @{@"turns":samples};
    return @{@"total_tokens":session[@"total"], @"latest_turn":samples.lastObject ?: missing()};
}

static Dict *callMeterTool(NSString *name, Dict *args) {
    if ([name isEqual:@"get_quota"]) {
        Dict *summary = overview([NSMutableDictionary dictionary],Scope::Quota);
        Dict *q = reportJSON(summary,false,NSDate.date.timeIntervalSince1970);
        return @{@"plan":q[@"plan"],@"plan_name":q[@"plan_name"],@"observed_at":q[@"observed_at"],@"weekly":q[@"weekly"],@"five_hour":q[@"five_hour"]};
    }
    if ([name isEqual:@"get_usage"]) {
        Query q(@"state_5.sqlite","SELECT source,originator,count(*),sum(tokens_used) FROM threads GROUP BY source,originator");
        Row *bins = [NSMutableDictionary dictionary];
        long long count = 0, total = 0;
        while (q.next()) {
            NSString *channel = meterChannel(q.str(0),q.str(1));
            Dict *bin = bins[channel];
            bins[channel] = @{@"sessions":@([bin[@"sessions"] longLongValue]+q.num(2)),
                              @"tokens":@([bin[@"tokens"] longLongValue]+q.num(3))};
            count += q.num(2);
            total += q.num(3);
        }
        return @{@"sessions":@(count), @"total_tokens":@(total), @"by_channel":bins};
    }
    if ([name isEqual:@"get_model_stats"]) {
        Query q(@"state_5.sqlite","SELECT coalesce(nullif(model,''),'unknown'),count(*),sum(tokens_used) "
                                  "FROM threads GROUP BY 1 ORDER BY 3 DESC LIMIT 8");
        NSMutableArray *groups = [NSMutableArray array];
        while (q.next()) [groups addObject:@{@"model":q.str(0),@"sessions":@(q.num(1)),@"tokens":@(q.num(2))}];
        return @{@"top_session_models":groups};
    }
    return sessionJSON(name,args[@"session_id"]);
}

static NSString *compactJSON(id obj) {
    NSData *bytes = [NSJSONSerialization dataWithJSONObject:obj options:0 error:nil];
    return [[NSString alloc] initWithData:bytes encoding:NSUTF8StringEncoding];
}

// Support the per-request 2026 protocol and clients using the initialize handshake.
static Dict *mcpResponse(Dict *request) {
    id token = request[@"id"];
    NSString *method = request[@"method"];
    auto error = [&](int code, NSString *message, Dict *info = nil) -> Dict * {
        Row *body = [@{@"code":@(code),@"message":message} mutableCopy];
        if (info) body[@"data"] = info;
        return @{@"jsonrpc":@"2.0", @"id":token ?: missing(), @"error":body};
    };
    if (!request) return error(-32700,@"Parse error");
    if (![request[@"jsonrpc"] isEqual:@"2.0"] || ![method isKindOfClass:NSString.class])
        return error(-32600,@"Invalid request");
    if (!token) return nil; // notifications have no JSON-RPC reply
    Dict *params = request[@"params"] ?: @{};
    if (![params isKindOfClass:NSDictionary.class]) return error(-32602,@"Invalid params");
    Dict *meta = params[@"_meta"];
    if (meta && ![meta isKindOfClass:NSDictionary.class]) return error(-32602,@"Invalid metadata");
    NSString *version = meta[@"io.modelcontextprotocol/protocolVersion"];
    NSString *modern = @"2026-07-28";
    if (version && ![version isEqual:modern])
        return error(-32022,@"Unsupported protocol version",@{@"requested":version,@"supported":@[modern]});
    Dict *server = @{@"name":@"codex-meter", @"version":NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"] ?: @"1.5"};
    Row *result = [NSMutableDictionary dictionary];
    if (version || [method isEqual:@"server/discover"]) {
        result[@"_meta"] = @{@"io.modelcontextprotocol/serverInfo":server};
        result[@"resultType"] = @"complete";
        if ([method isEqual:@"server/discover"] || [method isEqual:@"tools/list"]) {
            result[@"ttlMs"] = @0;
            result[@"cacheScope"] = @"private";
        }
    }
    if ([method isEqual:@"server/discover"]) {
        result[@"supportedVersions"] = @[modern];
        result[@"capabilities"] = @{@"tools":@{}};
    } else if ([method isEqual:@"initialize"]) {
        NSArray *versions = @[@"2025-11-25",@"2025-06-18",@"2025-03-26",@"2024-11-05"];
        NSString *wanted = params[@"protocolVersion"];
        result[@"protocolVersion"] = [versions containsObject:wanted] ? wanted : versions.firstObject;
        result[@"serverInfo"] = server;
        result[@"capabilities"] = @{@"tools":@{@"listChanged":@NO}};
    } else if ([method isEqual:@"tools/list"]) {
        result[@"tools"] = availableTools(accessSettings());
    } else if ([method isEqual:@"tools/call"]) {
        NSString *name = params[@"name"];
        Dict *args = params[@"arguments"] ?: @{};
        Dict *access = accessSettings();
        if (![access[@"mcp"] boolValue] || ![toolNames() containsObject:name] || ![access[name] boolValue])
            return error(-32602,@"Unknown or disabled tool");
        if (![args isKindOfClass:NSDictionary.class] || (args.count &&
            (!usesSession(name) || args.count != 1 || ![args[@"session_id"] isKindOfClass:NSString.class] ||
             ![args[@"session_id"] length]))) return error(-32602,@"Invalid tool arguments");
        try {
            Dict *data = callMeterTool(name,args);
            result[@"structuredContent"] = data;
            result[@"content"] = @[@{@"type":@"text", @"text":compactJSON(data)}];
        } catch (const exception &e) {
            result[@"isError"] = @YES;
            result[@"content"] = @[@{@"type":@"text", @"text":@(e.what())}];
        }
    } else if (![method isEqual:@"ping"]) {
        return error(-32601,@"Method not found");
    }
    return @{@"jsonrpc":@"2.0", @"id":token, @"result":result};
}

static int serveMCP() {
    char *line = nullptr;
    size_t capacity = 0;
    ssize_t size;
    while ((size = getline(&line,&capacity,stdin)) > 0) @autoreleasepool {
        NSData *bytes = [NSData dataWithBytesNoCopy:line length:size freeWhenDone:NO];
        id message = [NSJSONSerialization JSONObjectWithData:bytes options:0 error:nil];
        Dict *reply = mcpResponse(!message || [message isKindOfClass:NSDictionary.class] ? message : @{});
        if (!reply) continue;
        puts(compactJSON(reply).UTF8String);
        fflush(stdout);
    }
    free(line);
    return ferror(stdin) ? 1 : 0;
}
