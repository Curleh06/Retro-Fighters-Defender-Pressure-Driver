/* Standalone C11 fixture. Compile with no WDK or driver installation.
 * Optional --stream replays 27-byte USB interrupt payloads from stdin. */
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "protocol.h"

#define TEST(condition) do { if (!(condition)) { \
    fprintf(stderr, "Failure on line %d: %s\n", __LINE__, #condition); \
    exit(EXIT_FAILURE); } } while (0)

static const unsigned char resting[27] = {
    0,0,8,127,128,127,128,0,0,0,0,0,0,0,0,0,0,0,0,0,2,128,1,0,2,0,2
};

static void test_square(void)
{
    /* Consecutive Square measurements from the original dongle in
     * CircumSpector/Research, Retro Fighters Defender/RFD_-_Dinput_Analog.pcapng */
    static const unsigned char squeeze[] = {
        39,64,122,199,243,255,252,225,166,123,77,45,34,21
    };
    unsigned char raw[27];
    RF_REPORTS pair, reset;
    size_t i;
    memcpy(raw, resting, sizeof(raw));
    rf_neutral(&reset);
    TEST(rf_convert(raw, sizeof(raw), &pair));
    TEST(memcmp(&pair, &reset, sizeof(pair)) == 0);
    TEST(sizeof(rf_report_descriptor) == 120);
    TEST(sizeof(pair) == 61);
    TEST(pair.input[3] == 8 && pair.input[8] == 255 && pair.input[11] == 255);
    TEST(pair.feature[0] == 0 && pair.feature[1] == 63 && pair.feature[30] == 239);
    TEST(pair.feature[45] == 113 && pair.feature[46] == 2);
    raw[0] = 8;
    for (i = 0; i < sizeof(squeeze); ++i) {
        raw[14] = squeeze[i];
        TEST(rf_convert(raw, sizeof(raw), &pair));
        TEST(pair.input[0] == 8);
        TEST(pair.feature[3] == 128);
        TEST(pair.feature[25] == squeeze[i]);
        TEST(pair.feature[24] == 0);
    }
    TEST(rf_convert(resting, sizeof(resting), &pair));
    TEST(!memcmp(&pair, &reset, sizeof(pair)));
    for (i = 0; i < 65; ++i) {
        if (i != 27) TEST(!rf_convert(raw, i, &pair));
    }
    TEST(!rf_convert(NULL, 27, &pair));
    TEST(!rf_convert(raw, 27, NULL));
    TEST(!memcmp(&pair, &reset, sizeof(pair)));
}

static void test_all_pressures(void)
{
    /* Receiver index 7..18 to DS3 pressure byte. */
    static const unsigned char dst[12] = { 15,17,14,16,22,23,24,25,20,21,18,19 };
    static const unsigned char hats[4] = { 2,6,0,4 };
    static const unsigned char dpad[4] = { 32,128,16,64 };
    static const unsigned char buttons[8] = { 16,32,64,128,4,8,1,2 };
    unsigned char b[27];
    int index, p, k;
    for (index = 0; index < 12; ++index) {
        for (p = 0; p <= 255; ++p) {
            RF_REPORTS reports;
            memcpy(b, resting, sizeof(b));
            b[index+7] = (unsigned char)p;
            if (p && index < 4) b[2] = hats[index];
            if (p >= 32 && index >= 4) b[0] = (unsigned char)(1u << (index-4));
            TEST(rf_convert(b, sizeof(b), &reports));
            for (k = 14; k <= 25; ++k) {
                TEST(reports.feature[k] == (dst[index] == k ? p : 0));
            }
            TEST(reports.feature[2] == (p && index < 4 ? dpad[index] : 0));
            TEST(reports.feature[3] == (p && index >= 4 ? buttons[index-4] : 0));
            TEST(reports.input[8] == (index == 5 ? 255-p : 255));
            TEST(reports.input[9] == (index == 6 ? 255-p : 255));
            TEST(reports.input[10] == (index == 10 ? 255-p : 255));
            TEST(reports.input[11] == (index == 11 ? 255-p : 255));
        }
    }
}

static void test_buttons(void)
{
    static const unsigned char ds3hat[16] = { 16,48,32,96,64,192,128,144,0,0,0,0,0,0,0,0 };
    static const unsigned char special[5] = { 1,8,2,4,0 };
    static const unsigned char joystick[5] = { 2,1,4,8,16 };
    RF_REPORTS r;
    unsigned char b[27];
    int i;
    memcpy(b, resting, sizeof(b));
    for (i = 0; i < 16; ++i) {
        b[2] = (unsigned char)(i | 0xF0);
        TEST(rf_convert(b, sizeof(b), &r));
        TEST(r.feature[2] == ds3hat[i]);
        TEST(r.input[3] == (i < 8 ? i : 8));
    }
    b[2] = 8;
    for (i = 0; i < 5; ++i) {
        b[1] = (unsigned char)((1u << i) | 0xE0);
        TEST(rf_convert(b, sizeof(b), &r));
        TEST(r.feature[2] == special[i] && r.feature[4] == (i == 4));
        TEST(r.input[1] == joystick[i]);
    }
    b[0] = 0xFF;
    b[1] = 0;
    b[3] = 0; b[4] = 255; b[5] = 127; b[6] = 128;
    memset(b + 11, 49, 8);
    TEST(rf_convert(b, sizeof(b), &r));
    TEST(r.feature[3] == 255 && r.input[0] == 255);
    TEST(r.feature[6] == 0 && r.feature[7] == 255 && r.feature[8] == 128 && r.feature[9] == 128);
    TEST(!memcmp(r.feature + 6, r.input + 4, 4));
    for (i = 18; i < 26; ++i) TEST(r.feature[i] == 49);
}

static void test_rumble(void)
{
    unsigned char pkt[48] = { 2,0,0,0,255,1,255,131 };
    unsigned char usb[8] = { 0 };
    static const unsigned char active[8] = { 2,8,255,131,255,0,0,0 };
    static const unsigned char stop[8] = { 2,8,0,0,255,0,0,0 };
    TEST(rf_rumble(pkt, sizeof(pkt), usb));
    TEST(!memcmp(usb, active, 8));
    pkt[5] = pkt[7] = 0;
    TEST(rf_rumble(pkt, 8, usb));
    TEST(!memcmp(usb, stop, 8));
    TEST(!rf_rumble(pkt, 7, usb));
    TEST(!rf_rumble(pkt, 49, usb));
    TEST(!rf_rumble(NULL, 48, usb));
    TEST(!rf_rumble(pkt, 48, NULL));
    pkt[0] = 1;
    TEST(!rf_rumble(pkt, sizeof(pkt), usb));
    TEST(!memcmp(usb, stop, 8));
}

static void replay(void)
{
    unsigned char b[27];
    size_t count = 0, n;
    int seen[256] = { 0 };
    int distinct = 0;
#ifdef _WIN32
    TEST(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    while ((n = fread(b, 1, sizeof(b), stdin)) != 0) {
        RF_REPORTS s;
        TEST(rf_convert(b, n, &s));
        TEST(s.feature[14]==b[9] && s.feature[15]==b[7] && s.feature[16]==b[10] && s.feature[17]==b[8]);
        TEST(!memcmp(s.feature + 18, b + 17, 2));
        TEST(!memcmp(s.feature + 20, b + 15, 2));
        TEST(!memcmp(s.feature + 22, b + 11, 4));
        if (b[14] && !seen[b[14]]) { seen[b[14]]=1; ++distinct; }
        ++count;
    }
    TEST(feof(stdin) && count > 0);
    printf("Replay passed for %zu reports and %d nonzero Square levels.\n", count, distinct);
}

int main(int argc, char **argv)
{
    test_square();
    test_all_pressures();
    test_buttons();
    test_rumble();
    puts("Protocol tests passed. 12 x 256 pressure values, button and axis mapping, bounds and rumble.");
    if (argc == 2 && strcmp(argv[1], "--stream") == 0) replay();
    return 0;
}
