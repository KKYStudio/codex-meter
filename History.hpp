#pragma once
#import <CommonCrypto/CommonDigest.h>

// captured is the local index read time. observed is the original Codex quota
// timestamp. Reopening the app must never turn old readings into new evidence.
static Dict *meterHistory(Dict *quota, NSString *owner, long long total, bool save) {
    NSDate *now = NSDate.date;
    NSCalendar *calendar = NSCalendar.currentCalendar;
    NSDate *today = [calendar startOfDayForDate:now];
    const double t = now.timeIntervalSince1970, day = 86400;
    double observed = [quota[@"at"] doubleValue], reset = [quota[@"reset"] doubleValue];
    double used = [quota[@"used"] doubleValue];
    NSString *plan = quota[@"plan"];
    bool valid = owner.length && plan.length && [quota[@"used"] isKindOfClass:NSNumber.class]
        && used >= 0 && used <= 100 && observed > 0 && observed <= t + 1
        && reset > observed && reset - observed <= 7 * day;
    // A digest identifies this one account/plan/week, not the account across weeks.
    unsigned char period[CC_SHA256_DIGEST_LENGTH];
    if (valid) {
        NSData *key = [NSJSONSerialization dataWithJSONObject:@[owner,plan,@(reset)] options:0 error:nil];
        CC_SHA256(key.bytes,(CC_LONG)key.length,period);
    }

    NSMutableArray<Row *> *days = [NSMutableArray array];
    Row *out = [@{@"days":days, @"count":@0, @"samples":@0, @"spanHours":@0,
                  @"status":@"unavailable", @"message":localized(@"暂无可用的周额度快照。",@"No weekly readings.")} mutableCopy];
    NSString *dir = [NSBundle.mainBundle.bundlePath.stringByDeletingLastPathComponent
        stringByAppendingPathComponent:@".meter-data"];
    NSFileManager *files = NSFileManager.defaultManager;
    // Keep existing portable installs on their own database. New installs are per user.
    if ([NSBundle.mainBundle.bundlePath hasPrefix:@"/Applications/"] ||
        ![files fileExistsAtPath:[dir stringByAppendingPathComponent:@"history.sqlite"]]) {
        NSURL *support = [files URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject;
        dir = [support.path stringByAppendingPathComponent:@"Codex Meter"];
    }
    NSString *path = [dir stringByAppendingPathComponent:@"history.sqlite"];
    double firstAt = observed, firstUsed = used;
    int samples = valid ? 1 : 0;
    if (save || [files fileExistsAtPath:path]) try {
        if (save && ![files createDirectoryAtPath:dir withIntermediateDirectories:YES
                       attributes:@{NSFilePosixPermissions:@0700} error:nil])
            throw runtime_error(useEnglish() ? "Cannot create history folder. Check write access." : "无法创建历史目录，请检查历史目录的写入权限。");
        sqlite3 *db = nullptr;
        int flags = save ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE : SQLITE_OPEN_READONLY;
        int rc = sqlite3_open_v2(path.fileSystemRepresentation,&db,flags,nullptr);
        unique_ptr<sqlite3,decltype(&sqlite3_close)> database(db,sqlite3_close);
        if (rc != SQLITE_OK) throw runtime_error(useEnglish() ? "History database unavailable. Check permissions." : "本地历史库暂不可用，请检查历史目录的权限。");
        sqlite3_busy_timeout(db,90);
        auto prepare = [&](const char *sql) {
            sqlite3_stmt *s = nullptr;
            if (sqlite3_prepare_v2(db,sql,-1,&s,nullptr) != SQLITE_OK)
                throw runtime_error(useEnglish() ? "Cannot read local history." : "暂时无法读取本地历史。");
            return unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>(s,sqlite3_finalize);
        };
        if (save) {
            if (sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS samples("
                    "captured INTEGER NOT NULL,total INTEGER NOT NULL,period BLOB,observed REAL,used REAL)",
                    nullptr,nullptr,nullptr) != SQLITE_OK)
                throw runtime_error(useEnglish() ? "Cannot initialize history." : "暂时无法初始化本地历史。");
            // A repeated reading can still be the first local total on a new day.
            auto insert = prepare(R"SQL(
                INSERT INTO samples SELECT ?1,?2,?3,?4,?5 WHERE NOT EXISTS (
                    SELECT 1 FROM (SELECT * FROM samples ORDER BY rowid DESC LIMIT 1)
                    WHERE captured >= ?6 AND total = ?2 AND period IS ?3 AND observed IS ?4 AND used IS ?5
                )
            )SQL");
            sqlite3_bind_int64(insert.get(),1,(long long)t);
            sqlite3_bind_int64(insert.get(),2,total);
            if (valid) {
                sqlite3_bind_blob(insert.get(),3,period,sizeof(period),SQLITE_TRANSIENT);
                sqlite3_bind_double(insert.get(),4,observed);
                sqlite3_bind_double(insert.get(),5,used);
            }
            sqlite3_bind_int64(insert.get(),6,(long long)today.timeIntervalSince1970);
            if (sqlite3_step(insert.get()) != SQLITE_DONE)
                throw runtime_error(useEnglish() ? "Snapshot not saved. Refresh later." : "本次快照未保存，请稍后刷新。");
        }
        auto count = prepare("SELECT count(*) FROM samples");
        if (sqlite3_step(count.get()) != SQLITE_ROW) throw runtime_error(useEnglish() ? "Cannot count snapshots." : "无法读取历史快照数量。");
        out[@"count"] = @(sqlite3_column_int64(count.get(),0));
        // Visit newest readings first. Keep just the last total for each date.
        // Read one extra date for the first visible day's delta.
        auto cursor = prepare("SELECT captured,total,period=?1,observed,used FROM samples ORDER BY rowid DESC");
        sqlite3_stmt *s = cursor.get();
        if (valid) sqlite3_bind_blob(s,1,period,sizeof(period),SQLITE_TRANSIENT);
        bool continuous = valid;
        double boundary = t+1;
        NSInteger previousAge = -1;
        while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
            long long timestamp = sqlite3_column_int64(s,0);
            if (timestamp < boundary) {
                NSDate *start = [calendar startOfDayForDate:[NSDate dateWithTimeIntervalSince1970:timestamp]];
                NSInteger age = [calendar components:NSCalendarUnitDay fromDate:start toDate:today options:0].day;
                long long value = sqlite3_column_int64(s,1);
                Row *later = days.lastObject;
                if (later && age == previousAge+1 && [later[@"total"] longLongValue] >= value)
                    later[@"delta"] = @([later[@"total"] longLongValue] - value);
                if (age >= 14) break;
                [days addObject:[@{@"at":@(timestamp), @"total":@(value), @"delta":missing()} mutableCopy]];
                boundary = start.timeIntervalSince1970;
                previousAge = age;
            }
            if (!continuous) continue;
            double at = sqlite3_column_double(s,3), points = sqlite3_column_double(s,4);
            if (!sqlite3_column_int(s,2) || at > firstAt || points > firstUsed) continuous = false;
            else if (at < firstAt) { firstAt = at; firstUsed = points; samples++; }
        }
        if (rc != SQLITE_DONE && rc != SQLITE_ROW) throw runtime_error(useEnglish() ? "Incomplete history." : "本地历史读取不完整。");
        out[@"days"] = days.reverseObjectEnumerator.allObjects;
    } catch (const exception &e) {
        out[@"status"] = @"error";
        out[@"message"] = @(e.what());
        out[@"days"] = @[];
        return out;
    }

    if (!valid) return out;
    if (reset <= t || t-observed > 6*3600) {
        out[@"status"] = @"stale";
        out[@"message"] = reset <= t ? localized(@"周额度已重置，等待新快照。",@"Week reset. Waiting for data.") : localized(@"快照超过 6 小时，暂停预测。",@"Forecast paused. Reading older than 6 hours.");
        return out;
    }
    double span = (observed-firstAt)/3600, remaining = 100-used;
    out[@"samples"] = @(samples);
    out[@"spanHours"] = @(span);
    out[@"remaining"] = @(remaining);
    out[@"resetDays"] = @((reset-t)/day);
    if (samples < 3 || span < 24 || used <= firstUsed) {
        out[@"status"] = @"collecting";
        out[@"message"] = samples < 3 || span < 24 ? localized(@"同一周需 3 个读数，跨度至少 24 小时。",@"Need 3 readings over 24 hours in one week.") : localized(@"已用比例尚未增长，继续观察。",@"No increase yet.");
        return out;
    }
    double daily = (used-firstUsed)*24/span;
    double projected = max(0.,remaining-daily*(reset-observed)/day);
    out[@"daily"] = @(daily);
    out[@"runwayDays"] = @(max(0.,remaining/daily-(t-observed)/day));
    out[@"projected"] = @(projected);
    out[@"status"] = projected > 0 ? @"ok" : @"low";
    out[@"message"] = projected > 0 ? localized(@"按近期用量，预计能用到重置。",@"On track until reset.") : localized(@"照此速度，额度可能在重置前用完。",@"Quota may run out before reset.");
    return out;
}
