#pragma once

// Read only the project index, never the global desktop state or chat contents.
// A project's explicit ID wins. Otherwise choose the closest local root, not
// a broad parent project (in particular the user's entire home directory).
static void attachProjects(NSArray<Row *> *sessions) {
    Row *active = [NSMutableDictionary dictionary];
    for (Row *s in sessions) {
        if ([s[@"kind"] isEqual:@"interactive"] && ![s[@"archived"] boolValue]) {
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
            WHERE archived=0 AND source!='exec' AND source NOT LIKE '%subagent%'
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
