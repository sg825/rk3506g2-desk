#define HWORB_COMMAND_TEST
#include "receiver.c"
#include <assert.h>

/* Also exported by the shared-library build for Python's independent oracle. */
int command_test_validate(const char *s, size_t n, uint64_t now, uint64_t last_id) {
    struct command c;
    return command_parse(s, n, now, last_id, &c);
}
static unsigned checks;
static void expect(const char *s, uint64_t now, uint64_t last, int accepted) {
    struct command c = {0};
    int actual = command_parse(s, strlen(s), now, last, &c);
    checks++;
    if (actual != accepted) {
        fprintf(stderr, "Unexpected result %d: %s\n", actual, s);
        abort();
    }
    if (actual) {
        char output[128];
        size_t n = command_encode(output, sizeof(output), &c);
        assert(n && output[n - 1] == '\n');
        assert(!memchr(output, '\n', n - 1) && !memchr(output, '\r', n));
        struct command roundtrip;
        assert(command_parse(output, n, now, last, &roundtrip));
        assert(c.id == roundtrip.id && c.action == roundtrip.action && c.value == roundtrip.value &&
               !strcmp(c.track_id, roundtrip.track_id));
    }
}
int main(void) {
    static const char *valid[] = {
        "{\"id\":10000,\"action\":\"previous\"}",
        "{\"id\":10000,\"action\":\"next\"}",
        "{\"id\":10000,\"action\":\"play_pause\"}",
        "{\"id\":10000,\"action\":\"music_open\"}",
        "{\"id\":10000,\"action\":\"music_close\"}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":0}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":10000000000}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":42,\"track_id\":\"0123456789abcdef\"}",
        "{\"track_id\":\"0123456789ABCDEF\",\"id\":10000,\"action\":\"seek\",\"position_ms\":42}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":0}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":100}",
        " \t{\n\"volume_pct\" : 42,\r\n\"action\" : \"volume\",\"id\" : 10000 }\n"};
    for (size_t i = 0; i < sizeof(valid) / sizeof(*valid); i++)
        expect(valid[i], 10000, 9000, 1);
    static const char *invalid[] = {
        "",
        "{}",
        "[]",
        "null",
        "true",
        "{\"id\":10000}",
        "{\"action\":\"next\"}",
        "{\"id\":10000,\"action\":\"previous_next\"}",
        "{\"id\":10000,\"action\":\"NEXT\"}",
        "{\"id\":10000,\"action\":\"seek\"}",
        "{\"id\":10000,\"action\":\"volume\"}",
        "{\"id\":10000,\"action\":\"next\",\"position_ms\":1}",
        "{\"id\":10000,\"action\":\"volume\",\"position_ms\":1}",
        "{\"id\":10000,\"action\":\"seek\",\"volume_pct\":1}",
        "{\"id\":10000,\"action\":\"music_open\",\"volume_pct\":1}",
        "{\"id\":10000,\"action\":\"next\",\"track_id\":\"0123456789abcdef\"}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":42,\"track_id\":\"0123456789abcdef\"}",
        "{\"id\":10000,\"action\":\"seek\",\"track_id\":\"0123456789abcdef\"}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":42,\"track_id\":\"0123456789abcde\"}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":42,\"track_id\":\"0123456789abcdef0\"}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":42,\"track_id\":\"0123456789abcdeg\"}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":42,\"track_id\":1234567890123456}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":42,\"track_id\":null}",
        "{\"id\":10000,\"action\":\"seek\",\"track_id\":\"0123456789abcdef\",\"track_id\":"
        "\"0123456789abcdef\"}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":10000000001}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":101}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":-1}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":-0}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":1.0}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":1e1}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":NaN}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":Infinity}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":null}",
        "{\"id\":10000,\"action\":\"volume\",\"volume_pct\":true}",
        "{\"id\":10000,\"action\":\"seek\",\"position_ms\":\"42\"}",
        "{\"id\":10000,\"action\":\"next\",\"id\":10000}",
        "{\"id\":10000,\"action\":\"next\",\"action\":\"previous\"}",
        "{\"id\":10000,\"action\":\"next\",\"extra\":true}",
        "{\"id\":10000,\"action\":\"next\",\"nested\":{\"action\":\"next\"}}",
        "{\"id\":10000,\"action\":[\"next\"]}",
        "{\"id\":10000,\"action\":{\"next\":true}}",
        "{\"id\":10000,\"action\":\"n\\u0065xt\"}",
        "{\"\\u0069d\":10000,\"action\":\"next\"}",
        "{\"id\":10000,\"action\":\"next\\n\"}",
        "{\"id\":10000,\"action\":\"next\n\"}",
        "{\"id\":10000,\"action\":\"next\"}{}",
        "{\"id\":10000,\"action\":\"next\"}\n{\"id\":10001,\"action\":\"next\"}",
        "{\"id\":10000 \"action\":\"next\"}",
        "{\"id\" 10000,\"action\":\"next\"}",
        "{\"id\"::10000,\"action\":\"next\"}",
        "{,\"id\":10000,\"action\":\"next\"}",
        "{\"id\":10000,,\"action\":\"next\"}",
        "{\"id\":10000,\"action\":\"next\",}",
        "{id:10000,\"action\":\"next\"}",
        "{\"id\":+10000,\"action\":\"next\"}",
        "{\"id\":010000,\"action\":\"next\"}",
        "{\"id\":1e4,\"action\":\"next\"}",
        "{\"id\":10000.0,\"action\":\"next\"}",
        "{\"id\":\"10000\",\"action\":\"next\"}",
        "{\"id\":18446744073709551616,\"action\":\"next\"}",
        "{\"id\":-18446744073709541616,\"action\":\"next\"}"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        expect(invalid[i], 10000, 9000, 0);
    const char *id = "{\"id\":10000,\"action\":\"next\"}";
    expect(id, 10000, 10000, 0);
    expect(id, 10000, 10001, 0);
    expect(id, 9999, 0, 0);
    expect(id, 15000, 0, 1);
    expect(id, 15001, 0, 0);
    expect("{\"id\":0,\"action\":\"next\"}", 0, 0, 0);
    expect("{\"id\":18446744073709551615,\"action\":\"next\"}", UINT64_MAX, 0, 1);
    expect("{\"id\":18446744073709551615,\"action\":\"next\"}", 10000, 0, 0);
    struct command c;
    size_t length = strlen(id);
    for (size_t i = 0; i < length; i++) {
        assert(!command_parse(id, i, 10000, 0, &c));
        checks++;
    }
    char padded[514];
    memset(padded, ' ', sizeof(padded));
    memcpy(padded, id, length);
    assert(command_parse(padded, 512, 10000, 0, &c));
    checks++;
    assert(!command_parse(padded, 513, 10000, 0, &c));
    checks++;
    padded[length] = 0;
    assert(!command_parse(padded, length + 1, 10000, 0, &c));
    checks++;
    printf("command parser: %u schema, range, replay, framing and truncation checks passed\n",
           checks);
    return 0;
}
