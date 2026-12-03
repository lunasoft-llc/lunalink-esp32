#include <string.h>
#include "mpack.h"
#include "lunalink/ll_guid.h"
#include "lunalink/ll_msg.h"

/* Enough nodes for every message this node parses (the largest, HelloAck with its capability list, has about 30). */
#define LL_PARSE_NODES 64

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

static void write_event(mpack_writer_t *w, const ll_event_t *e)
{
    mpack_start_array(w, 8);
    mpack_write_bin(w, (const char *)e->event_id, 16);
    if (e->has_source) mpack_write_bin(w, (const char *)e->source_tag, 16); else mpack_write_nil(w);
    mpack_write_u16(w, e->severity);
    mpack_write_cstr(w, e->message);
    mpack_write_i64(w, e->ts_ms);
    if (e->category[0]) mpack_write_cstr(w, e->category); else mpack_write_nil(w);
    mpack_write_bool(w, e->requires_ack);
    mpack_write_bool(w, e->active);
    mpack_finish_array(w);
}

size_t ll_msg_tag_delta_ex(uint8_t *out, size_t cap, const ll_tag_value_t *items, size_t n,
                           const ll_event_t *events, size_t ne, int64_t batch_ts_ms, int64_t seq, bool baseline)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, ne > 0 ? 5 : 4);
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
    if (ne > 0) {
        mpack_start_array(&w, (uint32_t)ne);
        for (size_t i = 0; i < ne; i++) write_event(&w, &events[i]);
        mpack_finish_array(&w);
    }
    mpack_finish_array(&w);
    return finish(&w);
}

size_t ll_msg_tag_delta(uint8_t *out, size_t cap, const ll_tag_value_t *items, size_t n,
                        int64_t batch_ts_ms, int64_t seq, bool baseline)
{
    return ll_msg_tag_delta_ex(out, cap, items, n, NULL, 0, batch_ts_ms, seq, baseline);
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

/* Writes at most `max` bytes of s, never cutting a UTF-8 sequence. */
static void write_str_limited(mpack_writer_t *w, const char *s, size_t max)
{
    size_t len = strlen(s);
    if (len > max) {
        len = max;
        while (len > 0 && ((uint8_t)s[len] & 0xC0) == 0x80) len--;
    }
    mpack_write_str(w, s, (uint32_t)len);
}

size_t ll_msg_error(uint8_t *out, size_t cap, int32_t code, const char *message)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 2);
    mpack_write_i32(&w, code);
    write_str_limited(&w, message ? message : "", 200);
    mpack_finish_array(&w);
    return finish(&w);
}

size_t ll_msg_goodbye(uint8_t *out, size_t cap, const char *reason)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 1);
    if (reason) write_str_limited(&w, reason, 200); else mpack_write_nil(&w);
    mpack_finish_array(&w);
    return finish(&w);
}

size_t ll_msg_subscribe(uint8_t *out, size_t cap, const uint8_t (*tag_ids)[16], size_t n)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 1);
    mpack_start_array(&w, (uint32_t)n);
    for (size_t i = 0; i < n; i++) mpack_write_bin(&w, (const char *)tag_ids[i], 16);
    mpack_finish_array(&w);
    mpack_finish_array(&w);
    return finish(&w);
}

static const char *data_type_name(uint8_t dt)
{
    static const char *const NAMES[] = {"Bool", "Int16", "UInt16", "Int32", "UInt32", "Float32", "Float64",
                                        "String", "Enum", "Json", "Int64Array", "Float64Array", "StringArray", "Blob"};
    return dt < sizeof NAMES / sizeof NAMES[0] ? NAMES[dt] : "String";
}

static void write_tag_info(mpack_writer_t *w, const ll_tag_info_t *t)
{
    char id[37];
    ll_guid_format(t->tag_id, id);
    mpack_start_array(w, 13);
    mpack_write_cstr(w, id);
    mpack_write_cstr(w, t->name ? t->name : "");
    mpack_write_cstr(w, t->description ? t->description : "");
    mpack_write_cstr(w, t->unit ? t->unit : "");
    if (t->current_value[0]) mpack_write_cstr(w, t->current_value); else mpack_write_nil(w);
    mpack_write_u8(w, t->quality);
    mpack_write_cstr(w, data_type_name(t->data_type));
    mpack_write_i64(w, t->ts_ms);
    write_str_or_nil(w, t->path);
    if (t->has_range) mpack_write_double(w, t->range_low); else mpack_write_nil(w);
    if (t->has_range) mpack_write_double(w, t->range_high); else mpack_write_nil(w);
    mpack_write_bool(w, t->writable);
    if (t->has_deadband) mpack_write_double(w, t->deadband); else mpack_write_nil(w);
    mpack_finish_array(w);
}

size_t ll_msg_tag_info(uint8_t *out, size_t cap, const ll_tag_info_t *t)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    write_tag_info(&w, t);
    return finish(&w);
}

size_t ll_msg_browse_resp(uint8_t *out, size_t cap, const char *request_id, ll_tag_info_fn fn, void *fn_ctx,
                          size_t count, bool has_more, int32_t next_offset, const char *error)
{
    mpack_writer_t w;
    mpack_writer_init(&w, (char *)out, cap);
    mpack_start_array(&w, 5);
    mpack_write_cstr(&w, request_id);
    if (error) count = 0;
    mpack_start_array(&w, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        ll_tag_info_t t;
        memset(&t, 0, sizeof t);
        if (!fn(fn_ctx, i, &t)) { mpack_writer_flag_error(&w, mpack_error_data); break; }
        write_tag_info(&w, &t);
    }
    mpack_finish_array(&w);
    mpack_write_bool(&w, has_more);
    mpack_write_i32(&w, next_offset);
    if (error) write_str_limited(&w, error, 200); else mpack_write_nil(&w);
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

/* Case-insensitive comparison of a received capability token with a lowercase literal. */
static bool token_is(const char *tok, size_t len, const char *lit)
{
    if (strlen(lit) != len) return false;
    for (size_t i = 0; i < len; i++) {
        char c = tok[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != lit[i]) return false;
    }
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
            if (mpack_node_type(c) != mpack_type_str) continue;
            size_t len = mpack_node_strlen(c);
            if (mpack_node_error(c) != mpack_ok || len > 31) continue;
            const char *tok = mpack_node_str(c);
            if (token_is(tok, len, "caps-v1")) out->caps_v1 = true;
            else if (token_is(tok, len, "goodbye")) out->features |= LL_FEAT_GOODBYE;
            else if (token_is(tok, len, "lz4-block")) out->features |= LL_FEAT_LZ4;
            else if (token_is(tok, len, "no-crc")) out->features |= LL_FEAT_NO_CRC;
            else if (token_is(tok, len, "master-delta")) out->features |= LL_FEAT_MASTER_DELTA;
            else if (token_is(tok, len, "browse-v1")) out->features |= LL_FEAT_BROWSE;
            else if (token_is(tok, len, "events-v1")) out->features |= LL_FEAT_EVENTS;
        }
    }
    mpack_node_t versions;
    if (field(&ps, 6, &versions) && mpack_node_type(versions) == mpack_type_array) {
        size_t count = mpack_node_array_length(versions);
        for (size_t i = 0; i < count && out->supported_version_count < sizeof out->supported_versions; i++) {
            mpack_node_t v = mpack_node_array_at(versions, i);
            uint64_t value = mpack_node_u64(v);
            if (mpack_node_error(v) == mpack_ok && value <= UINT8_MAX)
                out->supported_versions[out->supported_version_count++] = (uint8_t)value;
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

bool ll_msg_parse_error(const uint8_t *p, size_t n, int32_t *code, char message[201])
{
    message[0] = '\0';
    *code = 0;
    parser_t ps;
    if (!parse_begin(&ps, p, n)) return parse_end(&ps, false);
    *code = (int32_t)field_i64(&ps, 0, 0);
    mpack_node_t m;
    if (field(&ps, 1, &m) && mpack_node_type(m) == mpack_type_str) {
        size_t len = mpack_node_strlen(m);
        if (len > 200) len = 200; /* informative, truncate */
        if (mpack_node_error(m) == mpack_ok) {
            memcpy(message, mpack_node_str(m), len);
            message[len] = '\0';
        }
    }
    return parse_end(&ps, true);
}

bool ll_msg_parse_browse_req(const uint8_t *p, size_t n, ll_browse_req_t *out)
{
    memset(out, 0, sizeof *out);
    parser_t ps;
    if (!parse_begin(&ps, p, n)) return parse_end(&ps, false);
    bool ok = field_str(&ps, 0, out->request_id, sizeof out->request_id);
    out->offset = (int32_t)field_i64(&ps, 1, 0);
    out->max_items = (int32_t)field_i64(&ps, 2, 0);
    mpack_node_t prefix;
    if (field(&ps, 3, &prefix) && mpack_node_type(prefix) == mpack_type_str) {
        size_t len = mpack_node_strlen(prefix);
        if (mpack_node_error(prefix) == mpack_ok) {
            if (len >= sizeof out->path_prefix) {
                out->prefix_too_long = true;
            } else {
                memcpy(out->path_prefix, mpack_node_str(prefix), len);
                out->path_prefix[len] = '\0';
                out->has_prefix = len > 0;
            }
        }
    }
    return parse_end(&ps, ok);
}

bool ll_msg_parse_event_ack(const uint8_t *p, size_t n, ll_event_ack_t *out)
{
    memset(out, 0, sizeof *out);
    parser_t ps;
    if (!parse_begin(&ps, p, n)) return parse_end(&ps, false);
    uint8_t id_len = 0;
    bool ok = field_bin(&ps, 0, out->event_id, sizeof out->event_id, &id_len) && id_len == 16;
    mpack_node_t by;
    if (field(&ps, 1, &by) && mpack_node_type(by) == mpack_type_str) {
        size_t len = mpack_node_strlen(by);
        if (len >= sizeof out->acked_by) len = sizeof out->acked_by - 1; /* informative, truncate */
        if (mpack_node_error(by) == mpack_ok) memcpy(out->acked_by, mpack_node_str(by), len);
    }
    out->acked_at_ms = field_i64(&ps, 2, 0);
    return parse_end(&ps, ok);
}

/* Reads a bin (or nil, as an empty value) in place. */
static bool read_bin_inplace(mpack_reader_t *r, const uint8_t **data, size_t *len)
{
    *data = NULL;
    *len = 0;
    mpack_tag_t tag = mpack_peek_tag(r);
    if (mpack_reader_error(r) != mpack_ok) return false;
    if (mpack_tag_type(&tag) == mpack_type_nil) { mpack_discard(r); return true; }
    if (mpack_tag_type(&tag) != mpack_type_bin) { mpack_discard(r); return false; }
    uint32_t size = mpack_expect_bin(r);
    const char *bytes = mpack_read_bytes_inplace(r, size);
    if (mpack_reader_error(r) != mpack_ok) return false;
    *data = (const uint8_t *)bytes;
    *len = size;
    return true;
}

bool ll_msg_parse_remote_delta(const uint8_t *p, size_t n, void (*fn)(void *ctx, const ll_remote_value_t *v), void *ctx)
{
    mpack_reader_t r;
    mpack_reader_init_data(&r, (const char *)p, n);
    uint32_t fields = mpack_expect_array(&r);
    uint32_t items = fields > 0 ? mpack_expect_array(&r) : 0;
    for (uint32_t i = 0; i < items && mpack_reader_error(&r) == mpack_ok; i++) {
        uint32_t cnt = mpack_expect_array(&r);
        ll_remote_value_t v;
        memset(&v, 0, sizeof v);
        bool id_ok = false;
        for (uint32_t k = 0; k < cnt && mpack_reader_error(&r) == mpack_ok; k++) {
            const uint8_t *data;
            size_t len;
            switch (k) {
            case 0:
                if (read_bin_inplace(&r, &data, &len) && len == 16) { memcpy(v.tag_id, data, 16); id_ok = true; }
                break;
            case 1:
                if (!read_bin_inplace(&r, &v.value, &v.value_len)) v.value = NULL;
                break;
            case 2: v.quality = mpack_expect_u8(&r); break;
            case 3: v.ts_ms = mpack_expect_i64(&r); break;
            case 4: v.data_type = mpack_expect_u8(&r); break;
            default: mpack_discard(&r); break;
            }
        }
        if (mpack_reader_error(&r) == mpack_ok && id_ok) fn(ctx, &v);
    }
    return mpack_reader_destroy(&r) == mpack_ok;
}
