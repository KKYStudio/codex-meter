#pragma once

// A launcher is evidence of a CLI session, not proof of who invoked it.
static NSString *meterChannel(NSString *source, NSString *origin) {
    if ([source containsString:@"subagent"]) return @"agent";
    if ([source isEqual:@"exec"] || [source isEqual:@"cli"] ||
        [origin isEqual:@"codex_exec"] || [origin hasPrefix:@"codex_cli"]) return @"cli";
    if ([origin isEqual:@"Codex Desktop"] || [origin isEqual:@"codex_work_desktop"]) return @"desktop";
    return @"other";
}

// Optional local attribution only. Never add ledger token values to the index.
static NSSet *hermesThreads(NSString *home) {
    NSMutableSet *ids = [NSMutableSet set];
    FILE *file = fopen([home stringByAppendingPathComponent:@"state/codex-cost.jsonl"].fileSystemRepresentation,"r");
    if (!file) return ids;
    char *line = nullptr;
    size_t capacity = 0;
    ssize_t size;
    while ((size = getline(&line,&capacity,file)) > 0) @autoreleasepool {
        id row = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytesNoCopy:line length:size freeWhenDone:NO] options:0 error:nil];
        if (![row isKindOfClass:NSDictionary.class]) continue;
        for (NSString *key in @[@"conversation_id",@"thread_id"])
            if ([row[key] isKindOfClass:NSString.class] && [row[key] length]) [ids addObject:row[key]];
    }
    free(line);
    fclose(file);
    return ids;
}

static NSString *directoryKey(NSString *path) {
    NSData *bytes = [path dataUsingEncoding:NSUTF8StringEncoding];
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(bytes.bytes,(CC_LONG)bytes.length,hash);
    return [@"cwd-" stringByAppendingString:[[NSData dataWithBytes:hash length:16] base64EncodedStringWithOptions:0]];
}

static void attachProjects(NSArray<Row *> *sessions) {
    NSString *home = [NSHomeDirectory() stringByAppendingPathComponent:@".hermes"];
    NSSet *known = nil;
    NSMutableDictionary *directories = [NSMutableDictionary dictionary];
    Row *active = [NSMutableDictionary dictionary];
    for (Row *s in sessions) {
        if ([s[@"channel"] isEqual:@"cli"]) {
            if (!known) known = hermesThreads(home);
            NSString *cwd = s[@"_cwd"];
            if ([known containsObject:s[@"id"]]) s[@"hermes"] = @"ledger";
            else if ([cwd isEqual:home] || [cwd hasPrefix:[home stringByAppendingString:@"/"]]) s[@"hermes"] = @"directory";
            if (cwd.length) {
                if (!directories[cwd]) directories[cwd] = directoryKey(cwd);
                s[@"project"] = directories[cwd];
                s[@"projectName"] = [cwd.lastPathComponent isEqual:@"scripts"] && s[@"hermes"] ? @"Hermes · scripts" : cwd.lastPathComponent;
            } else s[@"project"] = @"inbox";
            [s removeObjectForKey:@"_cwd"];
            if (![s[@"archived"] boolValue]) active[s[@"id"]] = s;
        } else if ([s[@"kind"] isEqual:@"interactive"] && ![s[@"archived"] boolValue]) {
            active[s[@"id"]] = s;
            s[@"project"] = @"inbox";
        }
    }
    if (!active.count) return;
    try {
        Row *labels = [NSMutableDictionary dictionary];
        NSMutableArray *roots = [NSMutableArray array];
        {
            Query projects(@"state_5.sqlite", R"SQL(
                SELECT p.id,p.name,r.path FROM projects p LEFT JOIN project_roots r
                ON p.id=r.project_id ORDER BY length(r.path) DESC,p.position
            )SQL");
            while (projects.next()) {
                NSString *key = projects.str(0), *label = clean(projects.str(1)), *path = projects.str(2);
                labels[key] = label.length ? label : path.lastPathComponent ?: localized(@"项目",@"Project");
                if (path.length > 1) [roots addObject:@[path,key]];
            }
        }
        Query threads(@"state_5.sqlite", R"SQL(
            SELECT id,project_id,cwd,created_at,originator FROM threads
            WHERE archived=0 AND source NOT LIKE '%subagent%'
        )SQL");
        while (threads.next()) @autoreleasepool {
            Row *s = active[threads.str(0)];
            if (!s) continue;
            if ([threads.str(4) isEqual:@"codex_work_desktop"]) {
                [s removeObjectForKey:@"project"];
                continue;
            }
            NSString *project = threads.str(1), *path = threads.str(2);
            s[@"created"] = @(threads.num(3));
            if (!labels[project]) {
                for (NSArray *pair in roots) {
                    NSString *base = pair[0];
                    if ([path isEqual:base] || (![base isEqual:NSHomeDirectory()] &&
                        [path hasPrefix:[base stringByAppendingString:@"/"]])) {
                        project = pair[1];
                        break;
                    }
                }
            }
            if (labels[project]) {
                s[@"project"] = project;
                s[@"projectName"] = labels[project];
            }
        }
    } catch (const exception &) {
        // Older indexes without projects still support manual local folders.
    }
}
