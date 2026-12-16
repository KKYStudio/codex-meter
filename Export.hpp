// Machine output is built from an allowlist. Never serialize panel state,
// local paths, account identifiers, thread IDs, prompts or thread titles.
static id utcTime(NSNumber *stamp) {
    if (!stamp) return missing();
    static NSISO8601DateFormatter *iso = [NSISO8601DateFormatter new];
    return [iso stringFromDate:[NSDate dateWithTimeIntervalSince1970:stamp.doubleValue]];
}

static id windowJSON(Dict *reading, int minutes, double now) {
    if (!reading[@"used"]) return missing();
    double reset = [reading[@"reset"] doubleValue], used = [reading[@"used"] doubleValue];
    bool expired = reset <= now;
    return @{@"window_minutes":@(minutes), @"status":expired ? @"expired" : @"available",
             @"used_percent":expired ? missing() : (id)reading[@"used"],
             @"remaining_percent":expired ? missing() : (id)@(max(0.,100.-used)),
             @"resets_at":utcTime(reading[@"reset"])};
}

static Dict *groupTotals(NSArray *sessions, NSString *field) {
    Row *bins = [NSMutableDictionary dictionary];
    for (Dict *s in sessions) {
        NSString *key = [s[field] length] ? s[field] : @"unknown";
        Row *bin = bins[key];
        if (!bin) bins[key] = bin = [NSMutableDictionary dictionary];
        bin[@"sessions"] = @([bin[@"sessions"] intValue] + 1);
        bin[@"tokens"] = @([bin[@"tokens"] longLongValue] + [s[@"total"] longLongValue]);
    }
    return bins;
}

static Dict *reportJSON(Dict *summary, bool full, double now) {
    Dict *q = summary[@"quota"];
    Row *out = [@{@"schema_version":@1, @"provider":@"codex", @"source":@"local_snapshot",
        @"queried_at":utcTime(@(now)), @"observed_at":utcTime(q[@"at"]),
        @"age_seconds":q[@"at"] ? (id)@(max(0LL,(long long)(now-[q[@"at"] doubleValue]))) : missing(),
        @"plan":[q[@"plan"] length] ? q[@"plan"] : missing(),
        @"plan_name":[q[@"planName"] length] ? q[@"planName"] : missing(),
        @"weekly":windowJSON(q,10080,now), @"five_hour":windowJSON(q[@"five"],300,now)} mutableCopy];
    if (full) {
        NSArray *sessions = summary[@"sessions"];
        out[@"local_usage"] = @{@"total_tokens":summary[@"total"], @"sessions":@(sessions.count),
            @"by_channel":groupTotals(sessions,@"channel"),
            @"by_session_kind":groupTotals(sessions,@"kind"), @"by_session_model":groupTotals(sessions,@"model")};
        NSMutableArray *periods = [NSMutableArray array];
        for (Dict *p in q[@"periods"]) {
            [periods addObject:@{@"from":utcTime(p[@"start"]), @"observed_at":utcTime(p[@"at"]),
                                 @"weekly_percentage_points":p[@"points"]}];
        }
        out[@"month_estimate"] = q[@"monthly"] ? (id)@{@"equivalent_percent":q[@"monthly"],
            @"days_in_month":q[@"days"], @"since":utcTime(q[@"since"]), @"periods":periods} : missing();
    }
    return out;
}

static NSData *exportData(bool full, bool pretty) {
    Dict *result = overview([NSMutableDictionary dictionary],full ? Scope::Usage : Scope::Quota);
    Dict *report = reportJSON(result,full,NSDate.date.timeIntervalSince1970);
    NSData *data = [NSJSONSerialization dataWithJSONObject:report options:NSJSONWritingSortedKeys |
        (pretty ? NSJSONWritingPrettyPrinted : 0) error:nil];
    if (!data) throw runtime_error(useEnglish() ? "Cannot generate usage JSON." : "无法生成用量 JSON。");
    return data;
}

static int printReport(bool full) {
    try {
        NSData *data = exportData(full,false);
        if (fwrite(data.bytes,1,data.length,stdout) != data.length || putchar('\n') == EOF) return 1;
        return 0;
    } catch (const exception &e) {
        fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
