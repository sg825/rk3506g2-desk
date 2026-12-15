#include "../quote-data.h"
#include <stdio.h>
static int rejected_unchanged(const char *text, size_t size) {
    struct quote_batch out;
    memset(&out, 0x5a, sizeof out);
    unsigned char saved[sizeof out];
    memcpy(saved, &out, sizeof out);
    return !quote_parse_batch(text, size, &out) && !memcmp(saved, &out, sizeof out);
}
int main(void) {
    const char *good = "Q1\t2\nQ\tsh000001\t测试甲\t1\t1010000\t1000000\t10000\t10000\t1609459200\n"
                       "Q\tsz399001\t测试乙\t0\t0\t0\t0\t0\t0\nEND\t2\n";
    struct quote_batch batch;
    if (!quote_parse_batch(good, strlen(good), &batch) || batch.count != 2 || batch.quotes[1].valid)
        return 1;
    for (size_t i = 0; i < strlen(good); ++i)
        if (!rejected_unchanged(good, i))
            return 1;
    const char *bad[] = {
        "Q1\t1\nQ\tsh000001\tX\t1\t10\t10\t0\t0\t0\nEND\t1\n",
        "Q1\t1\nQ\tsh000001\tX\t0\t10\t0\t0\t0\t0\nEND\t1\n",
        "Q1\t1\nQ\tsh000001\tX\t2\t0\t0\t0\t0\t0\nEND\t1\n",
        "Q1\t1\nQ\tsh000001\tX\t1\t100000\t100000\t3000\t0\t1609459200\nEND\t1\n",
        "Q1\t1\nQ\tsh000001\tX\t1\t100000\t100000\t0\t3000\t1609459200\nEND\t1\n",
        "Q1\t1\nQ\tsh000001\tX\t0\t0\t0\t0\t0\t0\nEND\t2\n",
        "Q1\t1\nQ\tsh000001\tX\t0\t0\t0\t0\t0\t0\nEND\t1\nextra\n",
        "Q1\t2\nQ\tsh000001\tX\t0\t0\t0\t0\t0\t0\nQ\tsh000001\tY\t0\t0\t0\t0\t0\t0\nEND\t2\n",
        "Q1\t1\nQ\tsh000001\t\xc0\xaf\t0\t0\t0\t0\t0\t0\nEND\t1\n",
        "Q1\t1\nQ\tsh000001\tX\t0\t0\t0\t0\t0\t99999999999999\nEND\t1\n"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        if (!rejected_unchanged(bad[i], strlen(bad[i])))
            return 1;
    const char codes[][9] = {"sz399001", "sh000001"}, dup[][9] = {"sh000001", "sh000001"};
    if (!quote_batch_matches(&batch, codes, 2) || quote_batch_matches(&batch, dup, 2))
        return 1;
    puts("quote multirow atomicity/truncation/END/identity/UTF8/numeric tests passed");
    return 0;
}
