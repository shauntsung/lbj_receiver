/* Host tests for the receiver core: synthesised transmissions are turned into
 * demodulator pulses and pushed through the same code that runs on the Flipper. */

#include "../lbj_store.h"
#include "../protocol/lbj.h"
#include "../protocol/loco_types.h"
#include "../protocol/pocsag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- tiny test framework ---------- */

static int checks_failed = 0;
static int checks_run = 0;
static const char* current_test = "";

#define CHECK(cond)                                                                    \
    do {                                                                               \
        checks_run++;                                                                  \
        if(!(cond)) {                                                                  \
            checks_failed++;                                                           \
            printf("  FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, current_test, #cond); \
        }                                                                              \
    } while(0)

#define CHECK_STR(actual, expected)                                 \
    do {                                                            \
        checks_run++;                                               \
        if(strcmp((actual), (expected)) != 0) {                     \
            checks_failed++;                                        \
            printf(                                                 \
                "  FAIL %s:%d [%s] %s = \"%s\", expected \"%s\"\n", \
                __FILE__,                                           \
                __LINE__,                                           \
                current_test,                                       \
                #actual,                                            \
                (actual),                                           \
                (expected));                                        \
        }                                                           \
    } while(0)

#define CHECK_INT(actual, expected)                           \
    do {                                                      \
        checks_run++;                                         \
        long a_ = (long)(actual), e_ = (long)(expected);      \
        if(a_ != e_) {                                        \
            checks_failed++;                                  \
            printf(                                           \
                "  FAIL %s:%d [%s] %s = %ld, expected %ld\n", \
                __FILE__,                                     \
                __LINE__,                                     \
                current_test,                                 \
                #actual,                                      \
                a_,                                           \
                e_);                                          \
        }                                                     \
    } while(0)

#define TEST(name)                 \
    static void name(void);        \
    static void run_##name(void) { \
        current_test = #name;      \
        name();                    \
    }                              \
    static void name(void)

/* ---------- deterministic random numbers ---------- */

static uint32_t rng_state = 1;

static void rng_seed(uint32_t seed) {
    rng_state = seed ? seed : 1;
}

static uint32_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static uint32_t rng_below(uint32_t n) {
    return rng_next() % n;
}

/* ---------- transmitter ---------- */

#define MAX_BITS 8192

typedef struct {
    uint8_t bits[MAX_BITS];
    size_t len;
} BitStream;

static void bits_clear(BitStream* s) {
    s->len = 0;
}

static void bits_word(BitStream* s, uint32_t word) {
    for(int i = 31; i >= 0; i--) {
        if(s->len < MAX_BITS) s->bits[s->len++] = (word >> i) & 1;
    }
}

static void bits_preamble(BitStream* s, size_t count) {
    for(size_t i = 0; i < count; i++) {
        if(s->len < MAX_BITS) s->bits[s->len++] = (i & 1) ? 0 : 1;
    }
}

static void bits_random(BitStream* s, size_t count) {
    for(size_t i = 0; i < count; i++) {
        if(s->len < MAX_BITS) s->bits[s->len++] = rng_next() & 1;
    }
}

static uint32_t cw_address(uint32_t ric, uint8_t function) {
    return pocsag_codeword_encode(((ric >> 3) << 2) | (function & 3));
}

static uint8_t char_to_nibble(char c) {
    const char* set = "0123456789*U -)(";
    const char* p = strchr(set, c);
    if(!p) {
        printf("bad message char '%c'\n", c);
        exit(2);
    }
    return (uint8_t)(p - set);
}

/* Five characters of pager text to a message codeword */
static uint32_t cw_message(const char* text5) {
    uint32_t data = 0;
    for(int i = 0; i < 5; i++) {
        uint8_t v = char_to_nibble(text5[i]);
        uint8_t reversed =
            (uint8_t)(((v & 1) << 3) | ((v & 2) << 1) | ((v & 4) >> 1) | ((v & 8) >> 3));
        data = (data << 4) | reversed;
    }
    return pocsag_codeword_encode(0x100000UL | data);
}

typedef struct {
    uint32_t cw[POCSAG_BATCH_CODEWORDS];
} Batch;

static void batch_idle(Batch* batch) {
    for(int i = 0; i < POCSAG_BATCH_CODEWORDS; i++)
        batch->cw[i] = POCSAG_IDLE_WORD;
}

static void batch_text(Batch* batch, int first, const char* text) {
    size_t len = strlen(text);
    if(len % 5) {
        printf("message \"%s\" is not a whole number of codewords\n", text);
        exit(2);
    }
    for(size_t i = 0; i + 5 <= len; i += 5)
        batch->cw[first++] = cw_message(text + i);
}

/* The layout LBJ transmitters use: info in codewords 0-3, extended message in 4-14 */
static void batch_lbj(Batch* batch, uint8_t function, const char* info15, const char* info2_50) {
    batch_idle(batch);
    batch->cw[0] = cw_address(LBJ_RIC_INFO, function);
    batch_text(batch, 1, info15);
    if(info2_50) {
        batch->cw[4] = cw_address(LBJ_RIC_INFO2, function);
        batch_text(batch, 5, info2_50);
    }
}

static void bits_transmission(BitStream* s, const Batch* batch, int codewords) {
    bits_preamble(s, 576);
    bits_word(s, POCSAG_SYNC_WORD);
    for(int i = 0; i < codewords; i++)
        bits_word(s, batch->cw[i]);
}

/* ---------- channel: bits to demodulator pulses ---------- */

typedef struct {
    bool inverted; /* data line polarity of the radio */
    int jitter_us; /* each edge moves by up to +- this */
    int glitch_permille; /* chance per bit of a short opposite spike inside it */
    double baud; /* transmitter bit rate */
} Channel;

static const Channel channel_clean = {.baud = 1200.0};

static void feed_pulse(PocsagDecoder* decoder, bool level, long duration) {
    if(duration > 0) pocsag_decoder_feed(decoder, level, (uint32_t)duration);
}

static void channel_send(PocsagDecoder* decoder, const BitStream* s, const Channel* ch) {
    double bit_us = 1000000.0 / ch->baud;
    double edge_time = 0; /* ideal time of the last edge */
    long last_edge = 0; /* actual (jittered) time of the last edge */
    size_t run_start = 0;

    for(size_t i = 1; i <= s->len; i++) {
        if(i < s->len && s->bits[i] == s->bits[run_start]) continue;

        bool level = s->bits[run_start] ^ ch->inverted;
        edge_time += (double)(i - run_start) * bit_us;
        long edge = (long)edge_time;
        if(ch->jitter_us)
            edge += (long)rng_below((uint32_t)(2 * ch->jitter_us + 1)) - ch->jitter_us;
        long duration = edge - last_edge;

        /* Spikes: split the pulse around a short opposite pulse now and then */
        bool glitch = ch->glitch_permille &&
                      rng_below(1000) < (uint32_t)(ch->glitch_permille * (int)(i - run_start));
        if(glitch && duration > 400) {
            long width = 30 + (long)rng_below(120);
            long before = 50 + (long)rng_below((uint32_t)(duration - width - 100));
            feed_pulse(decoder, level, before);
            feed_pulse(decoder, !level, width);
            feed_pulse(decoder, level, duration - before - width);
        } else {
            feed_pulse(decoder, level, duration);
        }

        last_edge = edge;
        run_start = i;
    }
}

/* What the data line does with no carrier: random short pulses */
static void channel_noise(PocsagDecoder* decoder, uint32_t total_us) {
    bool level = false;
    uint32_t elapsed = 0;
    while(elapsed < total_us) {
        uint32_t duration = 40 + rng_below(700);
        pocsag_decoder_feed(decoder, level, duration);
        level = !level;
        elapsed += duration;
    }
}

/* ---------- receiver under test ---------- */

#define MAX_FRAMES 16

typedef struct {
    PocsagDecoder pocsag;
    LbjDecoder lbj;
    LbjFrame frames[MAX_FRAMES];
    int frame_count;
} Receiver;

static void receiver_frame(const LbjFrame* frame, void* context) {
    Receiver* rx = context;
    if(rx->frame_count < MAX_FRAMES) rx->frames[rx->frame_count] = *frame;
    rx->frame_count++;
}

static void receiver_init(Receiver* rx) {
    memset(rx, 0, sizeof(*rx));
    lbj_decoder_init(&rx->lbj, receiver_frame, rx);
    pocsag_decoder_init(&rx->pocsag, lbj_decoder_on_pocsag_event, &rx->lbj);
}

/* End of the carrier: the line goes quiet long enough to be seen as dead air */
static void receiver_silence(Receiver* rx) {
    pocsag_decoder_feed(&rx->pocsag, false, 200000);
}

/* Sample messages. INFO_A is the text of a field capture quoted in the notes
 * of an existing receiver (train 86744 standing at km 11.7); INFO2_A is a
 * received extended message quoted in another one. */
#define INFO_A  "86744   0   117"
#define INFO2_A "20202350018530U)*9UU*6 (-(202011719040139058291000"
#define INFO_B  " 1462 118  2356"
#define INFO2_B "204U2390093131U-(2 9U- (-(202011720927939053465000"

static BitStream stream;

/* ---------- tests: codewords ---------- */

TEST(test_bch_known_codewords) {
    /* The two constants of the standard are codewords themselves */
    CHECK_INT(pocsag_codeword_encode(POCSAG_SYNC_WORD >> 11), POCSAG_SYNC_WORD);
    CHECK_INT(pocsag_codeword_encode(POCSAG_IDLE_WORD >> 11), POCSAG_IDLE_WORD);

    uint32_t cw = POCSAG_IDLE_WORD;
    CHECK_INT(pocsag_codeword_correct(&cw), 0);
    CHECK_INT(cw, POCSAG_IDLE_WORD);
}

TEST(test_bch_corrects_up_to_two_bits) {
    rng_seed(11);
    for(int n = 0; n < 200; n++) {
        uint32_t good = pocsag_codeword_encode(rng_next() & 0x1FFFFF);

        for(int i = 0; i < 32; i++) {
            uint32_t cw = good ^ (1UL << i);
            CHECK_INT(pocsag_codeword_correct(&cw), 1);
            CHECK_INT(cw, good);
            for(int j = 0; j < i; j++) {
                cw = good ^ (1UL << i) ^ (1UL << j);
                CHECK_INT(pocsag_codeword_correct(&cw), 2);
                CHECK_INT(cw, good);
            }
        }
    }
}

TEST(test_bch_rejects_three_bits) {
    rng_seed(12);
    for(int n = 0; n < 20000; n++) {
        uint32_t good = pocsag_codeword_encode(rng_next() & 0x1FFFFF);
        uint32_t i = rng_below(32), j = rng_below(32), k = rng_below(32);
        if(i == j || j == k || i == k) continue;
        uint32_t cw = good ^ (1UL << i) ^ (1UL << j) ^ (1UL << k);
        CHECK_INT(pocsag_codeword_correct(&cw), POCSAG_CW_BAD);
    }
}

TEST(test_address_codeword) {
    /* 1234000 = 154250 * 8 + 0: frame 0, so codeword 0 or 1 of a batch */
    uint32_t cw = cw_address(LBJ_RIC_INFO, LBJ_FUNC_UP);
    CHECK(!pocsag_codeword_is_message(cw));
    CHECK_INT(cw >> 13, 154250);
    CHECK_INT((cw >> 11) & 3, 3);
    CHECK_INT(LBJ_RIC_INFO2 % 8, 2);
    CHECK_INT(LBJ_RIC_TIME / 8, 154251);
}

/* ---------- tests: whole transmissions ---------- */

static void check_frame_a(const LbjFrame* f, bool with_info2) {
    CHECK(f->flags & LbjHasTrain);
    CHECK_STR(f->train, "86744");
    CHECK(f->flags & LbjHasDirection);
    CHECK_INT(f->function, LBJ_FUNC_DOWN);
    CHECK(f->flags & LbjHasSpeed);
    CHECK_INT(f->speed, 0);
    CHECK(f->flags & LbjHasKm);
    CHECK_INT(f->km_x10, 117);
    CHECK_STR(f->raw_info, INFO_A);
    if(with_info2) {
        CHECK(f->flags & LbjHasInfo2);
        CHECK(!(f->flags & LbjHasClass));
        CHECK(f->flags & LbjHasLoco);
        CHECK_STR(f->loco, "23500185");
        CHECK(f->flags & LbjHasRoute);
        /* 京沪线 in GB2312 */
        const uint8_t route[8] = {0xBE, 0xA9, 0xBB, 0xA6, 0xCF, 0xDF, 0x20, 0x20};
        CHECK(memcmp(f->route, route, 8) == 0);
        CHECK(f->flags & LbjHasPosition);
        CHECK_STR(f->longitude, "117190401");
        CHECK_STR(f->latitude, "39058291");
        /* 117 deg 19.0401 min, 39 deg 05.8291 min */
        CHECK_INT(lbj_position_e5(f->longitude, 3), 11731734);
        CHECK_INT(lbj_position_e5(f->latitude, 2), 3909715);
        CHECK_STR(f->raw_info2, INFO2_A);
    } else {
        CHECK(!(f->flags & LbjHasInfo2));
    }
}

TEST(test_full_batch_clean) {
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    check_frame_a(&rx.frames[0], true);
    CHECK_INT(rx.frames[0].fixed_bits, 0);
    CHECK_INT(rx.frames[0].bad_codewords, 0);
}

TEST(test_class_and_second_sample) {
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_UP, INFO_B, INFO2_B);
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    const LbjFrame* f = &rx.frames[0];
    CHECK_STR(f->train, "1462");
    CHECK_INT(f->function, LBJ_FUNC_UP);
    CHECK_INT(f->speed, 118);
    CHECK_INT(f->km_x10, 2356);
    CHECK(f->flags & LbjHasClass);
    CHECK_STR(f->train_class, "K");
    CHECK_STR(f->loco, "23900931");
    CHECK_INT(f->loco_end, 1);
    CHECK(f->flags & LbjHasRoute);
    CHECK_STR(f->longitude, "117209279");
    CHECK_STR(f->latitude, "39053465");

    char text[24];
    lbj_loco_format(f->loco, text, sizeof(text));
    CHECK_STR(text, "HXD3C-0931");
}

/* Messages received beside the line in Beijing on 2026-12-12, as the app logged them */
#define FIELD_INFO_1  "36580  37   266"
#define FIELD_INFO2_1 "20202390865130U)*9U3-0 (-(202011630688539522471000"
#define FIELD_INFO_2  "53404   9   269"
#define FIELD_INFO2_2 "202016700011302020U7)1 U*U (-(11630680939520980000"
#define FIELD_INFO_3  "19555 --- -----"

static const LbjFrame*
    receive_one(Receiver* rx, uint8_t function, const char* info, const char* info2) {
    Batch batch;
    receiver_init(rx);
    batch_lbj(&batch, function, info, info2);
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx->pocsag, &stream, &channel_clean);
    receiver_silence(rx);
    CHECK_INT(rx->frame_count, 1);
    return &rx->frames[0];
}

TEST(test_field_messages) {
    Receiver rx;
    char text[24];

    /* Freight train on the Beijing - Chengde line */
    const LbjFrame* f = receive_one(&rx, LBJ_FUNC_UP, FIELD_INFO_1, FIELD_INFO2_1);
    CHECK_STR(f->train, "36580");
    CHECK_INT(f->function, LBJ_FUNC_UP);
    CHECK_INT(f->speed, 37);
    CHECK_INT(f->km_x10, 266);
    CHECK(!(f->flags & LbjHasClass));
    CHECK_STR(f->loco, "23908651");
    lbj_loco_format(f->loco, text, sizeof(text));
    CHECK_STR(text, "HXD3C-8651");
    CHECK_INT(f->loco_end, 0); /* sent as "0": no cab end given */
    CHECK(f->flags & LbjHasRoute);
    CHECK(memcmp(f->route, "\xBE\xA9\xB3\xD0\xCF\xDF  ", LBJ_ROUTE_BYTES) == 0);
    CHECK_INT(lbj_position_e5(f->longitude, 3), 11651148);
    CHECK_INT(lbj_position_e5(f->latitude, 2), 3987079);

    /* This locomotive pads the route name on the left */
    f = receive_one(&rx, LBJ_FUNC_UP, FIELD_INFO_2, FIELD_INFO2_2);
    CHECK_STR(f->train, "53404");
    CHECK_INT(f->speed, 9);
    lbj_loco_format(f->loco, text, sizeof(text));
    CHECK_STR(text, "FXN3B-0011");
    CHECK(f->flags & LbjHasRoute);
    CHECK(memcmp(f->route, "\xB7\xE1\xCB\xAB\xCF\xDF  ", LBJ_ROUTE_BYTES) == 0);
    CHECK(f->flags & LbjHasPosition);

    /* No speed and no kilometre mark set, no extended message */
    f = receive_one(&rx, LBJ_FUNC_DOWN, FIELD_INFO_3, NULL);
    CHECK_STR(f->train, "19555");
    CHECK_INT(f->function, LBJ_FUNC_DOWN);
    CHECK(!(f->flags & (LbjHasSpeed | LbjHasKm | LbjHasInfo2)));
}

TEST(test_train_number_repairs) {
    Receiver rx;
    Batch batch;

    /* Two repaired bits in the codeword with the number: read, but marked */
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_UP, FIELD_INFO_1, FIELD_INFO2_1);
    batch.cw[1] ^= 0x00040200UL;
    batch.cw[3] ^= 0x00000100UL;
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);
    CHECK_INT(rx.frame_count, 1);
    CHECK_STR(rx.frames[0].train, "36580");
    CHECK_INT(rx.frames[0].train_fixed, 2);
    CHECK_INT(rx.frames[0].fixed_bits, 3);
    CHECK(!rx.frames[0].train_lost);

    /* Repairs elsewhere say nothing about the number */
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_UP, FIELD_INFO_1, FIELD_INFO2_1);
    batch.cw[2] ^= 0x00040200UL;
    batch.cw[7] ^= 0x00040200UL;
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);
    CHECK_INT(rx.frame_count, 1);
    CHECK_INT(rx.frames[0].train_fixed, 0);
    CHECK_INT(rx.frames[0].fixed_bits, 4);

    /* ... except for a six digit number, which reaches into the second codeword */
    const LbjFrame* f = receive_one(&rx, LBJ_FUNC_UP, "123456 80  1234", NULL);
    CHECK_STR(f->train, "123456");
    CHECK_INT(f->train_fixed, 0);
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_UP, "123456 80  1234", NULL);
    batch.cw[2] ^= 0x00040200UL;
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);
    CHECK_INT(rx.frame_count, 1);
    CHECK_STR(rx.frames[0].train, "123456");
    CHECK_INT(rx.frames[0].train_fixed, 2);

    /* Wrong repairs of the second codeword in the field: 239 and 4036, not 2390 and 40368 */
    f = receive_one(&rx, LBJ_FUNC_DOWN, "  239021U   568", NULL);
    CHECK_STR(f->train, "239");
    f = receive_one(&rx, LBJ_FUNC_DOWN, "  23980994 0123", NULL);
    CHECK_STR(f->train, "239");
    f = receive_one(&rx, LBJ_FUNC_UP, " 403689-6* 0123", NULL);
    CHECK_STR(f->train, "4036");

    /* What a wrong repair made of 60264 in the field: no number, and known to be lost */
    f = receive_one(&rx, LBJ_FUNC_UP, "60)50  61   264", FIELD_INFO2_1);
    CHECK(!(f->flags & LbjHasTrain));
    CHECK(f->train_lost);
    CHECK_INT(f->speed, 61);
    CHECK(f->flags & LbjHasLoco);

    /* No number set is not a lost number */
    f = receive_one(&rx, LBJ_FUNC_UP, "----- --- -----", FIELD_INFO2_1);
    CHECK(!(f->flags & LbjHasTrain));
    CHECK(!f->train_lost);
}

TEST(test_inverted_polarity) {
    Receiver rx;
    Batch batch;
    Channel ch = channel_clean;
    ch.inverted = true;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &ch);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    check_frame_a(&rx.frames[0], true);
}

TEST(test_short_transmission_then_noise) {
    /* Older transmitters send address + 3 message + 3 idle codewords and drop
     * the carrier; the data line then carries noise */
    rng_seed(21);
    for(int n = 0; n < 50; n++) {
        Receiver rx;
        Batch batch;
        receiver_init(&rx);
        channel_noise(&rx.pocsag, 300000);
        batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, NULL);
        bits_clear(&stream);
        bits_transmission(&stream, &batch, 7);
        channel_send(&rx.pocsag, &stream, &channel_clean);
        channel_noise(&rx.pocsag, 800000);
        receiver_silence(&rx);

        CHECK_INT(rx.frame_count, 1);
        check_frame_a(&rx.frames[0], false);
    }
}

TEST(test_jitter_and_glitches) {
    rng_seed(31);
    int received = 0;
    const int runs = 200;
    for(int n = 0; n < runs; n++) {
        Receiver rx;
        Batch batch;
        Channel ch = {
            .inverted = (n & 1), .jitter_us = 120, .glitch_permille = 60, .baud = 1200.0};
        receiver_init(&rx);
        channel_noise(&rx.pocsag, 200000);
        batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
        bits_clear(&stream);
        bits_transmission(&stream, &batch, 16);
        channel_send(&rx.pocsag, &stream, &ch);
        channel_noise(&rx.pocsag, 500000);
        receiver_silence(&rx);

        if(rx.frame_count == 1 && rx.frames[0].bad_codewords == 0) {
            received++;
            check_frame_a(&rx.frames[0], true);
        }
    }
    printf("  jitter 120 us + spikes: %d of %d transmissions received whole\n", received, runs);
    CHECK(received >= runs * 95 / 100);
}

TEST(test_baud_offset) {
    /* Transmitter clock off by half a percent either way */
    const double rates[] = {1194.0, 1206.0};
    for(int n = 0; n < 2; n++) {
        Receiver rx;
        Batch batch;
        Channel ch = channel_clean;
        ch.baud = rates[n];
        ch.jitter_us = 60;
        receiver_init(&rx);
        batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
        bits_clear(&stream);
        bits_transmission(&stream, &batch, 16);
        channel_send(&rx.pocsag, &stream, &ch);
        receiver_silence(&rx);

        CHECK_INT(rx.frame_count, 1);
        check_frame_a(&rx.frames[0], true);
    }
}

TEST(test_late_start) {
    /* Receiver catches only the last few bits of the preamble */
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
    bits_clear(&stream);
    bits_preamble(&stream, 16);
    bits_word(&stream, POCSAG_SYNC_WORD);
    for(int i = 0; i < 16; i++)
        bits_word(&stream, batch.cw[i]);
    rng_seed(41);
    channel_noise(&rx.pocsag, 100000);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    check_frame_a(&rx.frames[0], true);
}

TEST(test_two_bit_errors_everywhere) {
    rng_seed(51);
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
    for(int i = 0; i < 16; i++) {
        uint32_t a = rng_below(32), b;
        do {
            b = rng_below(32);
        } while(b == a);
        batch.cw[i] ^= (1UL << a) | (1UL << b);
    }
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    check_frame_a(&rx.frames[0], true);
    CHECK_INT(rx.frames[0].fixed_bits, 30); /* 15 codewords carry the two messages */
}

TEST(test_lost_info_address) {
    /* Codeword 0 destroyed: the train is still shown, without a direction */
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
    batch.cw[0] ^= 0x00700000UL;
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    const LbjFrame* f = &rx.frames[0];
    CHECK_STR(f->train, "86744");
    CHECK_INT(f->km_x10, 117);
    /* The extended message has its own address, which carries the direction too */
    CHECK(f->flags & LbjHasDirection);
    CHECK_STR(f->loco, "23500185");
    CHECK_INT(f->bad_codewords, 1);
}

TEST(test_lost_info_address_short) {
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, NULL);
    batch.cw[0] ^= 0x00700000UL;
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 7);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    CHECK_STR(rx.frames[0].train, "86744");
    CHECK(!(rx.frames[0].flags & LbjHasDirection));
}

TEST(test_lost_info2_address) {
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
    batch.cw[4] ^= 0x0000E000UL;
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    check_frame_a(&rx.frames[0], true);
    CHECK_INT(rx.frames[0].bad_codewords, 1);
}

TEST(test_damaged_message_codewords) {
    /* Unreadable codewords cost only the fields they carry */
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(&batch, LBJ_FUNC_UP, INFO_B, INFO2_B);
    batch.cw[2] ^= 0x00700000UL; /* speed */
    batch.cw[8] ^= 0x00700000UL; /* part of the route */
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    const LbjFrame* f = &rx.frames[0];
    CHECK_STR(f->train, "1462");
    CHECK(!(f->flags & LbjHasSpeed));
    CHECK(f->flags & LbjHasKm);
    CHECK_INT(f->km_x10, 2356);
    CHECK_STR(f->train_class, "K");
    CHECK_STR(f->loco, "23900931");
    CHECK(!(f->flags & LbjHasRoute));
    CHECK(f->flags & LbjHasPosition);
    CHECK_INT(f->bad_codewords, 2);
    CHECK_STR(f->raw_info, " 1462????? 2356");
}

TEST(test_unset_fields) {
    /* A locomotive with no train number set and no satellite fix */
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_lbj(
        &batch,
        LBJ_FUNC_DOWN,
        "----- --- -----",
        "20201100600430U-(2 9U- (-(2020-----------------000");
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 1);
    const LbjFrame* f = &rx.frames[0];
    CHECK(!(f->flags & LbjHasTrain));
    CHECK(!(f->flags & LbjHasSpeed));
    CHECK(!(f->flags & LbjHasKm));
    CHECK(!(f->flags & LbjHasPosition));
    CHECK(f->flags & LbjHasLoco);
    CHECK_STR(f->loco, "11006004");
    CHECK(f->flags & LbjHasRoute);
}

TEST(test_time_broadcast) {
    Receiver rx;
    Batch batch;
    receiver_init(&rx);

    /* On its own address */
    batch_idle(&batch);
    batch.cw[0] = cw_address(LBJ_RIC_TIME, 0);
    batch_text(&batch, 1, "-1437");
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 7);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);
    CHECK_INT(rx.frame_count, 1);
    CHECK_INT(rx.frames[0].flags, LbjHasTime);
    CHECK_INT(rx.frames[0].hour, 14);
    CHECK_INT(rx.frames[0].minute, 37);

    /* On the info address with function 0 */
    batch_idle(&batch);
    batch.cw[0] = cw_address(LBJ_RIC_INFO, 0);
    batch_text(&batch, 1, "*0905");
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 7);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);
    CHECK_INT(rx.frame_count, 2);
    CHECK_INT(rx.frames[1].flags, LbjHasTime);
    CHECK_INT(rx.frames[1].hour, 9);
    CHECK_INT(rx.frames[1].minute, 5);

    /* Not a time */
    batch_idle(&batch);
    batch.cw[0] = cw_address(LBJ_RIC_TIME, 0);
    batch_text(&batch, 1, "-2561");
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 7);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);
    CHECK_INT(rx.frame_count, 2);
}

TEST(test_other_pagers_ignored) {
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    batch_idle(&batch);
    batch.cw[0] = cw_address(1234016, 1);
    batch_text(&batch, 1, INFO_A);
    batch.cw[6] = cw_address(LBJ_RIC_INFO + 3, 1); /* same address word, wrong frame */
    batch_text(&batch, 7, INFO_A);
    bits_clear(&stream);
    bits_transmission(&stream, &batch, 16);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);
    CHECK_INT(rx.frame_count, 0);
    CHECK_INT(rx.pocsag.stat_sync, 1);
    CHECK_INT(rx.pocsag.stat_cw_ok, 16);
}

TEST(test_back_to_back_transmissions) {
    /* A second train keys up while the receiver still follows the noise
     * behind a short transmission of the first */
    rng_seed(61);
    for(int n = 0; n < 50; n++) {
        Receiver rx;
        Batch batch;
        receiver_init(&rx);

        batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, NULL);
        bits_clear(&stream);
        bits_transmission(&stream, &batch, 7);
        bits_random(&stream, 20 + rng_below(60));
        batch_lbj(&batch, LBJ_FUNC_UP, INFO_B, INFO2_B);
        bits_transmission(&stream, &batch, 16);
        channel_send(&rx.pocsag, &stream, &channel_clean);
        receiver_silence(&rx);

        CHECK_INT(rx.frame_count, 2);
        CHECK_STR(rx.frames[0].train, "86744");
        CHECK_STR(rx.frames[1].train, "1462");
        CHECK_STR(rx.frames[1].loco, "23900931");
    }
}

TEST(test_two_batches) {
    /* Sync word, batch, sync word, batch without a gap */
    Receiver rx;
    Batch batch;
    receiver_init(&rx);
    bits_clear(&stream);
    batch_lbj(&batch, LBJ_FUNC_DOWN, INFO_A, INFO2_A);
    bits_transmission(&stream, &batch, 16);
    batch_lbj(&batch, LBJ_FUNC_UP, INFO_B, INFO2_B);
    bits_word(&stream, POCSAG_SYNC_WORD);
    for(int i = 0; i < 16; i++)
        bits_word(&stream, batch.cw[i]);
    channel_send(&rx.pocsag, &stream, &channel_clean);
    receiver_silence(&rx);

    CHECK_INT(rx.frame_count, 2);
    check_frame_a(&rx.frames[0], true);
    CHECK_STR(rx.frames[1].train, "1462");
}

TEST(test_noise_gives_nothing) {
    /* An hour of open-squelch noise */
    rng_seed(71);
    Receiver rx;
    receiver_init(&rx);
    for(int n = 0; n < 3600; n++)
        channel_noise(&rx.pocsag, 1000000);
    receiver_silence(&rx);
    printf(
        "  1 h of noise: %lu false syncs, %lu frames\n",
        (unsigned long)rx.pocsag.stat_sync,
        (unsigned long)rx.frame_count);
    CHECK_INT(rx.frame_count, 0);
}

TEST(test_random_batches_give_nothing) {
    /* A real sync word followed by garbage, many times over */
    rng_seed(81);
    Receiver rx;
    receiver_init(&rx);
    for(int n = 0; n < 20000; n++) {
        bits_clear(&stream);
        bits_preamble(&stream, 32);
        bits_word(&stream, POCSAG_SYNC_WORD);
        bits_random(&stream, 16 * 32);
        channel_send(&rx.pocsag, &stream, &channel_clean);
        receiver_silence(&rx);
    }
    printf(
        "  20000 garbage batches: %lu codewords passed the check, %d frames\n",
        (unsigned long)rx.pocsag.stat_cw_ok,
        rx.frame_count);
    CHECK_INT(rx.frame_count, 0);
}

/* ---------- tests: train list ---------- */

static LbjFrame frame_info(const char* train, uint8_t function, uint16_t speed, uint32_t km) {
    LbjFrame f;
    memset(&f, 0, sizeof(f));
    f.flags = LbjHasTrain | LbjHasDirection | LbjHasSpeed | LbjHasKm;
    snprintf(f.train, sizeof(f.train), "%s", train);
    f.function = function;
    f.speed = speed;
    f.km_x10 = km;
    return f;
}

static LbjFrame frame_info2(const char* cls, const char* loco) {
    LbjFrame f;
    memset(&f, 0, sizeof(f));
    f.flags = LbjHasInfo2 | LbjHasLoco;
    if(cls[0]) f.flags |= LbjHasClass;
    snprintf(f.train_class, sizeof(f.train_class), "%s", cls);
    snprintf(f.loco, sizeof(f.loco), "%s", loco);
    return f;
}

TEST(test_store_basic) {
    LbjStore store;
    uint32_t id1, id2, id;
    char name[LBJ_TRAIN_NAME_SIZE];
    lbj_store_init(&store);

    LbjFrame f = frame_info("1462", LBJ_FUNC_UP, 118, 2356);
    CHECK_INT(lbj_store_add(&store, &f, 1000, -80, &id1), LbjStoreNew);
    f = frame_info("86744", LBJ_FUNC_DOWN, 0, 117);
    CHECK_INT(lbj_store_add(&store, &f, 2000, -90, &id2), LbjStoreNew);
    CHECK_INT(store.count, 2);
    CHECK_STR(store.trains[0].number, "86744");

    /* The same train again moves up and keeps its identity */
    f = frame_info("1462", LBJ_FUNC_UP, 120, 2350);
    CHECK_INT(lbj_store_add(&store, &f, 9000, -70, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    CHECK_INT(store.count, 2);
    CHECK_STR(store.trains[0].number, "1462");
    CHECK_INT(store.trains[0].speed, 120);
    CHECK_INT(store.trains[0].count, 2);
    CHECK_INT(store.trains[0].first_seen, 1000);
    CHECK_INT(store.trains[0].rssi, -70);
    CHECK_INT(lbj_store_find(&store, id2), 1);

    /* Extended message alone, right behind: same train */
    f = frame_info2("K", "23900931");
    CHECK_INT(lbj_store_add(&store, &f, 9800, -71, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "K1462");
    CHECK_INT(store.trains[0].speed, 120);

    /* Much later the number is a new pass */
    f = frame_info("1462", LBJ_FUNC_DOWN, 60, 100);
    CHECK_INT(
        lbj_store_add(&store, &f, 9800 + LBJ_STORE_PASS_TIMEOUT_MS + 1, -60, &id), LbjStoreNew);
    CHECK(id != id1);
    CHECK_INT(store.count, 3);
}

TEST(test_store_loco_only) {
    LbjStore store;
    uint32_t id1, id;
    char name[LBJ_TRAIN_NAME_SIZE];
    lbj_store_init(&store);

    /* Light engine without a train number */
    LbjFrame f = frame_info2("", "14101234");
    CHECK_INT(lbj_store_add(&store, &f, 1000, -80, &id1), LbjStoreNew);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "DF4D-1234");
    CHECK_INT(lbj_store_add(&store, &f, 30000, -80, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);

    /* An unrelated extended message long after another train is not attached to it */
    LbjFrame g = frame_info("5501", LBJ_FUNC_UP, 80, 500);
    lbj_store_add(&store, &g, 40000, -80, NULL);
    f = frame_info2("", "20700077");
    CHECK_INT(lbj_store_add(&store, &f, 50000, -80, &id), LbjStoreNew);
    CHECK_INT(store.count, 3);

    /* The light engine gets a number */
    g = frame_info("57001", LBJ_FUNC_UP, 40, 90);
    g.flags |= LbjHasLoco;
    snprintf(g.loco, sizeof(g.loco), "14101234");
    CHECK_INT(lbj_store_add(&store, &g, 60000, -80, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "57001");

    /* Unknown type code */
    lbj_loco_format("29900012", name, sizeof(name));
    CHECK_STR(name, "#299-0012");
}

/* The pass of 60264 on 2026-12-12: the second transmission arrived with the
 * train number wrecked by a wrong repair, the third without the info message */
TEST(test_store_lost_number) {
    LbjStore store;
    uint32_t id1, id;
    char name[LBJ_TRAIN_NAME_SIZE];
    lbj_store_init(&store);

    LbjFrame f = frame_info("60264", LBJ_FUNC_UP, 61, 266);
    CHECK_INT(lbj_store_add(&store, &f, 1000, -102, &id1), LbjStoreNew);

    f = frame_info2("", "23908487");
    f.flags |= LbjHasDirection | LbjHasSpeed | LbjHasKm;
    f.function = LBJ_FUNC_UP;
    f.speed = 61;
    f.km_x10 = 264;
    f.train_lost = true;
    CHECK_INT(lbj_store_add(&store, &f, 13000, -104, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    CHECK_INT(store.trains[0].km_x10, 264);
    CHECK_STR(store.trains[0].loco, "23908487");

    f = frame_info2("", "23908487");
    f.flags |= LbjHasDirection;
    f.function = LBJ_FUNC_UP;
    CHECK_INT(lbj_store_add(&store, &f, 25000, -103, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);

    /* Speed and kilometre mark alone still belong to it */
    memset(&f, 0, sizeof(f));
    f.flags = LbjHasDirection | LbjHasSpeed | LbjHasKm;
    f.function = LBJ_FUNC_UP;
    f.speed = 58;
    f.km_x10 = 260;
    f.train_lost = true;
    CHECK_INT(lbj_store_add(&store, &f, 37000, -106, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    CHECK_INT(store.trains[0].speed, 58);
    CHECK_INT(store.trains[0].count, 4);
    f.function = LBJ_FUNC_DOWN;
    CHECK_INT(lbj_store_add(&store, &f, 38000, -106, NULL), LbjStoreIgnored);
    CHECK_INT(store.count, 1);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "60264");

    /* Not for a train in the other direction, another locomotive, or much later */
    f = frame_info2("", "23500227");
    f.flags |= LbjHasDirection;
    f.function = LBJ_FUNC_DOWN;
    f.train_lost = true;
    CHECK_INT(lbj_store_add(&store, &f, 26000, -100, NULL), LbjStoreNew);
    f = frame_info2("", "16700011");
    f.flags |= LbjHasDirection;
    f.function = LBJ_FUNC_UP;
    f.train_lost = true;
    CHECK_INT(lbj_store_add(&store, &f, 27000, -100, NULL), LbjStoreNew);
    CHECK_INT(store.count, 3);

    lbj_store_init(&store);
    f = frame_info("60264", LBJ_FUNC_UP, 61, 266);
    lbj_store_add(&store, &f, 1000, -102, NULL);
    f = frame_info2("", "23908487");
    f.flags |= LbjHasDirection;
    f.function = LBJ_FUNC_UP;
    f.train_lost = true;
    CHECK_INT(
        lbj_store_add(&store, &f, 1000 + LBJ_STORE_SAME_TRAIN_MS + 1, -100, NULL), LbjStoreNew);
}

TEST(test_store_unsure_number) {
    LbjStore store;
    uint32_t id1, id;
    char name[LBJ_TRAIN_NAME_SIZE];

    /* First heard with a doubtful number: listed with a '?', settled by the next reading */
    lbj_store_init(&store);
    LbjFrame f = frame_info("52410", LBJ_FUNC_UP, 60, 268);
    f.train_fixed = 2;
    CHECK_INT(lbj_store_add(&store, &f, 1000, -110, &id1), LbjStoreNew);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "52410?");
    f = frame_info("52412", LBJ_FUNC_UP, 60, 266);
    CHECK_INT(lbj_store_add(&store, &f, 12000, -80, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    CHECK_INT(store.count, 1);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "52412");

    /* A doubtful number in the middle of a pass does not make a second train */
    f = frame_info("52812", LBJ_FUNC_UP, 66, 264);
    f.train_fixed = 2;
    CHECK_INT(lbj_store_add(&store, &f, 24000, -101, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    CHECK_INT(store.trains[0].km_x10, 264);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "52412");

    /* The same doubtful number twice is right */
    lbj_store_init(&store);
    f = frame_info("19555", LBJ_FUNC_DOWN, 0, 0);
    f.train_fixed = 2;
    lbj_store_add(&store, &f, 1000, -110, &id1);
    CHECK(store.trains[0].number_unsure);
    CHECK_INT(lbj_store_add(&store, &f, 9000, -108, &id), LbjStoreUpdated);
    CHECK(!store.trains[0].number_unsure);

    /* Two doubtful numbers: the newer one is shown, still in doubt */
    lbj_store_init(&store);
    f = frame_info("45581", LBJ_FUNC_DOWN, 76, 262);
    f.train_fixed = 2;
    lbj_store_add(&store, &f, 1000, -109, &id1);
    f = frame_info("45981", LBJ_FUNC_DOWN, 76, 265);
    f.train_fixed = 2;
    CHECK_INT(lbj_store_add(&store, &f, 11000, -108, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    lbj_train_name(&store.trains[0], name, sizeof(name));
    CHECK_STR(name, "45981?");

    /* Two good numbers are two trains, and so is a doubtful one the other way
     * or long after */
    lbj_store_init(&store);
    f = frame_info("36580", LBJ_FUNC_UP, 35, 268);
    lbj_store_add(&store, &f, 1000, -97, NULL);
    f = frame_info("36582", LBJ_FUNC_UP, 35, 300);
    CHECK_INT(lbj_store_add(&store, &f, 6000, -90, NULL), LbjStoreNew);
    f = frame_info("38043", LBJ_FUNC_DOWN, 51, 269);
    f.train_fixed = 2;
    CHECK_INT(lbj_store_add(&store, &f, 7000, -109, NULL), LbjStoreNew);
    f = frame_info("52410", LBJ_FUNC_UP, 5, 0);
    f.train_fixed = 2;
    CHECK_INT(
        lbj_store_add(&store, &f, 6000 + LBJ_STORE_SAME_TRAIN_MS + 1, -110, NULL), LbjStoreNew);
    CHECK_INT(store.count, 4);

    /* The locomotive settles it: same one, the good number stays ... */
    lbj_store_init(&store);
    f = frame_info("66089", LBJ_FUNC_DOWN, 28, 264);
    f.flags |= LbjHasLoco;
    snprintf(f.loco, sizeof(f.loco), "23500264");
    lbj_store_add(&store, &f, 1000, -98, &id1);
    f = frame_info("66489", LBJ_FUNC_DOWN, 27, 266);
    f.flags |= LbjHasLoco;
    snprintf(f.loco, sizeof(f.loco), "23500264");
    f.train_fixed = 2;
    CHECK_INT(lbj_store_add(&store, &f, 200000, -100, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    CHECK_STR(store.trains[0].number, "66089");
    /* ... a good new number on the same locomotive replaces it ... */
    f = frame_info("66090", LBJ_FUNC_UP, 20, 266);
    f.flags |= LbjHasLoco;
    snprintf(f.loco, sizeof(f.loco), "23500264");
    CHECK_INT(lbj_store_add(&store, &f, 400000, -90, &id), LbjStoreUpdated);
    CHECK_INT(id, id1);
    CHECK_STR(store.trains[0].number, "66090");
    /* ... and another locomotive is another train */
    f = frame_info("66490", LBJ_FUNC_UP, 20, 268);
    f.flags |= LbjHasLoco;
    snprintf(f.loco, sizeof(f.loco), "23908648");
    f.train_fixed = 2;
    CHECK_INT(lbj_store_add(&store, &f, 410000, -105, NULL), LbjStoreNew);
    CHECK_INT(store.count, 2);
}

/* Every train message of the field log of 2026-12-12 (Beijing, 17:00 to 18:03),
 * as decoded on the spot: seconds after 17:00, direction, number, speed, km,
 * locomotive. -1 and "" stand for what a message did not give. */
TEST(test_store_field_log) {
    static const struct {
        uint32_t second;
        uint8_t function;
        const char* train;
        int speed;
        int km_x10;
        const char* loco;
        bool lost;
    } rows[] = {
        {40, LBJ_FUNC_UP, "36580", 35, 268, "23908651", false},
        {45, LBJ_FUNC_DOWN, "38043", 51, 269, "23500227", false},
        {61, LBJ_FUNC_UP, "36580", 37, 266, "23908651", false},
        {79, LBJ_FUNC_UP, "36580", 41, 264, "23908651", false},
        {95, LBJ_FUNC_UP, "36580", 45, 262, "23908651", false},
        {945, LBJ_FUNC_DOWN, "19555", -1, -1, "", false},
        {950, LBJ_FUNC_UP, "52412", 60, 268, "", false},
        {953, LBJ_FUNC_DOWN, "19555", -1, -1, "", false},
        {961, LBJ_FUNC_DOWN, "19555", -1, -1, "", false},
        {962, LBJ_FUNC_UP, "52412", 60, 266, "", false},
        {969, LBJ_FUNC_DOWN, "19555", -1, -1, "", false},
        {974, LBJ_FUNC_UP, "52412", 66, 264, "", false},
        {977, LBJ_FUNC_DOWN, "19555", -1, -1, "", false},
        {1151, LBJ_FUNC_DOWN, "45581", 76, 262, "", false},
        {1161, LBJ_FUNC_DOWN, "45581", 76, 265, "23908648", false},
        {1172, LBJ_FUNC_DOWN, "45581", 76, 267, "23908648", false},
        {1546, LBJ_FUNC_UP, "53404", 9, 269, "16700011", false},
        {2071, LBJ_FUNC_DOWN, "66089", 28, 264, "23500264", false},
        {2098, LBJ_FUNC_DOWN, "66089", 27, 266, "23500264", false},
        {2126, LBJ_FUNC_DOWN, "66089", 26, 268, "", false},
        {3234, LBJ_FUNC_UP, "60264", 61, 266, "", false},
        {3246, LBJ_FUNC_UP, "", 61, 264, "23908487", true}, /* "60)50  61   264" */
        {3258, LBJ_FUNC_UP, "", -1, -1, "23908487", false}, /* extended message only */
        {3767, LBJ_FUNC_UP, "52410", 5, -1, "", false},
    };
    LbjStore store;
    lbj_store_init(&store);
    int new_trains = 0;

    for(size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        LbjFrame f;
        memset(&f, 0, sizeof(f));
        f.flags = LbjHasDirection;
        f.function = rows[i].function;
        f.train_lost = rows[i].lost;
        if(rows[i].train[0]) {
            f.flags |= LbjHasTrain;
            snprintf(f.train, sizeof(f.train), "%s", rows[i].train);
        }
        if(rows[i].speed >= 0) {
            f.flags |= LbjHasSpeed;
            f.speed = (uint16_t)rows[i].speed;
        }
        if(rows[i].km_x10 >= 0) {
            f.flags |= LbjHasKm;
            f.km_x10 = (uint32_t)rows[i].km_x10;
        }
        if(rows[i].loco[0]) {
            f.flags |= LbjHasLoco | LbjHasInfo2;
            snprintf(f.loco, sizeof(f.loco), "%s", rows[i].loco);
        }
        LbjStoreResult result = lbj_store_add(&store, &f, rows[i].second * 1000, -100, NULL);
        CHECK(result == LbjStoreNew || result == LbjStoreUpdated);
        if(result == LbjStoreNew) new_trains++;
    }

    /* Nine trains went by, and that is what the list shows, newest first */
    static const char* const expected[] = {
        "52410", "60264", "66089", "53404", "45581", "19555", "52412", "36580", "38043"};
    CHECK_INT(new_trains, 9);
    CHECK_INT(store.count, 9);
    for(size_t i = 0; i < 9 && i < store.count; i++)
        CHECK_STR(store.trains[i].number, expected[i]);
    CHECK_STR(store.trains[1].loco, "23908487");
    CHECK_INT(store.trains[1].count, 3);
    CHECK_INT(store.trains[1].km_x10, 264);
}

TEST(test_store_time_and_overflow) {
    LbjStore store;
    lbj_store_init(&store);

    LbjFrame t;
    memset(&t, 0, sizeof(t));
    t.flags = LbjHasTime;
    t.hour = 14;
    t.minute = 37;
    CHECK_INT(lbj_store_add(&store, &t, 500, -80, NULL), LbjStoreTime);
    CHECK(store.have_time);
    CHECK_INT(store.hour, 14);
    CHECK_INT(store.count, 0);

    memset(&t, 0, sizeof(t));
    t.flags = LbjHasSpeed | LbjHasKm;
    CHECK_INT(lbj_store_add(&store, &t, 600, -80, NULL), LbjStoreIgnored);

    uint32_t first_id = 0, id;
    for(int i = 0; i < LBJ_STORE_CAPACITY + 5; i++) {
        char number[7];
        snprintf(number, sizeof(number), "%d", 10001 + i);
        LbjFrame f = frame_info(number, LBJ_FUNC_UP, 100, 10);
        CHECK_INT(lbj_store_add(&store, &f, 1000 + (uint32_t)i * 5000, -80, &id), LbjStoreNew);
        if(i == 0) first_id = id;
    }
    CHECK_INT(store.count, LBJ_STORE_CAPACITY);
    CHECK_INT(lbj_store_find(&store, first_id), -1);
    CHECK_STR(store.trains[0].number, "10021");
    CHECK_STR(store.trains[LBJ_STORE_CAPACITY - 1].number, "10006");
}

int main(void) {
    void (*tests[])(void) = {
        run_test_bch_known_codewords,
        run_test_bch_corrects_up_to_two_bits,
        run_test_bch_rejects_three_bits,
        run_test_address_codeword,
        run_test_full_batch_clean,
        run_test_class_and_second_sample,
        run_test_field_messages,
        run_test_train_number_repairs,
        run_test_inverted_polarity,
        run_test_short_transmission_then_noise,
        run_test_jitter_and_glitches,
        run_test_baud_offset,
        run_test_late_start,
        run_test_two_bit_errors_everywhere,
        run_test_lost_info_address,
        run_test_lost_info_address_short,
        run_test_lost_info2_address,
        run_test_damaged_message_codewords,
        run_test_unset_fields,
        run_test_time_broadcast,
        run_test_other_pagers_ignored,
        run_test_back_to_back_transmissions,
        run_test_two_batches,
        run_test_noise_gives_nothing,
        run_test_random_batches_give_nothing,
        run_test_store_basic,
        run_test_store_loco_only,
        run_test_store_lost_number,
        run_test_store_unsure_number,
        run_test_store_field_log,
        run_test_store_time_and_overflow,
    };

    for(size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
        tests[i]();

    printf("%d checks, %d failed\n", checks_run, checks_failed);
    return checks_failed ? 1 : 0;
}
