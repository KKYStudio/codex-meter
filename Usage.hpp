#import <Foundation/Foundation.h>
#import <sqlite3.h>
#include <zstd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <memory>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <vector>

using namespace std;
using Dict = NSDictionary<NSString *, id>;
using Row = NSMutableDictionary<NSString *, id>;
static NSNull *missing() { return NSNull.null; }
static NSString *root() {
    return [NSHomeDirectory() stringByAppendingPathComponent:@".codex"];
}
static NSString *clean(NSString *value) {
    if (![value isKindOfClass:NSString.class]) return @"";
    return [[value stringByReplacingOccurrencesOfString:@"\\s+" withString:@" "
        options:NSRegularExpressionSearch range:NSMakeRange(0, value.length)]
        stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}

// Open existing databases read-only. Each statement and its connection are
// released before any log reading, decompression or UI work starts.
class Query {
    unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
    unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};
public:
    Query(NSString *file, const char *sql, NSString *key = nil) {
        sqlite3 *conn = nullptr;
        NSString *path = [root() stringByAppendingPathComponent:file];
        int rc = sqlite3_open_v2(path.fileSystemRepresentation, &conn, SQLITE_OPEN_READONLY, nullptr);
        db.reset(conn);
        if (rc != SQLITE_OK) throw runtime_error(useEnglish() ? "Cannot open the Codex index. Use Codex locally first." : "无法只读打开 Codex 索引。请确认当前用户已在本机使用 Codex。");
        sqlite3_busy_timeout(conn, 180);
        sqlite3_stmt *s = nullptr;
        if (sqlite3_prepare_v2(conn, sql, -1, &s, nullptr) != SQLITE_OK)
            throw runtime_error(useEnglish() ? "Cannot read the Codex index schema. Check the client version." : "无法读取 Codex 的索引结构。请稍后刷新，或检查 Codex 是否已升级。");
        stmt.reset(s);
        if (key) sqlite3_bind_text(s, 1, key.UTF8String, -1, SQLITE_TRANSIENT);
    }
    bool next() {
        int rc = sqlite3_step(stmt.get());
        if (rc != SQLITE_ROW && rc != SQLITE_DONE)
            throw runtime_error(useEnglish() ? "Index busy or unavailable. Try again." : "本地索引正在忙或读取失败，请稍后刷新。");
        return rc == SQLITE_ROW;
    }
    NSString *str(int i) {
        auto text = sqlite3_column_text(stmt.get(), i);
        return text ? [NSString stringWithUTF8String:(const char *)text] : @"";
    }
    long long num(int i) { return sqlite3_column_int64(stmt.get(), i); }
};

#include "History.hpp"
#include "Projects.hpp"

static Dict *quotaHistory(Dict *paths, NSSet *eligible, bool latestOnly);

static Dict *calibrateQuota(Dict *quota, Dict *paths, NSSet *eligible, Row *estimates);

enum class Scope { Panel, Quota, Usage };

static Dict *overview(Row *paths, Scope scope = Scope::Panel, bool capture = false, Row *estimates = nil) {
    NSMutableArray *sessions = [NSMutableArray array];
    NSMutableSet *eligible = [NSMutableSet set];
    NSString *owner = nil;
    long long total = 0;
    {
    Query q(@"state_5.sqlite", R"SQL(
        SELECT id, CASE WHEN ?='panel' THEN substr(coalesce(nullif(trim(name),''),nullif(agent_nickname,''),title),1,88) END,
               tokens_used, updated_at, model, source, archived, rollout_path, creator_account_id, originator, cwd, created_at
        FROM threads ORDER BY updated_at DESC
    )SQL", scope == Scope::Panel ? @"panel" : @"");
    while (q.next()) @autoreleasepool {
        NSString *key = q.str(0);
        paths[key] = q.str(7);
        NSString *account = q.str(8);
        if (!owner && account.length) owner = account;
        if ([account isEqual:owner]) [eligible addObject:key];
        total += q.num(2);
        if (scope == Scope::Quota) continue;
        NSString *src = q.str(5), *channel = meterChannel(src,q.str(9));
        NSString *kind = [src containsString:@"subagent"] ? @"agent" :
                         [src isEqual:@"exec"] ? @"exec" : @"interactive";
        if (scope == Scope::Usage) {
            [sessions addObject:@{@"total":@(q.num(2)), @"model":q.str(4), @"kind":kind, @"channel":channel}];
            continue;
        }
        NSString *name = clean(q.str(1));
        [sessions addObject:[@{@"id":key, @"name":name.length ? name : key,
            @"total":@(q.num(2)), @"updated":@(q.num(3)), @"model":q.str(4),
            @"kind":kind, @"channel":channel, @"archived":@(q.num(6) != 0)} mutableCopy]];
        if ([channel isEqual:@"cli"]) {
            Row *session = sessions.lastObject;
            session[@"_cwd"] = q.str(10);
            session[@"created"] = @(q.num(11));
        }
    }
    }
    Dict *quota = quotaHistory(paths, eligible, scope == Scope::Quota);
    if (scope == Scope::Panel) attachProjects(sessions);
    Row *result = [@{@"sessions":sessions, @"total":@(total), @"quota":quota ?: @{}} mutableCopy];
    if (estimates) {
        try { result[@"calibration"] = calibrateQuota(quota,paths,eligible,estimates); }
        catch (const exception &) {
            result[@"calibration"] = @{@"message":localized(@"本周任务索引暂不可用，请稍后刷新。",@"Weekly task index unavailable. Refresh later.")};
        }
    }
    if (capture) {
        bool save = ![NSUserDefaults.standardUserDefaults boolForKey:@"pauseHistory"];
        result[@"history"] = meterHistory(quota,owner,total,save);
        result[@"recordHistory"] = @(save);
    }
    return result;

}

// The optional MCP tools read a bounded set of counters without joining messages.
// Include a seventh row as a baseline when old logs need adjacent differences.
static NSArray<Row *> *turnRows(NSString *key, bool countersOnly) {
    Query q(@"thread_history_1.sqlite", countersOnly ? R"SQL(
        SELECT * FROM (
            SELECT turn_id, started_at, completed_at, duration_ms, status,
                   rollout_byte_offset, rollout_end_byte_offset, '', first_user_item_id IS NOT NULL, rollout_ordinal
            FROM thread_turns WHERE thread_id=? ORDER BY rollout_ordinal DESC LIMIT 7
        ) ORDER BY rollout_ordinal
    )SQL" : R"SQL(
        SELECT t.turn_id, t.started_at, t.completed_at, t.duration_ms, t.status,
               t.rollout_byte_offset, t.rollout_end_byte_offset,
               substr(json_extract(i.item_json,'$.content[0].text'),1,120), t.first_user_item_id IS NOT NULL
        FROM thread_turns t LEFT JOIN thread_items i
        ON i.thread_id=t.thread_id AND i.turn_id=t.turn_id AND i.item_id=t.first_user_item_id
        WHERE t.thread_id=? ORDER BY t.rollout_ordinal
    )SQL", key);
    NSMutableArray *rows = [NSMutableArray array];
    while (q.next()) {
        [rows addObject:[@{@"id":q.str(0), @"start":@(q.num(1)), @"end":@(q.num(2)),
            @"ms":@(q.num(3)), @"status":q.str(4), @"_from":@(q.num(5)), @"_to":@(q.num(6)),
            @"prompt":clean(q.str(7)), @"hasUser":@(q.num(8)!=0)} mutableCopy]];
    }
    return rows;
}

static Dict *payload(NSData *line) {
    if (!line) return nil;
    NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:line options:0 error:nil];
    return obj[@"payload"];
}

// Use the Codex status names, not a guess based on the size of a window.
// https://github.com/openai/codex/blob/main/codex-rs/tui/src/subscription.rs
static NSString *planName(NSString *raw) {
    if (!raw.length) return @"";
    static NSDictionary *labels = @{
        @"free":@"Free", @"go":@"Go", @"plus":@"Plus",
        @"prolite":@"Pro 100", @"pro":@"Pro 200", @"promax":@"Pro 500",
        @"pro100":@"Pro 100", @"pro200":@"Pro 200", @"pro500":@"Pro 500",
        @"team":@"Business", @"selfservebusinessusagebased":@"Business",
        @"selfservebusinessprolite":@"Business Premium", @"businessstandard":@"Business Standard",
        @"businesspremium":@"Business Premium", @"business":@"Enterprise",
        @"enterprise":@"Enterprise", @"ent26":@"Enterprise", @"enterprisecbpusagebased":@"Enterprise",
        @"enterprisecbpautomation":@"Enterprise (Automation)", @"edu":@"Edu",
        @"eduplus":@"Edu Plus", @"edupro":@"Edu Pro"
    };
    NSString *code = [[raw.lowercaseString stringByReplacingOccurrencesOfString:@"_" withString:@""]
        stringByReplacingOccurrencesOfString:@"-" withString:@""];
    return labels[code] ?: raw;
}

// Slots move between plans. Keep both windows from one observation only.
static Dict *quotaReading(NSData *line) {
    if (!line) return nil;
    Dict *event = [NSJSONSerialization JSONObjectWithData:line options:0 error:nil];
    Dict *limits = event[@"payload"][@"rate_limits"];
    if (![limits isKindOfClass:NSDictionary.class]) return nil;
    if ([limits[@"limit_id"] isKindOfClass:NSString.class] && ![limits[@"limit_id"] isEqual:@"codex"]) return nil;
    Row *reading = [NSMutableDictionary dictionary];
    for (NSString *slot in @[@"primary",@"secondary"]) {
        Dict *w = limits[slot];
        if (![w isKindOfClass:NSDictionary.class] ||
            ![w[@"used_percent"] isKindOfClass:NSNumber.class] || ![w[@"resets_at"] isKindOfClass:NSNumber.class]) continue;
        double percent = [w[@"used_percent"] doubleValue];
        if (percent < 0 || percent > 100 || [w[@"resets_at"] doubleValue] <= 0) continue;
        Dict *pair = @{@"used":w[@"used_percent"], @"reset":w[@"resets_at"]};
        if ([w[@"window_minutes"] isEqual:@10080]) [reading addEntriesFromDictionary:pair];
        if ([w[@"window_minutes"] isEqual:@300]) reading[@"five"] = pair;
    }
    if (!reading.count) return nil;
    static NSISO8601DateFormatter *iso = nil;
    if (!iso) {
        iso = [NSISO8601DateFormatter new];
        iso.formatOptions = NSISO8601DateFormatWithInternetDateTime | NSISO8601DateFormatWithFractionalSeconds;
    }
    NSString *time = event[@"timestamp"];
    if (![time isKindOfClass:NSString.class]) return nil;
    static NSISO8601DateFormatter *seconds = [NSISO8601DateFormatter new];
    NSDate *date = [iso dateFromString:time] ?: [seconds dateFromString:time];
    if (!date) return nil;
    reading[@"at"] = @(date.timeIntervalSince1970);
    NSString *raw = [limits[@"plan_type"] isKindOfClass:NSString.class] ? limits[@"plan_type"] : @"";
    reading[@"plan"] = raw;
    reading[@"planName"] = planName(raw);
    if (reading[@"five"]) {
        Row *five = [reading[@"five"] mutableCopy];
        five[@"at"] = reading[@"at"];
        five[@"plan"] = raw;
        five[@"planName"] = reading[@"planName"];
        reading[@"five"] = five;
    }
    return reading;
}

static bool sameWindow(Dict *a, Dict *b) {
    return [a[@"reset"] isEqual:b[@"reset"]] && [a[@"plan"] isEqual:b[@"plan"]];
}

// Only keep the last usage record and last counter for each turn.
// The same snapshot is often repeated, so summing token_count would overcharge.
class UsageLines {
    NSString *active = nil;
    Row *byTurn;
    string pending;
    bool skip = false;
    void accept(string_view line) {
        auto head = line.substr(0, 156);
        bool started = head.find("\"type\":\"task_started\"") != string_view::npos;
        bool record = head.find("\"type\":\"token_usage_record\"") != string_view::npos;
        bool count = head.find("\"type\":\"token_count\"") != string_view::npos;
        bool context = head.find("\"type\":\"turn_context\"") != string_view::npos;
        if (!started && !record && !count && !context) return;
        @autoreleasepool {
            NSData *data = [NSData dataWithBytes:line.data() length:line.size()];
            if (started) {
                active = payload(data)[@"turn_id"];
            } else if (active && byTurn[active]) {
                Row *r = byTurn[active];
                if (context) {
                    r[@"_context"] = data;
                } else if (record) {
                    r[@"_record"] = data;
                } else {
                    if (line.find("used_percent") != string_view::npos) {
                        if (!r[@"_first"]) r[@"_first"] = data;
                        r[@"_last"] = data;
                    }
                    r[@"_snapshot"] = data;
                }
            }
        }
    }
public:
    UsageLines(Row *index, NSString *initial = nil) : active(initial), byTurn(index) {}
    void feed(const char *p, size_t len) {
        const char *end = p + len;
        while (p < end) {
            const char *nl = (const char *)memchr(p, '\n', end-p);
            const char *stop = nl ? nl : end;
            // Ignore long tool output and embedded images without buffering them.
            if (pending.size() + (stop-p) > 65536) skip = true;
            if (!skip) {
                if (nl && pending.empty()) accept({p, size_t(stop-p)});
                else {
                    pending.append(p, stop-p);
                    if (nl) accept(pending);
                }
            }
            if (!nl) return;
            skip = false;
            pending.clear();
            p = nl + 1;
        }
    }
};

#include "Calibration.hpp"

static atomic<int> generation{0};

static void readFile(NSString *file, Row *index, NSArray<Row *> *turns, bool split, int request) {
    unique_ptr<FILE, decltype(&fclose)> f(fopen(file.fileSystemRepresentation, "rb"), fclose);
    if (!f) throw runtime_error(useEnglish() ? "Log unreadable. Session total still available." : "会话日志不可读，仍可查看会话累计。");
    int fd = fileno(f.get());
    fcntl(fd, F_RDAHEAD, 0);
    struct stat st{};
    if (fstat(fd, &st) != 0) throw runtime_error(useEnglish() ? "Cannot read log size." : "无法获取日志大小。");
    vector<char> buf(128*1024);
    if ([file.pathExtension isEqual:@"zst"] || split) {
        // Compressed and split archives need a single streaming pass. Never
        // extract to disk and never decompress other sessions.
        UsageLines lines(index);
        bool zst = [file.pathExtension isEqual:@"zst"];
        unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> ctx(zst ? ZSTD_createDCtx() : nullptr, ZSTD_freeDCtx);
        vector<char> out(ZSTD_DStreamOutSize());
        size_t length, remaining = 0;
        while ((length = fread(buf.data(), 1, buf.size(), f.get()))) {
            if (generation != request) return;
            if (!zst) { lines.feed(buf.data(), length); continue; }
            ZSTD_inBuffer in{buf.data(),length,0};
            while (in.pos < in.size) {
                ZSTD_outBuffer dest{out.data(),out.size(),0};
                remaining = ZSTD_decompressStream(ctx.get(), &dest, &in);
                if (ZSTD_isError(remaining)) throw runtime_error(useEnglish() ? "Cannot decode compressed log." : "这个会话的压缩日志无法解码。");
                lines.feed(out.data(), dest.pos);
            }
        }
        if (ferror(f.get()) || remaining) throw runtime_error(useEnglish() ? "Incomplete archive. Refresh and retry." : "归档日志读取不完整，请刷新重试。");
        return;
    }
    // On uncompressed logs go straight to the end of each indexed turn.
    // A large tool result between the usage and completion can hide the
    // record. Walk back only inside that turn, with a line-sized overlap.
    for (Row *r in turns) {
        off_t begin = [r[@"_from"] longLongValue], end = [r[@"_to"] longLongValue];
        if (end == 0 && [r[@"status"] isEqual:@"inProgress"]) end = st.st_size;
        if (begin < 0 || end > st.st_size || begin >= end) continue;
        // Read a bounded prefix for the turn settings and the first quota
        // observation. A tail-only sample cannot stand in for the beginning.
        NSString *key = r[@"id"];
        Row *prefix = [NSMutableDictionary dictionary];
        UsageLines header([@{key:prefix} mutableCopy], key);
        off_t pos = begin, limit = min(end, begin + 512*1024);
        while (pos < limit && !prefix[@"_first"]) {
            ssize_t n = pread(fd, buf.data(), min(limit-pos, (off_t)32768), pos);
            if (n <= 0) break;
            header.feed(buf.data(), n);
            pos += n;
        }
        if (pos == end) { [r addEntriesFromDictionary:prefix]; continue; }
        if (prefix[@"_first"]) r[@"_first"] = prefix[@"_first"];
        if (prefix[@"_context"]) r[@"_context"] = prefix[@"_context"];
        off_t right = end;
        while (right > begin) {
            if (generation != request) return;
            off_t left = max(begin, right - (right == end ? 16384 : 131072));
            size_t length = (size_t)(right-left);
            if (pread(fd, buf.data(), length, left) != (ssize_t)length) break;
            Row *chunk = [NSMutableDictionary dictionary];
            NSString *turn = r[@"id"];
            UsageLines lines([@{turn:chunk} mutableCopy], turn);
            const char *p = buf.data();
            if (left != begin) {
                const char *nl = (const char *)memchr(p, '\n', length);
                p = nl ? nl+1 : p+length;
            }
            lines.feed(p, buf.data()+length-p);
            if (chunk[@"_last"] && !r[@"_last"]) r[@"_last"] = chunk[@"_last"];
            if (chunk[@"_snapshot"] && !r[@"_snapshot"]) r[@"_snapshot"] = chunk[@"_snapshot"];
            if (chunk[@"_record"]) { r[@"_record"] = chunk[@"_record"]; break; }
            if (left == begin) break;
            right = left + (right == end ? 8192 : 65536);
        }
    }
}

static NSArray<NSString *> *filesForSession(NSString *path, NSString *key) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *base = [path stringByDeletingLastPathComponent];
    if (![path hasPrefix:[root() stringByAppendingString:@"/sessions/"]] &&
        ![path hasPrefix:[root() stringByAppendingString:@"/archived_sessions/"]]) return @[];
    if ([path.lastPathComponent containsString:[key stringByAppendingString:@"_"]]) {
        NSMutableArray *files = [NSMutableArray array];
        for (NSString *name in [fm contentsOfDirectoryAtPath:base error:nil]) {
            if ([name containsString:key] && ([name hasSuffix:@".jsonl"] || [name hasSuffix:@".jsonl.zst"]))
                [files addObject:[base stringByAppendingPathComponent:name]];
        }
        return [files sortedArrayUsingSelector:@selector(compare:)];
    }
    if (![fm fileExistsAtPath:path]) path = [path stringByAppendingPathExtension:@"zst"];
    return [fm fileExistsAtPath:path] ? @[path] : @[];
}

static NSString *formatted(long long n) {
    return [NSNumberFormatter localizedStringFromNumber:@(n) numberStyle:NSNumberFormatterDecimalStyle];
}

static Dict *details(Dict *session, NSString *path, int request, bool countersOnly = false) {
    NSString *key = session[@"id"];
    NSArray<Row *> *rows = turnRows(key,countersOnly);
    Row *index = [NSMutableDictionary dictionary];
    for (Row *row in rows) index[row[@"id"]] = row;
    NSArray *files = filesForSession(path, key);
    bool split = [path.lastPathComponent containsString:[key stringByAppendingString:@"_"]];
    if (rows.count)
        for (NSString *file in files) readFile(file, index, rows, split, request);
    if (generation != request) return nil;

    Dict *previous = @{};
    int unknown = 0, estimated = 0;
    long long sum = 0;
    NSArray *fields = @[@"total_tokens",@"input_tokens",@"cached_input_tokens",
                        @"output_tokens",@"reasoning_output_tokens"];
    NSArray *names = @[@"total",@"input",@"cached",@"output",@"reasoning"];
    for (Row *r in rows) @autoreleasepool {
        Dict *record = payload(r[@"_record"]);
        if (![record[@"thread_id"] isEqual:key] || ![record[@"turn_id"] isEqual:r[@"id"]]) record = nil;
        Dict *info = payload(r[@"_snapshot"])[@"info"];
        if (![info isKindOfClass:NSDictionary.class]) info = nil;
        // Only the most recent model input is a proxy for current context.
        // A turn can contain many model calls and their sum is not a window.
        Dict *last = info[@"last_token_usage"];
        if ([last isKindOfClass:NSDictionary.class] && [last[@"input_tokens"] isKindOfClass:NSNumber.class])
            r[@"lastInput"] = last[@"input_tokens"];
        if ([info[@"model_context_window"] isKindOfClass:NSNumber.class])
            r[@"window"] = info[@"model_context_window"];
        Dict *counter = info[@"total_token_usage"];
        if (![counter isKindOfClass:NSDictionary.class]) counter = nil;
        Dict *direct = record[@"turn_token_usage"];
        if (![direct isKindOfClass:NSDictionary.class] ||
            ![direct[@"total_tokens"] isKindOfClass:NSNumber.class]) direct = nil;
        // Old rollouts may only have snapshots. Do not bridge gaps or resets.
        bool diff = !direct && previous && counter &&
            [counter[@"total_tokens"] longLongValue] > [previous[@"total_tokens"] longLongValue];
        if (diff) estimated++;
        for (NSUInteger i=0; i<fields.count; i++) {
            NSString *field = fields[i];
            id value = direct[field];
            if (diff && counter[field]) {
                long long delta = [counter[field] longLongValue] - [previous[field] longLongValue];
                value = delta >= 0 ? @(delta) : nil;
            }
            r[names[i]] = [value isKindOfClass:NSNumber.class] ? value : missing();
        }
        if (r[@"total"] == missing()) {
            unknown++;
        } else {
            sum += [r[@"total"] longLongValue];
            if (diff && [r[@"total"] longLongValue] > 0 &&
                [r[@"input"] isEqual:@0] && [r[@"output"] isEqual:@0]) {
                for (NSString *n in @[@"input",@"cached",@"output",@"reasoning"]) r[n] = missing();
            }
        }
        r[@"basis"] = direct ? localized(@"逐轮记录",@"per turn") : diff ? localized(@"累计差值",@"counter difference") : localized(@"缺少记录",@"unavailable");
        Dict *context = payload(r[@"_context"]);
        NSString *model = record[@"model"];
        if (![model isKindOfClass:NSString.class]) model = context[@"model"];
        r[@"model"] = [model isKindOfClass:NSString.class] ? model : @"";
        r[@"effort"] = [context[@"effort"] isKindOfClass:NSString.class] ? context[@"effort"] : @"";
        Dict *first = quotaReading(r[@"_first"]), *lastReading = quotaReading(r[@"_last"]);
        auto addWindow = [&](Dict *a, Dict *b, NSString *begin, NSString *end, NSString *delta) {
            if (a[@"used"]) r[begin] = a;
            if (b[@"used"]) r[end] = b;
            if (sameWindow(a,b) && [b[@"at"] doubleValue] > [a[@"at"] doubleValue] &&
                [b[@"used"] doubleValue] >= [a[@"used"] doubleValue])
                r[delta] = @([b[@"used"] doubleValue] - [a[@"used"] doubleValue]);
        };
        addWindow(first,lastReading,@"first",@"last",@"change");
        addWindow(first[@"five"],lastReading[@"five"],@"firstFive",@"lastFive",@"changeFive");
        [r removeObjectsForKeys:@[@"_record",@"_snapshot",@"_from",@"_to",@"_first",@"_last",@"_context"]];
        previous = counter;
    }
    if (countersOnly) {
        if (rows.count > 6) rows = [rows subarrayWithRange:NSMakeRange(rows.count - 6, 6)];
        return @{@"turns":rows};
    }
    NSMutableArray *notes = [NSMutableArray array];
    if (!rows.count) [notes addObject:localized(@"本地索引暂无任务明细。",@"No tasks in local index.")];
    else if (!files.count) [notes addObject:localized(@"找不到对应日志，仅显示索引数据。",@"Log missing. Showing index only.")];
    else {
        if (unknown) [notes addObject:[NSString stringWithFormat:localized(@"%d 轮没有可用记录，显示为 —。",@"%d turns unavailable (—)."),unknown]];
        if (estimated) [notes addObject:[NSString stringWithFormat:localized(@"%d 轮按相邻累计值的差额计算。",@"%d turns based on counter differences."),estimated]];
        if (sum != [session[@"total"] longLongValue] && rows.count > (NSUInteger)unknown)
            [notes addObject:[NSString stringWithFormat:localized(@"可查明细合计 %@，与 Codex 会话索引有差异，分别展示。",@"Known total %@ differs from the index. Both are shown."),formatted(sum)]];
    }
    return @{@"id":key, @"turns":rows, @"notice":[notes componentsJoinedByString:@" "]};
}


// Sample end-of-turn counters backwards, jumping over each week as soon
// as its newest reading is found. Return only the sampled readings.
static Dict *quotaHistory(Dict *paths, NSSet *eligible, bool latestOnly) {
    NSCalendar *cal = NSCalendar.currentCalendar;
    NSDate *now = NSDate.date, *month = nil;
    [cal rangeOfUnit:NSCalendarUnitMonth startDate:&month interval:NULL forDate:now];
    const double monthStart = month.timeIntervalSince1970, week = 604800;
    NSMutableArray *candidates = [NSMutableArray array], *active = [NSMutableArray array];
    {
        Query q(@"thread_history_1.sqlite", R"SQL(
            SELECT thread_id, turn_id, rollout_byte_offset, rollout_end_byte_offset,
                   coalesce(completed_at, started_at), status
            FROM thread_turns WHERE coalesce(completed_at,started_at)>=CAST(? AS INTEGER)
            ORDER BY coalesce(completed_at,started_at) DESC
        )SQL", [@(monthStart-week) stringValue]);
        while (q.next()) {
            if (![eligible containsObject:q.str(0)]) continue;
            NSMutableArray *target = [q.str(5) isEqual:@"inProgress"] ? active : candidates;
            [target addObject:@[q.str(0),q.str(1),@(q.num(2)),@(q.num(3)),@(q.num(4))]];
        }
    }
    int reads = 0;
    auto sample = [&](NSArray *item) -> Dict * {
        if (item.count == 6) return item[5];
        NSString *path = paths[item[0]];
        if (![path hasPrefix:[root() stringByAppendingString:@"/sessions/"]] ||
            ![path hasSuffix:@".jsonl"] || ![NSFileManager.defaultManager fileExistsAtPath:path]) return nil;
        reads++;
        unique_ptr<FILE,decltype(&fclose)> f(fopen(path.fileSystemRepresentation,"rb"),fclose);
        if (!f) return nil;
        off_t end = [item[3] longLongValue];
        if (!end) { fseeko(f.get(),0,SEEK_END); end = ftello(f.get()); }
        off_t left = max([item[2] longLongValue], end - 32768);
        if (left >= end) return nil;
        char data[32768];
        ssize_t size = pread(fileno(f.get()),data,end-left,left);
        if (size <= 0) return nil;
        Row *row = [NSMutableDictionary dictionary];
        UsageLines reader([@{item[1]:row} mutableCopy], item[1]);
        const char *start = data;
        if (left > [item[2] longLongValue]) {
            const char *nl = (const char *)memchr(data,'\n',size);
            if (!nl) return nil;
            start = nl+1;
        }
        reader.feed(start,data+size-start);
        return quotaReading(row[@"_last"]);
    };
    // An ongoing turn may start before a short job but get a newer usage
    // update. Merge its actual observation time into the completed timeline.
    for (NSArray *item in active) {
        if (reads >= 12) break;
        Dict *reading = sample(item);
        if (!reading) continue;
        NSUInteger pos = 0;
        while (pos < candidates.count && [candidates[pos][4] doubleValue] > [reading[@"at"] doubleValue]) pos++;
        [candidates insertObject:@[item[0],item[1],item[2],item[3],reading[@"at"],reading] atIndex:pos];
    }
    NSMutableArray *periods = [NSMutableArray array];
    Dict *latest = nil;
    double before = now.timeIntervalSince1970 + 1, points = 0, since = before;
    for (NSArray *item in candidates) @autoreleasepool {
        if (reads >= 32) break;
        double stamp = [item[4] doubleValue];
        if (stamp >= before) continue;
        if (latest && stamp < monthStart) break;
        Dict *q = sample(item);
        if (!q) continue;
        double at = [q[@"at"] doubleValue], reset = [q[@"reset"] doubleValue];
        if (at >= before) continue;
        if (!q[@"used"]) {
            if (!latest) return q;
            break;
        }
        if (reset <= at || reset-week > at) continue;
        if (latestOnly) return q;
        if (!latest) latest = q;
        if (![q[@"plan"] isEqual:latest[@"plan"]] || at < monthStart) break;
        if (periods.count && reset > before + 1) break;
        double start = reset-week, contribution = [q[@"used"] doubleValue];
        if (start < monthStart) {
            // The first observation inside this calendar month is a baseline,
            // so the end of the previous month never counts as this month's use.
            bool found = false;
            for (NSArray *first in candidates.reverseObjectEnumerator) {
                double t = [first[4] doubleValue];
                if (t < monthStart) continue;
                if (t > at || reads >= 32) break;
                Dict *base = sample(first);
                if (sameWindow(q,base) && [base[@"at"] doubleValue] >= monthStart) {
                    contribution = max(0., contribution - [base[@"used"] doubleValue]);
                    start = [base[@"at"] doubleValue];
                    found = true;
                    break;
                }
            }
            if (!found) break;
        }
        [periods addObject:@{@"at":q[@"at"], @"points":@(contribution), @"start":@(start)}];
        points += contribution;
        since = start;
        before = start;
        if (before <= monthStart || start != reset-week) break;
    }
    if (!latest) return nil;
    Row *result = [latest mutableCopy];
    result[@"periods"] = periods;
    if (periods.count) {
        NSUInteger days = [cal rangeOfUnit:NSCalendarUnitDay inUnit:NSCalendarUnitMonth forDate:now].length;
        result[@"monthly"] = @(points*7.0/days);
        result[@"days"] = @(days);
        result[@"since"] = @(since);
    }
    result[@"expired"] = @([latest[@"reset"] doubleValue] <= now.timeIntervalSince1970);
    return result;
}

// Requested only from the handoff editor. Do not read tool traces or reasoning.
static Dict *handoff(NSString *key) {
    Query cwd(@"state_5.sqlite", "SELECT cwd,model_provider FROM threads WHERE id=?", key);
    if (!cwd.next()) throw runtime_error(useEnglish() ? "Session no longer indexed." : "会话已不在本地索引中。");
    NSString *path = cwd.str(0);
    BOOL openAI = [cwd.str(1) isEqual:@"openai"];
    BOOL directory = NO;
    if (!path.isAbsolutePath || ![NSFileManager.defaultManager fileExistsAtPath:path isDirectory:&directory] || !directory)
        path=@"";
    Query q(@"thread_history_1.sqlite", R"SQL(
        SELECT t.status, (
            SELECT substr(trim(json_extract(c.value,'$.text'),char(9,10,13,32)),1,400) AS snippet
            FROM thread_items u, json_each(u.item_json,'$.content') c
            WHERE u.thread_id=t.thread_id AND u.turn_id=t.turn_id AND u.item_type='userMessage'
                AND json_extract(c.value,'$.type')='text' AND snippet<>''
                AND snippet NOT GLOB '# AGENTS.md instructions*'
                AND snippet NOT GLOB '<environment_context>*'
                AND snippet NOT GLOB '<turn_aborted>*'
                AND snippet NOT GLOB '<subagent_notification>*'
                AND snippet NOT GLOB '<permissions instructions>*'
            ORDER BY u.rollout_ordinal DESC, c.key LIMIT 1
        ),
               substr(json_extract(a.item_json,'$.text'),1,700)
        FROM thread_turns t
        LEFT JOIN thread_items a ON a.thread_id=t.thread_id AND a.turn_id=t.turn_id
            AND a.item_id=t.final_agent_item_id AND a.item_type='agentMessage'
            AND json_extract(a.item_json,'$.phase')='final_answer'
        WHERE t.thread_id=? ORDER BY t.rollout_ordinal DESC LIMIT 12
    )SQL",key);
    NSString *request=@"", *answer=@"", *pending=@"", *status=@"";
    while(q.next()) {
        if (!status.length) status=q.str(0);
        if ([q.str(0) isEqual:@"completed"]) answer=clean(q.str(2));
        if (answer.length) {
            request=clean(q.str(1));
            break;
        }
        if (!pending.length) pending=clean(q.str(1));
    }
    return @{@"id":key, @"path":path, @"request":request, @"answer":answer,
             @"pending":pending, @"status":status, @"openAI":@(openAI)};
}
