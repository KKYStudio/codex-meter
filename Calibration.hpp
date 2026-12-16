#pragma once

// Relative cost proxy only. The included weekly allowance has no published
// fixed token conversion. Standard speed reference, checked 2026-12-16:
// https://help.openai.com/en/articles/12642688
struct Workload {
    long long tokens = 0;
    double weight = 0;
    void add(Workload other) { tokens += other.tokens; weight += other.weight; }
};

static Workload measuredWork(Dict *record) {
    struct Rate { NSString *__unsafe_unretained model; double input, cached, output; };
    static const Rate rates[] = {
        {@"gpt-6.3-astra",200,10,1000}, {@"gpt-6.2-astra",200,10,1000},
        {@"gpt-6.2-sol",50,2.5,250}, {@"gpt-6.1-sol",50,2.5,250}, {@"gpt-6.1-terra",25,1.25,125},
        {@"gpt-6-astra",250,25,1250}, {@"gpt-6-sol",50,5,250}, {@"gpt-6-luna",2.5,.25,12.5},
        {@"gpt-5.6-sol",125,12.5,750}, {@"gpt-5.6-terra",50,5,300}, {@"gpt-5.6-luna",5,.5,30},
        {@"gpt-5.3-codex",43.75,4.375,350}, {@"gpt-5.2",43.75,4.375,350}
    };
    Dict *u = record[@"turn_token_usage"];
    if (![u isKindOfClass:NSDictionary.class]) return {};
    for (NSString *field in @[@"input_tokens",@"cached_input_tokens",@"output_tokens",@"total_tokens"])
        if (![u[field] isKindOfClass:NSNumber.class]) return {};
    long long input = [u[@"input_tokens"] longLongValue], cached = [u[@"cached_input_tokens"] longLongValue];
    long long output = [u[@"output_tokens"] longLongValue], tokens = [u[@"total_tokens"] longLongValue];
    if (cached < 0 || input < cached || output < 0 || tokens != input+output) return {};
    for (const auto &rate : rates) if ([record[@"model"] isEqual:rate.model])
        return {tokens, (input-cached)*rate.input + cached*rate.cached + output*rate.output};
    return {};
}

struct MeterTurn {
    NSString *thread, *key, *parent;
    long long start, end, beginOffset, endOffset;
    bool done, parallel = false;
    Workload work, base;
    Dict *last = nil, *initial = nil;
};

// Sample only the endpoint counters. At the first quota observation the model
// has already processed tokens. Capture the matching turn counter as baseline.
static Dict *meterEndpoint(const MeterTurn &turn, NSString *file, bool first, Workload &work) {
    if (!turn.done || turn.beginOffset < 0 || turn.endOffset <= turn.beginOffset ||
        ![file hasPrefix:[root() stringByAppendingString:@"/sessions/"]] ||
        ![file hasSuffix:@".jsonl"] || [file.lastPathComponent containsString:[turn.thread stringByAppendingString:@"_"]])
        return nil;
    unique_ptr<FILE,decltype(&fclose)> f(fopen(file.fileSystemRepresentation,"rb"),fclose);
    if (!f) return nil;
    int fd = fileno(f.get());
    fcntl(fd,F_RDAHEAD,0);
    off_t start = first ? turn.beginOffset : max(turn.beginOffset,turn.endOffset-32768);
    size_t length = min(65536LL,turn.endOffset-start);
    char buf[65536];
    if (pread(fd,buf,length,start) != (ssize_t)length) return nil;
    Row *row = [NSMutableDictionary dictionary];
    UsageLines lines([@{turn.key:row} mutableCopy],turn.key);
    const char *pos = buf, *limit = buf+length;
    while (pos < limit) {
        const char *nl = (const char *)memchr(pos,'\n',limit-pos);
        if (!nl) break;
        if (pos != buf || start == turn.beginOffset) lines.feed(pos,nl+1-pos);
        if (first && row[@"_first"]) break;
        pos = nl+1;
    }
    Dict *record = payload(row[@"_record"]);
    if (![record[@"thread_id"] isEqual:turn.thread] || ![record[@"turn_id"] isEqual:turn.key]) return nil;
    Dict *reading = quotaReading(row[@"_last"]);
    if (!reading || [reading[@"at"] doubleValue] < turn.start || [reading[@"at"] doubleValue] > turn.end+2) return nil;
    work = measuredWork(record);
    return reading;
}

// Read each endpoint once. Both windows observe the same work but their
// reset times, valid samples, and capacities are independent.
static Dict *calibrateQuota(Dict *quota, Dict *paths, NSSet *eligible, Row *estimates) {
    double now = NSDate.date.timeIntervalSince1970;
    auto active = [&](Dict *q, int span) {
        double end = [q[@"reset"] doubleValue];
        return q[@"used"] && [q[@"plan"] length] && end > now && end-span <= now;
    };
    bool week = active(quota,604800), five = active(quota[@"five"],18000);
    Row *out = [@{@"message":localized(@"等待本周的账户读数。",@"Awaiting weekly readings.")} mutableCopy];
    if ((!week && !five) || !eligible.count) return out;
    long long start = week ? [quota[@"reset"] longLongValue]-604800 : LLONG_MAX;
    if (five) start = min(start,[quota[@"five"][@"reset"] longLongValue]-18000);
    vector<MeterTurn> rows;
    long long earlierEnd = 0;
    {
        Query q(@"thread_history_1.sqlite", R"SQL(
            SELECT thread_id,turn_id,coalesce(root_turn_id,turn_id),started_at,completed_at,
                   rollout_byte_offset,rollout_end_byte_offset,status
            FROM thread_turns WHERE coalesce(completed_at,started_at) >= CAST(? AS INTEGER)
            ORDER BY started_at DESC
        )SQL",[@(start) stringValue]);
        while (q.next()) {
            if (![eligible containsObject:q.str(0)]) continue;
            long long end = q.num(4) ?: (long long)now+1;
            if (rows.size() >= 512) { earlierEnd = max(earlierEnd,end); continue; }
            rows.push_back({q.str(0),q.str(1),q.str(2),q.num(3),end,q.num(5),q.num(6),
                q.num(4)>0 && [q.str(7) isEqual:@"completed"]});
        }
    }
    reverse(rows.begin(),rows.end());
    for (size_t i = 0, j; i < rows.size(); i = j) @autoreleasepool {
        MeterTurn &first = rows[i];
        long long end = first.end;
        for (j = i+1; j < rows.size() && rows[j].start < end; j++)
            end = max(end, rows[j].end);
        bool complete = first.start >= max(start,earlierEnd);
        for (size_t k = i; k < j; k++) {
            MeterTurn &turn = rows[k];
            for (size_t n = i; n < k; n++) {
                if (rows[n].end > turn.start && ![rows[n].parent isEqual:turn.parent])
                    rows[n].parallel = turn.parallel = true;
            }
            turn.last = meterEndpoint(turn,paths[turn.thread],false,turn.work);
            if (!turn.work.tokens || [turn.last[@"at"] doubleValue] < turn.end-5) complete = false;
        }
        if (complete) first.initial = meterEndpoint(first,paths[first.thread],true,first.base);
    }
    for (const MeterTurn &turn : rows) {
        if (!estimates[turn.thread]) estimates[turn.thread] = [NSMutableDictionary dictionary];
        estimates[turn.thread][turn.key] = [@{@"parallel":@(turn.parallel)} mutableCopy];
    }
    auto calibrate = [&](bool shortWindow) -> Row * {
        auto window = [&](Dict *q) -> Dict * { return shortWindow ? q[@"five"] : q; };
        Dict *target = window(quota);
        long long since = [target[@"reset"] longLongValue] - (shortWindow ? 18000 : 604800);
        auto eligibleTurn = [&](const MeterTurn &t) {
            return t.start >= since && t.work.tokens && sameWindow(window(t.last),target);
        };
        Workload total;
        int samples = 0, multi = 0, count = 0;
        double points = 0, previous = 0, previousAt = 0;
        for (size_t i = 0, j; i < rows.size(); i = j) {
            const MeterTurn &first = rows[i];
            Dict *initial = window(first.initial), *last = nil;
            bool usable = sameWindow(initial,target) && first.base.tokens, overlap = false;
            Workload group;
            long long end = first.end;
            for (j = i; j < rows.size() && (j == i || rows[j].start < end); j++) {
                const MeterTurn &turn = rows[j];
                end = max(end,turn.end);
                if (!usable || !eligibleTurn(turn)) { usable = false; continue; }
                overlap |= turn.parallel;
                group.add(turn.work);
                Dict *reading = window(turn.last);
                if ([reading[@"at"] doubleValue] > [last[@"at"] doubleValue]) last = reading;
            }
            if (!usable) continue;
            double a = [initial[@"at"] doubleValue], b = [last[@"at"] doubleValue];
            double from = [initial[@"used"] doubleValue], to = [last[@"used"] doubleValue];
            // A concurrent task that began before the baseline would leave
            // an unknown amount of work outside the observed interval.
            if (a <= previousAt || b <= a || (i+1 < j && rows[i+1].start <= a) ||
                from < previous || to < from || to >= 100 || to > [target[@"used"] doubleValue] ||
                group.tokens <= first.base.tokens || group.weight <= first.base.weight) continue;
            total.add({group.tokens-first.base.tokens,group.weight-first.base.weight});
            samples++;
            count += (int)(j-i);
            if (overlap) multi++;
            points += to-from;
            previous = to;
            previousAt = b;
        }
        Row *result = [@{@"samples":@(samples),@"parallel":@(multi),@"turns":@(count),
            @"tokens":@(total.tokens),@"points":@(points)} mutableCopy];
        if (samples < 3 || points < 5 || total.weight <= 0) {
            result[@"message"] = localized(@"累计 3 个有效区间、覆盖 5 个百分点后显示推算。",@"Needs 3 intervals covering 5 percentage points.");
            return result;
        }
        result[@"capacity"] = @(llround(total.tokens*100.0/points));
        result[@"remaining"] = @(llround(total.tokens*max(0.,100-[target[@"used"] doubleValue])/points));
        result[@"message"] = localized(@"按当前任务组合折合，模型和缓存比例会影响结果。",@"Estimated for this task mix. Model and cache use affect results.");
        for (const MeterTurn &turn : rows) {
            if (!eligibleTurn(turn)) continue;
            double weight = turn.work.weight;
            int children = 0;
            if ([turn.key isEqual:turn.parent]) for (const MeterTurn &other : rows) {
                if (&other == &turn || ![other.parent isEqual:turn.key]) continue;
                if (!eligibleTurn(other)) { weight = 0; break; }
                weight += other.work.weight;
                children++;
            }
            if (weight > 0) {
                Row *fields = estimates[turn.thread][turn.key];
                fields[shortWindow ? @"estimateFive" : @"estimate"] = @(weight * points / total.weight);
                fields[@"includedChildren"] = @(children);
            }
        }
        return result;
    };
    if (week) out = calibrate(false);
    if (five) out[@"five"] = calibrate(true);
    return out;
}
