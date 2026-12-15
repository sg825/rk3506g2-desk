#ifndef HW_ORB_VOICE_APP_H
#define HW_ORB_VOICE_APP_H
/* SPDX-License-Identifier: MIT - bounded voice conversation view.
 * The helper owns TLS, audio and credentials. This view owns no credentials,
 * records only after an explicit click, and closes its session on exit.
 */
#include <jsmn.h>
#include <dirent.h>
#define VOICE_USER_BYTES 2048
#define VOICE_REPLY_BYTES 4096
struct voice_status {
    char phase[32], user[VOICE_USER_BYTES + 1], assistant[VOICE_REPLY_BYTES + 1], error[384];
    int level;
};
struct voice_page {
    lv_timer_t *timer;
    lv_obj_t *phase, *detail, *you, *reply, *record, *cancel, *clear, *replay, *text_button, *meter;
    lv_obj_t *input_overlay, *input, *keyboard, *input_send, *input_cancel;
    pid_t command_pid;
    uint64_t command_began, record_began;
    struct voice_status status;
    char local_error[160];
};
static struct voice_page *voice;

static int voice_hex(unsigned char c) {
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}
static int voice_emit_utf8(char *out, size_t capacity, size_t *used, unsigned cp) {
    unsigned char bytes[4];
    unsigned n;
    if (cp < 0x80) {
        bytes[0] = (unsigned char)cp;
        n = 1;
    } else if (cp < 0x800) {
        bytes[0] = (unsigned char)(0xc0 | (cp >> 6));
        bytes[1] = (unsigned char)(0x80 | (cp & 63));
        n = 2;
    } else if (cp < 0x10000) {
        bytes[0] = (unsigned char)(0xe0 | (cp >> 12));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 6) & 63));
        bytes[2] = (unsigned char)(0x80 | (cp & 63));
        n = 3;
    } else if (cp <= 0x10ffff) {
        bytes[0] = (unsigned char)(0xf0 | (cp >> 18));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 12) & 63));
        bytes[2] = (unsigned char)(0x80 | ((cp >> 6) & 63));
        bytes[3] = (unsigned char)(0x80 | (cp & 63));
        n = 4;
    } else
        return 0;
    if (*used + n >= capacity)
        return 0;
    memcpy(out + *used, bytes, n);
    *used += n;
    out[*used] = 0;
    return 1;
}
static int voice_json_string(const char *json, const jsmntok_t *token, char *out, size_t capacity) {
    if (!capacity || token->type != JSMN_STRING)
        return 0;
    size_t used = 0;
    out[0] = 0;
    for (int p = token->start; p < token->end; p++) {
        unsigned cp = (unsigned char)json[p];
        if (cp == '\\') {
            if (++p >= token->end)
                return 0;
            cp = (unsigned char)json[p];
            if (cp == 'u') {
                cp = 0;
                for (int i = 0; i < 4; i++) {
                    if (++p >= token->end)
                        return 0;
                    int h = voice_hex((unsigned char)json[p]);
                    if (h < 0)
                        return 0;
                    cp = (cp << 4) | (unsigned)h;
                }
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (p + 6 >= token->end || json[++p] != '\\' || json[++p] != 'u')
                        return 0;
                    unsigned low = 0;
                    for (int i = 0; i < 4; i++) {
                        int h = voice_hex((unsigned char)json[++p]);
                        if (h < 0)
                            return 0;
                        low = (low << 4) | (unsigned)h;
                    }
                    if (low < 0xdc00 || low > 0xdfff)
                        return 0;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                } else if (cp >= 0xdc00 && cp <= 0xdfff)
                    return 0;
            } else if (cp == 'n' || cp == 'r')
                cp = '\n';
            else if (cp == 't')
                cp = ' ';
            else if (cp != '"' && cp != '\\' && cp != '/')
                return 0;
            if (cp == 0 || (cp < 32 && cp != '\n') || cp == 127 ||
                !voice_emit_utf8(out, capacity, &used, cp))
                return 0;
        } else {
            if (cp < 32 || cp == 127 || used + 1 >= capacity)
                return 0;
            out[used++] = (char)cp;
            out[used] = 0;
        }
    }
    return 1;
}
static int voice_status_parse(const char *json, struct voice_status *out) {
    jsmn_parser parser;
    jsmntok_t tokens[96];
    size_t length = strlen(json);
    if (!length || length >= 24576)
        return 0;
    jsmn_init(&parser);
    int count = jsmn_parse(&parser, json, length, tokens, 96);
    if (count < 1 || tokens[0].type != JSMN_OBJECT)
        return 0;
    for (int i = 0; i < tokens[0].start; i++)
        if (!isspace((unsigned char)json[i]))
            return 0;
    for (size_t i = (size_t)tokens[0].end; i < length; i++)
        if (!isspace((unsigned char)json[i]))
            return 0;
    struct voice_status candidate = {0};
    int seen = 0;
    for (int i = 1; i < count && tokens[i].start < tokens[0].end;) {
        if (tokens[i].type != JSMN_STRING || i + 1 >= count)
            return 0;
        const jsmntok_t *key = &tokens[i], *value = &tokens[i + 1];
        char name[40];
        if (!voice_json_string(json, key, name, sizeof(name)))
            return 0;
        int bit = !strcmp(name, "phase")       ? 1
                  : !strcmp(name, "user")      ? 2
                  : !strcmp(name, "assistant") ? 4
                  : !strcmp(name, "error")     ? 8
                  : !strcmp(name, "level")     ? 16
                                               : 0;
        if (bit && (seen & bit))
            return 0;
        seen |= bit;
        if (bit == 1 && !voice_json_string(json, value, candidate.phase, sizeof(candidate.phase)))
            return 0;
        if (bit == 2 && !voice_json_string(json, value, candidate.user, sizeof(candidate.user)))
            return 0;
        if (bit == 4 &&
            !voice_json_string(json, value, candidate.assistant, sizeof(candidate.assistant)))
            return 0;
        if (bit == 8 && !voice_json_string(json, value, candidate.error, sizeof(candidate.error)))
            return 0;
        if (bit == 16) {
            char b[12];
            int n = value->end - value->start;
            if (value->type != JSMN_PRIMITIVE || n < 1 || n > 3)
                return 0;
            memcpy(b, json + value->start, (size_t)n);
            b[n] = 0;
            for (int k = 0; k < n; k++)
                if (!isdigit((unsigned char)b[k]))
                    return 0;
            candidate.level = atoi(b);
            if (candidate.level > 100)
                return 0;
        }
        int end = value->end;
        i += 2;
        while (i < count && tokens[i].start < end)
            i++;
    }
    if (!(seen & 1) || !candidate.phase[0])
        return 0;
    *out = candidate;
    return 1;
}
static int voice_busy_phase(const char *phase) {
    return !strcmp(phase, "recording") || !strcmp(phase, "transcribing") ||
           !strcmp(phase, "thinking") || !strcmp(phase, "speaking") || !strcmp(phase, "connecting");
}
static const char *voice_phase_name(const char *phase) {
    if (!strcmp(phase, "recording"))
        return "正在聆听，再点一次发送";
    if (!strcmp(phase, "transcribing"))
        return "正在识别语音";
    if (!strcmp(phase, "thinking"))
        return "正在思考回答";
    if (!strcmp(phase, "speaking"))
        return "正在播放回答";
    if (!strcmp(phase, "connecting"))
        return "正在连接语音服务";
    if (!strcmp(phase, "error"))
        return "暂未完成，请查看提示";
    if (!strcmp(phase, "done"))
        return "回答完成，可以继续说话";
    return "准备就绪，点击开始说话";
}
static const char *voice_error_name(const char *code) {
    static const struct {
        const char *code, *text;
    } messages[] = {
        {"mic_zero", "未收到麦克风信号，请检查麦克风供电和焊接"},
        {"mic_quiet", "录音声音太小或时间太短，请靠近麦克风说话"},
        {"mic_open", "无法打开麦克风，请关闭声音动效后重试"},
        {"mic_format", "麦克风采样格式不可用，请检查音频驱动"},
        {"mic_start", "麦克风未能开始采样，请返回后重试"},
        {"mic_read", "麦克风采样中断，请检查音频连接后重试"},
        {"speaker_open", "无法打开扬声器，文字回答仍可查看"},
        {"speaker_format", "扬声器播放格式不可用，文字回答仍可查看"},
        {"speaker_write", "扬声器播放中断，文字回答仍可查看"},
        {"speaker_timeout", "扬声器播放超时，请检查音频驱动后重试"},
        {"key_missing", "尚未配置 API Key，请配置独立密钥文件"},
        {"tls_certificate", "安全证书验证失败，请检查系统时间和证书；需可访问 OpenAI 的网络"},
        {"network_dns", "域名解析失败，请检查 Wi-Fi 和 DNS；需可访问 OpenAI 的网络"},
        {"network_timeout", "连接超时，请使用可访问 OpenAI 的网络"},
        {"network_connect", "连接失败，请使用可访问 OpenAI 的网络"},
        {"network_send", "发送中断，请使用可访问 OpenAI 的网络后重试"},
        {"api_auth", "API Key 无效或已失效，请更换独立配置中的密钥"},
        {"api_region_or_permission", "API 区域或权限受限，请检查账户权限和网络"},
        {"api_quota", "API 额度不足或请求过快，请检查账户额度后重试"},
        {"api_model", "请检查模型配置和账户权限"},
        {"api_handshake", "语音服务握手失败，请检查网络后重试"},
        {"api_protocol", "语音服务返回格式异常，请稍后重试"},
        {"api_request", "语音服务未接受请求，请检查模型配置后重试"},
        {"api_response_failed", "语音服务未能完成回答，请稍后重试"},
        {"answer_limit", "本次回答超过长度限制，请缩短问题后重试"},
        {"answer_empty", "暂时没有可播放的回答，请先发起一次对话"},
        {"worker_start", "无法启动语音任务，请关闭其他应用后重试"},
        {"worker_failed", "语音任务意外结束，请返回后重试"},
        {"memory", "可用内存不足，请关闭其他应用后重试"},
        {"test_wav_format", "测试音频格式不可用，请重新准备测试文件"}};
    if (!code || !code[0])
        return "";
    for (unsigned i = 0; i < sizeof(messages) / sizeof(messages[0]); i++)
        if (!strcmp(code, messages[i].code))
            return messages[i].text;
    return "语音服务暂不可用，请检查网络和音频连接后重试";
}
static void voice_enable(lv_obj_t *obj, int enabled) {
    if (enabled)
        lv_obj_remove_state(obj, LV_STATE_DISABLED);
    else
        lv_obj_add_state(obj, LV_STATE_DISABLED);
}
static pid_t voice_spawn(const char *command, const char *text) {
    char owner[32];
    snprintf(owner, sizeof(owner), "%ld", (long)getpid());
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        if (fd > 2)
            close(fd);
    }
    if (text) {
        /* Keep user input out of process listings. This bounded write fits
         * in one Linux pipe record even before the helper starts reading. */
        int pipefd[2];
        size_t length = strlen(text);
        if (!length || length > VOICE_USER_BYTES || pipe(pipefd) < 0)
            _exit(126);
        if (write(pipefd[1], text, length) != (ssize_t)length ||
            dup2(pipefd[0], STDIN_FILENO) < 0)
            _exit(126);
        close(pipefd[1]);
        if (pipefd[0] != STDIN_FILENO)
            close(pipefd[0]);
    }
    DIR *dir = opendir("/proc/self/fd");
    if (!dir)
        _exit(126);
    int keep = dirfd(dir);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        char *end;
        long n = strtol(entry->d_name, &end, 10);
        if (!*end && n > 2 && n != keep)
            close((int)n);
    }
    closedir(dir);
    if (!strcmp(command, "open"))
        execl("/usr/local/libexec/hw-orb-voice", "hw-orb-voice", command, owner, (char *)NULL);
    else
        execl("/usr/local/libexec/hw-orb-voice", "hw-orb-voice", command, (char *)NULL);
    _exit(127);
}
static void voice_command(const char *command, const char *text) {
    if (!voice || voice->command_pid > 0)
        return;
    voice->local_error[0] = 0;
    if (headless)
        return;
    pid_t pid = voice_spawn(command, text);
    if (pid < 0)
        snprintf(voice->local_error, sizeof(voice->local_error), "无法启动语音任务，请重试");
    else {
        voice->command_pid = pid;
        voice->command_began = milliseconds();
    }
}
static void voice_restore_focus(void) {
    lv_group_remove_all_objs(focus);
    lv_obj_t *controls[] = {voice->record, voice->cancel, voice->clear, voice->replay,
                            voice->text_button};
    for (int i = 0; i < 5; i++)
        lv_group_add_obj(focus, controls[i]);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(voice->text_button);
}
static void voice_input_close(void) {
    if (!voice || !voice->input_overlay)
        return;
    if (pressed_target) {
        lv_obj_remove_state(pressed_target, LV_STATE_PRESSED);
        pressed_target = NULL;
    }
    lv_group_remove_all_objs(focus);
    lv_obj_delete(voice->input_overlay);
    voice->input_overlay = voice->input = voice->keyboard = voice->input_send =
        voice->input_cancel = NULL;
    voice_restore_focus();
}
static void voice_input_send(lv_event_t *event) {
    (void)event;
    if (!voice || !voice->input)
        return;
    const char *text = lv_textarea_get_text(voice->input);
    if (!text[0] || voice_busy_phase(voice->status.phase) || voice->command_pid)
        return;
    voice_command("text", text);
    voice_input_close();
}
static void voice_keyboard_event(lv_event_t *event) {
    if (lv_event_get_code(event) == LV_EVENT_READY)
        voice_input_send(event);
    else if (lv_event_get_code(event) == LV_EVENT_CANCEL)
        voice_input_close();
}
static void voice_input_cancel(lv_event_t *event) {
    (void)event;
    voice_input_close();
}
static void voice_input_open(void) {
    if (!voice || voice->input_overlay || voice_busy_phase(voice->status.phase) ||
        voice->command_pid)
        return;
    if (pressed_target) {
        lv_obj_remove_state(pressed_target, LV_STATE_PRESSED);
        pressed_target = NULL;
    }
    lv_group_remove_all_objs(focus);
    voice->input_overlay = panel(app->root, 10, 54, 940, 296, 0xede0c3, 12);
    lv_obj_set_style_border_width(voice->input_overlay, 2, 0);
    lv_obj_set_style_border_color(voice->input_overlay, lv_color_hex(0x99744f), 0);
    label(voice->input_overlay, 16, 10, 680, "文字对话 · 输入后点击发送", &orb_font20, 0x513b29);
    voice->input = lv_textarea_create(voice->input_overlay);
    lv_obj_remove_style_all(voice->input);
    lv_obj_set_pos(voice->input, 16, 46);
    lv_obj_set_size(voice->input, 690, 52);
    lv_obj_set_style_bg_color(voice->input, lv_color_hex(0xfff9eb), 0);
    lv_obj_set_style_bg_opa(voice->input, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(voice->input, &orb_font20, 0);
    lv_obj_set_style_text_color(voice->input, lv_color_hex(0x513b29), 0);
    lv_obj_set_style_pad_all(voice->input, 12, 0);
    lv_textarea_set_one_line(voice->input, true);
    lv_textarea_set_max_length(voice->input, 256);
    lv_textarea_set_placeholder_text(voice->input, "Ask me anything...");
    voice->input_send = button(voice->input_overlay, 720, 46, 96, 50, "发送", 0x756246);
    lv_obj_add_event_cb(voice->input_send, voice_input_send, LV_EVENT_CLICKED, NULL);
    voice->input_cancel = button(voice->input_overlay, 826, 46, 96, 50, "取消", 0x9b7d58);
    lv_obj_add_event_cb(voice->input_cancel, voice_input_cancel, LV_EVENT_CLICKED, NULL);
    voice->keyboard = lv_keyboard_create(voice->input_overlay);
    lv_obj_set_pos(voice->keyboard, 16, 108);
    lv_obj_set_size(voice->keyboard, 906, 176);
    lv_obj_set_style_bg_color(voice->keyboard, lv_color_hex(0xddccb0), 0);
    lv_obj_set_style_text_color(voice->keyboard, lv_color_hex(0x513b29), 0);
    lv_keyboard_set_textarea(voice->keyboard, voice->input);
    lv_obj_add_event_cb(voice->keyboard, voice_keyboard_event, LV_EVENT_ALL, NULL);
    lv_group_add_obj(focus, voice->input);
    lv_group_add_obj(focus, voice->keyboard);
    lv_group_add_obj(focus, voice->input_send);
    lv_group_add_obj(focus, voice->input_cancel);
    lv_group_focus_obj(voice->input);
}
static void voice_action(lv_event_t *event) {
    if (!voice || voice->command_pid)
        return;
    intptr_t action = (intptr_t)lv_event_get_user_data(event);
    int busy = voice_busy_phase(voice->status.phase);
    if ((action == 0 && busy && strcmp(voice->status.phase, "recording")) ||
        (action == 1 && !busy) || (action >= 2 && busy) ||
        (action == 3 && !voice->status.assistant[0]))
        return;
    if (action == 0)
        voice_command(!strcmp(voice->status.phase, "recording") ? "stop" : "start", NULL);
    else if (action == 1)
        voice_command("cancel", NULL);
    else if (action == 2)
        voice_command("clear", NULL);
    else if (action == 3)
        voice_command("replay", NULL);
    else
        voice_input_open();
}
static void voice_poll(lv_timer_t *timer) {
    (void)timer;
    if (!voice)
        return;
    if (voice->command_pid > 0) {
        int status = 0;
        pid_t done = waitpid(voice->command_pid, &status, WNOHANG);
        if (done == voice->command_pid) {
            voice->command_pid = 0;
            if (!WIFEXITED(status) || WEXITSTATUS(status))
                snprintf(voice->local_error, sizeof(voice->local_error),
                         "操作未完成，请重试或返回后重新进入");
        } else if (done < 0 && errno != EINTR) {
            voice->command_pid = 0;
        } else if (milliseconds() - voice->command_began > 3000) {
            kill(voice->command_pid, SIGKILL);
            while (waitpid(voice->command_pid, NULL, 0) < 0 && errno == EINTR) {
            }
            voice->command_pid = 0;
            snprintf(voice->local_error, sizeof(voice->local_error), "语音控制超时，请返回后重试");
        }
    }
    if (!headless) {
        char json[24576];
        struct voice_status status;
        if (read_text("/run/hw-orb-voice/status.json", json, sizeof(json)) > 0 &&
            voice_status_parse(json, &status)) {
            if (strcmp(voice->status.phase, "recording") && !strcmp(status.phase, "recording"))
                voice->record_began = milliseconds();
            voice->status = status;
        }
    }
    int recording = !strcmp(voice->status.phase, "recording"),
        busy = voice_busy_phase(voice->status.phase), command = voice->command_pid > 0;
    label_text(voice->phase,
               voice->local_error[0] ? "请检查语音服务" : voice_phase_name(voice->status.phase));
    label_text(voice->you,
               voice->status.user[0]
                   ? voice->status.user
                   : "你的话会显示在这里\n\n点击「开始说话」，说完后再点「结束并发送」。");
    label_text(voice->reply, voice->status.assistant[0] ? voice->status.assistant
                             : voice->status.error[0]
                                 ? voice_error_name(voice->status.error)
                                 : "你好，我是你的语音助手。\n\n可以问问题、聊想法，也可以使用文字"
                                   "对话。回答会显示在这里，并通过扬声器播放。");
    char detail[384];
    if (voice->local_error[0])
        snprintf(detail, sizeof(detail), "%s", voice->local_error);
    else if (voice->status.error[0])
        snprintf(detail, sizeof(detail), "%s", voice_error_name(voice->status.error));
    else if (recording)
        snprintf(detail, sizeof(detail), "录音 %02u 秒 · 说完后点击结束并发送",
                 (unsigned)((milliseconds() - voice->record_began) / 1000));
    else
        snprintf(detail, sizeof(detail), "录音和文字会发送至 OpenAI · 声音由 AI 生成");
    label_text(voice->detail, detail);
    label_text(lv_obj_get_child(voice->record, 0), recording ? "结束并发送" : "开始说话");
    lv_bar_set_value(voice->meter, recording ? voice->status.level : 0, LV_ANIM_OFF);
    voice_enable(voice->record, (!busy || recording) && !command);
    voice_enable(voice->cancel, busy && !command);
    voice_enable(voice->clear, !busy && !command);
    voice_enable(voice->replay, !busy && !command && voice->status.assistant[0]);
    voice_enable(voice->text_button, !busy && !command);
}
static void voice_create(void) {
    voice = calloc(1, sizeof(*voice));
    if (!voice)
        abort();
    snprintf(voice->status.phase, sizeof(voice->status.phase), "idle");
    lv_obj_set_style_bg_color(app->root, lv_color_hex(0xe7d8bc), 0);
    app->back = button(app->root, 16, 12, 76, 36, "返回", 0x806446);
    lv_obj_add_event_cb(app->back, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)HOME);
    label(app->root, 112, 12, 300, "语音助手", &orb_font26, 0x513b29);
    voice->phase = label(app->root, 430, 22, 508, "准备就绪，点击开始说话", &orb_font16, 0x806446);
    lv_obj_set_style_text_align(voice->phase, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_t *card = panel(app->root, 16, 62, 302, 208, 0xf5ecd8, 12);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0xb89b74), 0);
    label(card, 16, 12, 270, "你说", &orb_font20, 0x765434);
    lv_obj_t *scroll = panel(card, 16, 48, 270, 112, 0xf5ecd8, 0);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_AUTO);
    voice->you = label(scroll, 0, 0, 260, "", &orb_font16, 0x665342);
    voice->meter = lv_bar_create(card);
    lv_obj_remove_style_all(voice->meter);
    lv_obj_set_pos(voice->meter, 16, 184);
    lv_obj_set_size(voice->meter, 270, 7);
    lv_bar_set_range(voice->meter, 0, 100);
    lv_obj_set_style_bg_color(voice->meter, lv_color_hex(0xd8c7a7), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(voice->meter, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(voice->meter, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(voice->meter, lv_color_hex(0x71816a), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(voice->meter, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(voice->meter, 4, LV_PART_INDICATOR);
    card = panel(app->root, 332, 62, 612, 208, 0xf7efdf, 12);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0xb89b74), 0);
    label(card, 18, 12, 570, "助手回答  /  AI VOICE", &orb_font20, 0x765434);
    scroll = panel(card, 18, 49, 574, 143, 0xf7efdf, 0);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_AUTO);
    voice->reply = label(scroll, 0, 0, 562, "", &orb_font20, 0x513b29);
    voice->detail = label(app->root, 20, 274, 920, "", &orb_font16, 0x806446);
    lv_label_set_long_mode(voice->detail, LV_LABEL_LONG_DOT);
    lv_obj_set_height(voice->detail, 22);
    voice->record = button(app->root, 16, 307, 228, 40, "开始说话", 0x756246);
    voice->cancel = button(app->root, 258, 307, 154, 40, "停止回答", 0x9b7d58);
    voice->replay = button(app->root, 426, 307, 154, 40, "再听一次", 0x9b7d58);
    voice->clear = button(app->root, 594, 307, 154, 40, "清空对话", 0x9b7d58);
    voice->text_button = button(app->root, 762, 307, 182, 40, "文字对话", 0x9b7d58);
    lv_obj_t *controls[] = {voice->record, voice->cancel, voice->clear, voice->replay,
                            voice->text_button};
    for (int i = 0; i < 5; i++) {
        lv_obj_set_style_bg_color(controls[i], lv_color_hex(0xb7a88c), LV_STATE_DISABLED);
        lv_obj_set_style_text_opa(controls[i], 120, LV_STATE_DISABLED);
        lv_obj_add_event_cb(controls[i], voice_action, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_group_add_obj(focus, controls[i]);
    }
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(voice->record);
    voice_command("open", NULL);
    voice->timer = lv_timer_create(voice_poll, 100, NULL);
    voice_poll(NULL);
}
static void voice_destroy(void) {
    if (!voice)
        return;
    if (voice->timer)
        lv_timer_delete(voice->timer);
    if (voice->command_pid > 0) {
        kill(voice->command_pid, SIGKILL);
        while (waitpid(voice->command_pid, NULL, 0) < 0 && errno == EINTR) {
        }
    }
    if (!headless) {
        pid_t child = voice_spawn("close", NULL);
        if (child > 0) {
            for (int i = 0; i < 150; i++) {
                pid_t done = waitpid(child, NULL, WNOHANG);
                if (done == child || done < 0) {
                    child = 0;
                    break;
                }
                usleep(5000);
            }
            if (child > 0) {
                kill(child, SIGKILL);
                while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
                }
            }
        }
    }
    memset(voice, 0, sizeof(*voice));
    free(voice);
    voice = NULL;
}
static int voice_self_test(void) {
    struct voice_status s;
    if (!voice_status_parse(
            "{\"phase\":\"recording\",\"user\":\"你好\\n测试\",\"assistant\":\"\\u4f60\\u597d "
            "\\ud83d\\ude00\",\"level\":71,\"error\":\"\",\"id\":1}",
            &s) ||
        strcmp(s.phase, "recording") || strcmp(s.user, "你好\n测试") ||
        strcmp(s.assistant, "你好 😀") || s.level != 71)
        return 1;
    if (voice_status_parse("{\"phase\":\"idle\",\"phase\":\"speaking\"}", &s) ||
        voice_status_parse("{\"phase\":\"idle\",\"level\":101}", &s) ||
        voice_status_parse("{\"phase\":\"idle\"}trailing", &s))
        return 2;
    if (voice_status_parse("{\"phase\":\"idle\",\"user\":\"\\u0000\"}", &s) ||
        voice_status_parse("{\"phase\":\"idle\",\"user\":\"\\ud800x\"}", &s))
        return 3;
    if (!voice_busy_phase("recording") || !voice_busy_phase("thinking") ||
        voice_busy_phase("done") || strcmp(voice_phase_name("transcribing"), "正在识别语音"))
        return 4;
    if (strcmp(voice_error_name("mic_zero"), "未收到麦克风信号，请检查麦克风供电和焊接") ||
        !strstr(voice_error_name("network_connect"), "OpenAI") ||
        !strstr(voice_error_name("api_auth"), "密钥") ||
        !strstr(voice_error_name("api_quota"), "额度") ||
        strstr(voice_error_name("secret-unknown-value"), "secret"))
        return 5;
    return 0;
}
static int voice_ui_self_test(void) {
    if (!headless || !voice || !landscape || !voice->timer || voice->command_pid)
        return 1;
    unsigned objects = object_count(app->root);
    voice_poll(NULL);
    if (lv_obj_has_state(voice->record, LV_STATE_DISABLED) ||
        !lv_obj_has_state(voice->cancel, LV_STATE_DISABLED) ||
        !lv_obj_has_state(voice->replay, LV_STATE_DISABLED))
        return 2;
    snprintf(voice->status.phase, sizeof(voice->status.phase), "recording");
    voice->status.level = 67;
    voice->record_began = milliseconds();
    voice_poll(NULL);
    if (strcmp(lv_label_get_text(lv_obj_get_child(voice->record, 0)), "结束并发送") ||
        lv_obj_has_state(voice->record, LV_STATE_DISABLED) ||
        lv_obj_has_state(voice->cancel, LV_STATE_DISABLED) ||
        !lv_obj_has_state(voice->clear, LV_STATE_DISABLED) ||
        !lv_obj_has_state(voice->text_button, LV_STATE_DISABLED) ||
        lv_bar_get_value(voice->meter) != 67)
        return 3;
    voice_input_open();
    if (voice->input_overlay)
        return 4;
    snprintf(voice->status.phase, sizeof(voice->status.phase), "thinking");
    voice_poll(NULL);
    if (!lv_obj_has_state(voice->record, LV_STATE_DISABLED) ||
        lv_obj_has_state(voice->cancel, LV_STATE_DISABLED) || lv_bar_get_value(voice->meter))
        return 5;
    snprintf(voice->status.phase, sizeof(voice->status.phase), "done");
    snprintf(voice->status.user, sizeof(voice->status.user), "测试对话");
    snprintf(voice->status.assistant, sizeof(voice->status.assistant),
             "这是回答。\n可以继续提问。");
    voice_poll(NULL);
    if (strcmp(lv_label_get_text(voice->you), voice->status.user) ||
        strcmp(lv_label_get_text(voice->reply), voice->status.assistant) ||
        lv_obj_has_state(voice->replay, LV_STATE_DISABLED))
        return 6;
    for (int i = 0; i < 25; i++) {
        voice_input_open();
        if (!voice->input_overlay || !voice->input || !voice->keyboard ||
            lv_group_get_focused(focus) != voice->input || lv_group_get_obj_count(focus) != 4)
            return 7;
        voice_input_send(NULL);
        if (!voice->input_overlay)
            return 8;
        lv_textarea_set_text(voice->input, "Hello 你好");
        pressed_target = voice->input;
        lv_obj_add_state(pressed_target, LV_STATE_PRESSED);
        if (i % 2)
            voice_input_send(NULL);
        else
            voice_input_cancel(NULL);
        if (voice->input_overlay || voice->input || voice->keyboard || voice->command_pid ||
            pressed_target || object_count(app->root) != objects ||
            lv_group_get_focused(focus) != voice->text_button || lv_group_get_obj_count(focus) != 6)
            return 9;
    }
    memset(&voice->status, 0, sizeof(voice->status));
    snprintf(voice->status.phase, sizeof(voice->status.phase), "idle");
    voice_poll(NULL);
    lv_obj_update_layout(app->root);
    lv_obj_t *controls[] = {voice->record, voice->cancel, voice->clear, voice->replay,
                            voice->text_button};
    for (int i = 0; i < 5; i++)
        if (lv_obj_get_x(controls[i]) < 0 ||
            lv_obj_get_x(controls[i]) + lv_obj_get_width(controls[i]) > 960 ||
            lv_obj_get_y(controls[i]) + lv_obj_get_height(controls[i]) > 360 ||
            lv_obj_get_height(lv_obj_get_child(controls[i], 0)) > lv_obj_get_height(controls[i]))
            return 10;
    return object_count(app->root) != objects;
}
#endif
