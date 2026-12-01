#include <string.h>
#include "mpack.h"
#include "lunalink/ll_msg.h"

/* Enough nodes for every message this node parses (the largest, TagWriteCmd, has 9). */
#define LL_PARSE_NODES 32

/* ---------- encoding ---------- */

static size_t finish(mpack_writer_t *w)
{
    size_t used = mpack_writer_buffer_used(w);
    return mpack_writer_destroy(w) == mpack_ok ? used : 0;
}

static void write_str_or_nil(mpack_writer_t *w, const char *s)
{
    if (s) mpack_write_cstr(w, s); else mpack_write_nil(w);
}

size_t ll_msg_hello(uint8_t *out, size_t cap, const ll_hello_t *h)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 6);
    mpack_write_cstr(&w, h->node_id);
    mpack_write_cstr(&w, h->node_name);
    mpack_write_cstr(&w, h->version);
    mpack_start_array(&w, (uint32_t)h->cap_count);
    for (size_t i = 0; i < h->cap_count; i++) mpack_write_cstr(&w, h->caps[i]);
    mpack_finish_array(&w);
    mpack_write_i64(&w, h->ts_ms);
    write_str_or_nil(&w, h->auth_token);
    mpack_finish_array(&w);
    return finish(&w);
}

size_t ll_msg_tag_delta(uint8_t *out, size_t cap, const ll_tag_value_t *items, size_t n,
                        int64_t batch_ts_ms, int64_t seq, bool baseline)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 4);
    mpack_start_array(&w, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        const ll_tag_value_t *t = &items[i];
        mpack_start_array(&w, 6);
        mpack_write_bin(&w, (const char *)t->tag_id, 16);
        mpack_write_bin(&w, (const char *)t->value, t->value_len);
        mpack_write_u8(&w, t->quality);
        mpack_write_i64(&w, t->ts_ms);
        mpack_write_u8(&w, t->data_type);
        write_str_or_nil(&w, t->name);
        mpack_finish_array(&w);
    }
    mpack_finish_array(&w);
    mpack_write_i64(&w, batch_ts_ms);
    mpack_write_i64(&w, seq);
    mpack_write_bool(&w, baseline);
    mpack_finish_array(&w);
    return finish(&w);
}

size_t ll_msg_heartbeat(uint8_t *out, size_t cap, const ll_heartbeat_t *hb)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 11);
    mpack_write_i64(&w, hb->ts_ms);
    mpack_write_i32(&w, hb->devices);
    mpack_write_float(&w, hb->cpu);
    mpack_write_i64(&w, hb->free_mem);
    mpack_write_i64(&w, hb->pending_batches);
    mpack_write_i64(&w, hb->pending_values);
    mpack_write_i64(&w, hb->pending_bytes);
    mpack_write_double(&w, hb->oldest_age_s);
    mpack_write_nil(&w); /* LastSuccessfulSyncMs */
    mpack_write_i64(&w, hb->connected_at_ms);
    mpack_write_i64(&w, hb->reconnects);
    mpack_finish_array(&w);
    return finish(&w);
}

size_t ll_msg_write_ack(uint8_t *out, size_t cap, uint32_t seq_ref, uint8_t status,
                        const char *command_id, const char *error)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 5);
    mpack_write_u32(&w, seq_ref);
    mpack_write_bool(&w, status == LL_WRITE_SUCCEEDED);
    write_str_or_nil(&w, error);
    write_str_or_nil(&w, command_id);
    mpack_write_u8(&w, status);
    mpack_finish_array(&w);
    return finish(&w);
}

size_t ll_msg_ack(uint8_t *out, size_t cap, uint32_t acked_seq)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 1);
    mpack_write_u32(&w, acked_seq);
    mpack_finish_array(&w);
    return finish(&w);
}

/* ---------- parsing ---------- */

typedef struct {
    mpack_tree_t tree;
    mpack_node_data_t pool[LL_PARSE_NODES];
    mpack_node_t root;
    size_t count;
} parser_t;

static bool parse_begin(parser_t *ps, const uint8_t *p, size_t n)
{
    mpack_tree_init_pool(&ps->tree, (const char *)p, n, ps->pool, LL_PARSE_NODES);
    mpack_tree_parse(&ps->tree);
    if (mpack_tree_error(&ps->tree) != mpack_ok) return false;
    ps->root = mpack_tree_root(&ps->tree);
    if (mpack_node_type(ps->root) != mpack_type_array) return false;
    ps->count = mpack_node_array_length(ps->root);
    return true;
}

static bool parse_end(parser_t *ps, bool ok)
{
    return mpack_tree_destroy(&ps->tree) == mpack_ok && ok;
}

/* Field i if present and not nil, otherwise a nil node (callers then keep the default). */
static bool field(parser_t *ps, size_t i, mpack_node_t *out)
{
    if (i >= ps->count) return false;
    *out = mpack_node_array_at(ps->root, i);
    return !mpack_node_is_nil(*out);
}

static int64_t field_i64(parser_t *ps, size_t i, int64_t def)
{
    mpack_node_t n;
    return field(ps, i, &n) ? mpack_node_i64(n) : def;
}

static bool field_bool(parser_t *ps, size_t i, bool def)
{
    mpack_node_t n;
    return field(ps, i, &n) ? mpack_node_bool(n) : def;
}

/* Copies a string field; false if it does not fit (including the terminator). */
static bool field_str(parser_t *ps, size_t i, char *out, size_t cap)
{
    out[0] = '\0';
    mpack_node_t n;
    if (!field(ps, i, &n)) return true;
    size_t len = mpack_node_strlen(n);
    if (mpack_node_error(n) != mpack_ok || len >= cap) return false;
    memcpy(out, mpack_node_str(n), len);
    out[len] = '\0';
    return true;
}

/* Copies a bin field; false if it is longer than cap. */
static bool field_bin(parser_t *ps, size_t i, uint8_t *out, size_t cap, uint8_t *len_out)
{
    *len_out = 0;
    mpack_node_t n;
    if (!field(ps, i, &n)) return true;
    size_t len = mpack_node_bin_size(n);
    if (mpack_node_error(n) != mpack_ok || len > cap) return false;
    if (len > 0) memcpy(out, mpack_node_bin_data(n), len);
    *len_out = (uint8_t)len;
    return true;
}

bool ll_msg_parse_hello_ack(const uint8_t *p, size_t n, ll_hello_ack_t *out)
{
    memset(out, 0, sizeof *out);
    parser_t ps;
    if (!parse_begin(&ps, p, n)) return parse_end(&ps, false);
    out->heartbeat_s = (int32_t)field_i64(&ps, 2, 5);
    out->accepted = field_bool(&ps, 3, false);
    mpack_node_t reason;
    if (field(&ps, 4, &reason)) {
        size_t len = mpack_node_strlen(reason);
        if (len >= sizeof out->reject_reason) len = sizeof out->reject_reason - 1; /* informative, truncate */
        if (mpack_node_error(reason) == mpack_ok) memcpy(out->reject_reason, mpack_node_str(reason), len);
    }
    mpack_node_t caps;
    if (field(&ps, 5, &caps)) {
        size_t count = mpack_node_array_length(caps);
        for (size_t i = 0; i < count; i++) {
            mpack_node_t c = mpack_node_array_at(caps, i);
            if (mpack_node_type(c) == mpack_type_str && mpack_node_strlen(c) == 7 &&
                memcmp(mpack_node_str(c), "caps-v1", 7) == 0)
                out->caps_v1 = true;
        }
    }
    return parse_end(&ps, true);
}

bool ll_msg_parse_delta_ack(const uint8_t *p, size_t n, ll_delta_ack_t *out)
{
    memset(out, 0, sizeof *out);
    parser_t ps;
    if (!parse_begin(&ps, p, n)) return parse_end(&ps, false);
    out->seq = field_i64(&ps, 0, 0);
    out->accepted = field_bool(&ps, 1, false);
    out->expected = field_i64(&ps, 2, 0);
    out->duplicate = field_bool(&ps, 3, false);
    return parse_end(&ps, true);
}

bool ll_msg_parse_write_cmd(const uint8_t *p, size_t n, ll_write_cmd_t *out)
{
    memset(out, 0, sizeof *out);
    parser_t ps;
    if (!parse_begin(&ps, p, n)) return parse_end(&ps, false);
    out->seq_ref = (uint32_t)field_i64(&ps, 0, 0);
    uint8_t tag_len = 0;
    bool ok = field_bin(&ps, 1, out->tag_id, sizeof out->tag_id, &tag_len)
           && field_bin(&ps, 2, out->value, sizeof out->value, &out->value_len)
           && field_str(&ps, 5, out->command_id, sizeof out->command_id);
    out->data_type = (uint8_t)field_i64(&ps, 3, 0);
    out->expires_ms = field_i64(&ps, 6, 0);
    out->query_only = field_bool(&ps, 7, false);
    return parse_end(&ps, ok);
}

bool ll_msg_parse_ack(const uint8_t *p, size_t n, uint32_t *acked_seq)
{
    parser_t ps;
    if (!parse_begin(&ps, p, n)) return parse_end(&ps, false);
    *acked_seq = (uint32_t)field_i64(&ps, 0, 0);
    return parse_end(&ps, true);
}
