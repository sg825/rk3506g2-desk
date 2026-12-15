/* SPDX-License-Identifier: MIT
 * Page-owned quote worker. Commit a whole authenticated HTTPS helper result
 * only after EOF and successful exit; never invent market-open/live status.
 */
static const struct quote_record *stock_quote_find(const char *code) {
    for (int i = 0; i < stocks->quotes.count; i++)
        if (!strcmp(stocks->quotes.quotes[i].code, code))
            return &stocks->quotes.quotes[i];
    return NULL;
}
static void stock_quote_stamp(int64_t stamp, char *out, size_t size) {
    time_t value = (time_t)stamp;
    struct tm tm;
    if (stamp <= 0 || !localtime_r(&value, &tm)) {
        snprintf(out, size, "--/-- --:--");
        return;
    }
    strftime(out, size, "%m/%d %H:%M", &tm);
}
static void stock_refresh_quotes(int animate) {
    if (!stocks || !stocks->quote_status)
        return;
    char b[128];
    int64_t newest = 0;
    time_t wall = time(NULL);
    int future = 0;
    for (int i = 0; i < stocks->watch_count; i++) {
        const struct quote_record *q = stock_quote_find(stocks->watch[i]);
        const char *name = q ? q->name : NULL;
        if (!name && !strcmp(stocks->data.code, stocks->watch[i]))
            name = stocks->data.name;
        label_text(stocks->row_name[i],
                   name ? name : (!strncmp(stocks->watch[i], "sh", 2) ? "上海证券" : "深圳证券"));
        if (q && q->valid) {
            snprintf(b, sizeof(b), "%.2f", q->last);
            label_text(stocks->row_price[i], b);
            snprintf(b, sizeof(b), "%+.2f%%", q->pct);
            label_text(stocks->row_change[i], b);
            lv_obj_set_style_text_color(stocks->row_change[i],
                                        lv_color_hex(q->change >= 0 ? STOCK_RED : STOCK_GREEN), 0);
        } else {
            label_text(stocks->row_price[i], "--");
            label_text(stocks->row_change[i], "--");
            lv_obj_set_style_text_color(stocks->row_change[i], lv_color_hex(STOCK_MUTED), 0);
        }
    }
    if (!stocks->data.count)
        stock_update_quote();
    for (int i = 0; i < 3; i++) {
        const struct quote_record *q = stock_quote_find(stock_index_codes[i]);
        if (q && q->valid) {
            snprintf(b, sizeof(b), "%.2f", q->last);
            stock_flip_set(&stocks->index_flip[i], b, milliseconds(), animate);
            snprintf(b, sizeof(b), "%+.2f  %+.2f%%", q->change, q->pct);
            label_text(stocks->index_change[i], b);
            lv_obj_set_style_text_color(stocks->index_change[i],
                                        lv_color_hex(q->change >= 0 ? STOCK_RED : STOCK_GREEN), 0);
            stock_quote_stamp(q->provider_time, b, sizeof(b));
            label_text(stocks->index_stamp[i], b);
        } else {
            stock_flip_set(&stocks->index_flip[i], "--", milliseconds(), 0);
            label_text(stocks->index_change[i], "暂无有效报价");
            label_text(stocks->index_stamp[i], "--/-- --:--");
        }
    }
    for (int i = 0; i < stocks->quotes.count; i++)
        if (stocks->quotes.quotes[i].valid) {
            int64_t t = stocks->quotes.quotes[i].provider_time;
            if (t > newest)
                newest = t;
            if (wall > 946684800 && t > (int64_t)wall + 300)
                future = 1;
        }
    if (future)
        label_text(stocks->quote_status, "报价时间异常，请核对时钟");
    else if (stocks->quote_failed)
        label_text(stocks->quote_status,
                   newest ? "更新失败 · 保留旧报价" : "行情暂不可用 · 稍后重试");
    else if (stocks->quote_pending)
        label_text(stocks->quote_status, newest ? "正在更新 · 当前为旧报价" : "正在获取沪深行情…");
    else if (newest) {
        char date[32];
        stock_quote_stamp(newest, date, sizeof(date));
        snprintf(b, sizeof(b), "行情 %s", date);
        label_text(stocks->quote_status, b);
    } else
        label_text(stocks->quote_status, "尚无行情数据");
}
static void stock_quotes_cancel(void) {
    if (!stocks)
        return;
    if (stocks->quote_fd >= 0) {
        close(stocks->quote_fd);
        stocks->quote_fd = -1;
    }
    if (stocks->quote_pid > 0) {
        kill(stocks->quote_pid, SIGKILL);
        while (waitpid(stocks->quote_pid, NULL, 0) < 0 && errno == EINTR) {
        }
        stocks->quote_pid = 0;
    }
    stocks->quote_pending = 0;
}
static void stock_quote_expected(void) {
    stocks->quote_expected_count = 3;
    memcpy(stocks->quote_expected, stock_index_codes, sizeof(stock_index_codes));
    for (int i = 0; i < stocks->watch_count; i++) {
        int found = 0;
        for (int j = 0; j < stocks->quote_expected_count; j++)
            if (!strcmp(stocks->watch[i], stocks->quote_expected[j]))
                found = 1;
        if (!found && stocks->quote_expected_count < QUOTE_MAX_RECORDS)
            strcpy(stocks->quote_expected[stocks->quote_expected_count++], stocks->watch[i]);
    }
}
static void stock_quotes_start(uint64_t now) {
    stock_quotes_cancel();
    stocks->quote_request = 0;
    stocks->quote_next_fetch = now + 60000;
    stock_quote_expected();
    if (headless)
        return;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC)) {
        stocks->quote_failed = 1;
        stock_refresh_quotes(0);
        return;
    }
    int flags = fcntl(fds[0], F_GETFL);
    if (flags < 0 || fcntl(fds[0], F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fds[0]);
        close(fds[1]);
        stocks->quote_failed = 1;
        stock_refresh_quotes(0);
        return;
    }
    pid_t child = fork();
    if (child == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);
        int nullfd = open("/dev/null", O_WRONLY);
        if (nullfd >= 0) {
            dup2(nullfd, STDERR_FILENO);
            close(nullfd);
        }
        char *argv[QUOTE_MAX_RECORDS + 2];
        argv[0] = "hw-orb-quotes-fetch";
        for (int i = 0; i < stocks->quote_expected_count; i++)
            argv[i + 1] = stocks->quote_expected[i];
        argv[stocks->quote_expected_count + 1] = NULL;
        execv("/usr/local/libexec/hw-orb-quotes-fetch", argv);
        _exit(127);
    }
    close(fds[1]);
    if (child < 0) {
        close(fds[0]);
        stocks->quote_failed = 1;
        stock_refresh_quotes(0);
        return;
    }
    stocks->quote_pid = child;
    stocks->quote_fd = fds[0];
    stocks->quote_pending = 1;
    stocks->quote_failed = 0;
    stocks->quote_used = 0;
    stocks->quote_began = milliseconds();
    stock_refresh_quotes(0);
}
static int stock_quotes_drain(void) {
    if (stocks->quote_fd < 0)
        return 1;
    char b[1024];
    for (int loop = 0; loop < 16; loop++) {
        ssize_t n = read(stocks->quote_fd, b, sizeof(b));
        if (n > 0) {
            if (stocks->quote_used + (size_t)n > QUOTE_OUTPUT_MAX || memchr(b, 0, (size_t)n))
                return -1;
            memcpy(stocks->quote_output + stocks->quote_used, b, (size_t)n);
            stocks->quote_used += (size_t)n;
        } else if (n == 0) {
            close(stocks->quote_fd);
            stocks->quote_fd = -1;
            return 1;
        } else if (errno == EINTR)
            continue;
        else if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        else
            return -1;
    }
    return 0;
}
static int stock_quotes_accept(int clean_exit) {
    struct quote_batch incoming;
    stocks->quote_output[stocks->quote_used] = 0;
    int good = clean_exit &&
               quote_parse_batch(stocks->quote_output, stocks->quote_used, &incoming) &&
               quote_batch_matches(&incoming, stocks->quote_expected, stocks->quote_expected_count);
    stocks->quote_failed = !good;
    if (good) {
        stocks->quotes = incoming;
        if (stocks->quote_refreshes < UINT32_MAX)
            stocks->quote_refreshes++;
    }
    stock_refresh_quotes(good);
    return good;
}
static void stock_quotes_tick(uint64_t now) {
    if (stocks->quote_request || (!stocks->quote_pending && now >= stocks->quote_next_fetch)) {
        stock_quotes_start(now);
        now = milliseconds();
    }
    if (!stocks->quote_pending)
        return;
    int drained = stock_quotes_drain();
    int status = 0;
    pid_t done = waitpid(stocks->quote_pid, &status, WNOHANG);
    if (done == stocks->quote_pid) {
        stocks->quote_pid = 0;
        if (drained >= 0)
            drained = stock_quotes_drain();
        stock_quotes_cancel();
        stock_quotes_accept(drained == 1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    if (drained < 0 || (done < 0 && errno != EINTR) ||
        (now >= stocks->quote_began && now - stocks->quote_began > 20000)) {
        stock_quotes_cancel();
        stocks->quote_failed = 1;
        stock_refresh_quotes(0);
    }
}
static int stock_debug_state(char *out, size_t cap) {
    if (!stocks)
        return snprintf(out, cap, ",\"stock_active\":false");
    int valid[3] = {0};
    for (int i = 0; i < 3; i++) {
        const struct quote_record *q = stock_quote_find(stock_index_codes[i]);
        valid[i] = q && q->valid;
    }
    return snprintf(out, cap,
                    ",\"stock_active\":true,\"watch_count\":%d,\"selected_code\":\"%s\",\"kline_"
                    "count\":%d,\"stock_period\":%d,\"quote_count\":%d,\"quote_pending\":%s,"
                    "\"quote_failed\":%s,\"index_valid\":[%d,%d,%d],\"stock_dialog\":%s,\"selected_"
                    "bar\":%d,\"latest_bar\":\"%s\",\"stock_refreshes\":%u,\"quote_refreshes\":%u",
                    stocks->watch_count, stocks->watch_count ? stocks->watch[stocks->selected] : "",
                    stocks->data.count, stocks->interval, stocks->quotes.count,
                    stocks->quote_pending ? "true" : "false",
                    stocks->quote_failed ? "true" : "false", valid[0], valid[1], valid[2],
                    stocks->dialog ? "true" : "false", stocks->selected_bar,
                    stocks->data.count ? stocks->data.bars[stocks->data.count - 1].date : "",
                    stocks->refreshes, stocks->quote_refreshes);
}
