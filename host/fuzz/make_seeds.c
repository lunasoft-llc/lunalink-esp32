/*
 * Writes the seed corpus of the fuzz harnesses: one valid example of every master to node message, so the fuzzer
 * starts from inputs that pass the structural checks and mutates from there.
 * Usage: make_seeds <corpus root>   (creates <root>/frame, msg, session and dq)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "mpack.h"
#include "lunalink/ll_frame.h"
#include "lunalink/ll_msg.h"
#include "lunalink/ll_value.h"

static const char *root;
static int counter;

static void save(const char *harness, const char *name, const uint8_t *data, size_t len)
{
    char dir[300], path[400];
    snprintf(dir, sizeof dir, "%s/%s", root, harness);
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/%02d-%s", dir, counter++, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, len, f) != len) { perror(path); exit(1); }
    fclose(f);
}

typedef struct { mpack_writer_t w; uint8_t buf[1024]; size_t len; } msg_t;
static void begin(msg_t *m, uint32_t n) { mpack_writer_init(&m->w, (char *)m->buf, sizeof m->buf); mpack_start_array(&m->w, n); }
static void end(msg_t *m)
{
    mpack_finish_array(&m->w);
    m->len = mpack_writer_buffer_used(&m->w);
    if (mpack_writer_destroy(&m->w) != mpack_ok) { fprintf(stderr, "seed too large\n"); exit(1); }
}

/* msg harness: [which] payload; session harness: [features][caps][mode][type][flags] payload */
static void emit(const char *name, uint8_t which, uint8_t type, const msg_t *m)
{
    uint8_t buf[1100];
    buf[0] = which;
    memcpy(buf + 1, m->buf, m->len);
    save("msg", name, buf, m->len + 1);

    /* session: all features offered, all granted, wrapped as one frame of `type` */
    buf[0] = LL_FEAT_ALL;
    buf[1] = LL_FEAT_ALL;
    buf[2] = 1 | (3 << 4);
    buf[3] = type;
    buf[4] = 0;
    memcpy(buf + 5, m->buf, m->len);
    save("session", name, buf, m->len + 5);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    root = argv[1];
    mkdir(root, 0755);
    uint8_t tag[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    msg_t m;

    begin(&m, 7);   /* HelloAck with capabilities and supported versions */
    mpack_write_cstr(&m.w, "node-1");
    mpack_write_i64(&m.w, 1767225600000LL);
    mpack_write_i32(&m.w, 5);
    mpack_write_bool(&m.w, true);
    mpack_write_nil(&m.w);
    mpack_start_array(&m.w, 6);
    mpack_write_cstr(&m.w, "caps-v1");
    mpack_write_cstr(&m.w, "goodbye");
    mpack_write_cstr(&m.w, "lz4-block");
    mpack_write_cstr(&m.w, "events-v1");
    mpack_write_cstr(&m.w, "browse-v1");
    mpack_write_cstr(&m.w, "max-payload=1024");
    mpack_finish_array(&m.w);
    mpack_start_array(&m.w, 2);
    mpack_write_u8(&m.w, 1);
    mpack_write_u8(&m.w, 2);
    mpack_finish_array(&m.w);
    end(&m);
    emit("hello-ack", 0, LL_MSG_HELLO_ACK, &m);

    begin(&m, 5);   /* TagDeltaAck */
    mpack_write_i64(&m.w, 1767225600000LL);
    mpack_write_bool(&m.w, true);
    mpack_write_i64(&m.w, 1767225600001LL);
    mpack_write_bool(&m.w, false);
    mpack_write_nil(&m.w);
    end(&m);
    emit("delta-ack", 1, LL_MSG_TAG_DELTA_ACK, &m);

    begin(&m, 8);   /* TagWriteCmd */
    mpack_write_u32(&m.w, 7);
    mpack_write_bin(&m.w, (const char *)tag, 16);
    mpack_write_bin(&m.w, "\x40\x3e\x00\x00\x00\x00\x00\x00", 8);
    mpack_write_u8(&m.w, 6);
    mpack_write_cstr(&m.w, "demo.setpoint");
    mpack_write_cstr(&m.w, "0123456789abcdef0123456789abcdef");
    mpack_write_i64(&m.w, 4102444800000LL);
    mpack_write_bool(&m.w, false);
    end(&m);
    emit("write-cmd", 2, LL_MSG_TAG_WRITE_CMD, &m);

    begin(&m, 1);   /* Ack */
    mpack_write_u32(&m.w, 12);
    end(&m);
    emit("ack", 3, LL_MSG_ACK, &m);

    begin(&m, 2);   /* Error */
    mpack_write_i32(&m.w, 8);
    mpack_write_cstr(&m.w, "Master is stopping.");
    end(&m);
    emit("error", 4, LL_MSG_ERROR, &m);

    begin(&m, 4);   /* BrowseReq */
    mpack_write_cstr(&m.w, "0123456789abcdef");
    mpack_write_i32(&m.w, 1);
    mpack_write_i32(&m.w, 2);
    mpack_write_cstr(&m.w, "Demo/Boiler");
    end(&m);
    emit("browse-req", 5, LL_MSG_BROWSE_REQ, &m);

    begin(&m, 4);   /* EventAck */
    mpack_write_bin(&m.w, (const char *)tag, 16);
    mpack_write_cstr(&m.w, "operator");
    mpack_write_i64(&m.w, 1767225600000LL);
    mpack_write_cstr(&m.w, "seen");
    end(&m);
    emit("event-ack", 6, LL_MSG_EVENT_ACK, &m);

    begin(&m, 4);   /* master to node TagDelta with three values */
    mpack_start_array(&m.w, 3);
    for (int i = 0; i < 3; i++) {
        tag[0] = (uint8_t)i;
        mpack_start_array(&m.w, 6);
        mpack_write_bin(&m.w, (const char *)tag, 16);
        mpack_write_bin(&m.w, "\x41\xac\x00\x00", 4);
        mpack_write_u8(&m.w, 1);
        mpack_write_i64(&m.w, 1767225600000LL + i);
        mpack_write_u8(&m.w, LL_DT_FLOAT32);
        if (i == 0) mpack_write_cstr(&m.w, "name"); else mpack_write_nil(&m.w);
        mpack_finish_array(&m.w);
    }
    mpack_finish_array(&m.w);
    mpack_write_i64(&m.w, 1767225600000LL);
    mpack_write_i64(&m.w, 0);
    mpack_write_bool(&m.w, false);
    end(&m);
    emit("remote-delta", 7, LL_MSG_TAG_DELTA, &m);

    /* frame harness: [mode] then a complete frame */
    uint8_t frame[LL_FRAME_OVERHEAD + 64], in[1 + sizeof frame];
    const uint8_t payload[] = "0123456789";
    size_t n = ll_frame_encode(LL_MSG_PING, 0, 1, payload, sizeof payload - 1, frame, sizeof frame);
    in[0] = 0x3F;
    memcpy(in + 1, frame, n);
    save("frame", "ping-frame", in, n + 1);
    in[0] = 0x01;   /* portable container: ULEB128 length then an (invalid) block */
    const uint8_t block[] = {0x0A, 0xA0, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j'};
    memcpy(in + 1, block, sizeof block);
    save("frame", "portable-block", in, sizeof block + 1);

    /* dq harness: [mode][split] and a few well-formed record shells */
    const uint8_t dq1[] = {1, 15, 1, 40, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2, 1, 0};
    save("dq", "records", dq1, sizeof dq1);
    const uint8_t dq2[] = {0, 15, 0, 3, 1, 0xDE, 0xAD, 0xBE, 0xEF, 0x00};
    save("dq", "raw", dq2, sizeof dq2);
    return 0;
}
