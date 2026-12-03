/* libFuzzer: every message decoder on arbitrary bytes (the first byte picks the decoder). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "lunalink/ll_msg.h"

static void on_value(void *ctx, const ll_remote_value_t *v)
{
    unsigned *count = ctx;
    (*count)++;
    /* read every decoded byte so the sanitizers see a bad length or pointer */
    volatile uint8_t sink = v->tag_id[15];
    for (size_t i = 0; i < v->value_len; i++) sink = v->value[i];
    (void)sink;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    uint8_t which = data[0];
    size_t n = size - 1;
    uint8_t *p = malloc(n ? n : 1);   /* exact size: ASan catches reads past the payload */
    if (!p) return 0;
    memcpy(p, data + 1, n);

    switch (which % 8) {
    case 0: { ll_hello_ack_t v; (void)ll_msg_parse_hello_ack(p, n, &v); break; }
    case 1: { ll_delta_ack_t v; (void)ll_msg_parse_delta_ack(p, n, &v); break; }
    case 2: {
        ll_write_cmd_t v;
        if (ll_msg_parse_write_cmd(p, n, &v) && (v.value_len > 8 || strlen(v.command_id) >= 40)) abort();
        break;
    }
    case 3: { uint32_t seq; (void)ll_msg_parse_ack(p, n, &seq); break; }
    case 4: { int32_t code; char msg[201]; (void)ll_msg_parse_error(p, n, &code, msg); if (strlen(msg) > 200) abort(); break; }
    case 5: { ll_browse_req_t v; (void)ll_msg_parse_browse_req(p, n, &v); break; }
    case 6: { ll_event_ack_t v; (void)ll_msg_parse_event_ack(p, n, &v); break; }
    default: { unsigned count = 0; (void)ll_msg_parse_remote_delta(p, n, on_value, &count); break; }
    }
    free(p);
    return 0;
}
