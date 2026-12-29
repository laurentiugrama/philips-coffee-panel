/* Minimal protobuf for the ESPHome native API (see esphome_pb.h). */
#include "esphome_pb.h"

#include <string.h>

/* ---- writer ---- */

void pb_out_init(pb_out_t *o, uint8_t *buf, size_t cap)
{
    o->p = buf;
    o->cap = cap;
    o->len = 0;
    o->overflow = false;
}

static void put_byte(pb_out_t *o, uint8_t b)
{
    if (o->len < o->cap) o->p[o->len++] = b;
    else o->overflow = true;
}

void pb_put_varint_raw(pb_out_t *o, uint64_t v)
{
    do {
        uint8_t b = v & 0x7f;
        v >>= 7;
        put_byte(o, b | (v ? 0x80 : 0));
    } while (v);
}

static void put_tag(pb_out_t *o, uint32_t field, uint8_t wire)
{
    pb_put_varint_raw(o, ((uint64_t)field << 3) | wire);
}

void pb_put_uint(pb_out_t *o, uint32_t field, uint64_t v)
{
    if (!v) return;
    put_tag(o, field, 0);
    pb_put_varint_raw(o, v);
}

void pb_put_bool(pb_out_t *o, uint32_t field, bool v)
{
    pb_put_uint(o, field, v ? 1 : 0);
}

void pb_put_fixed32(pb_out_t *o, uint32_t field, uint32_t v)
{
    if (!v) return;
    put_tag(o, field, 5);
    for (int i = 0; i < 4; i++) put_byte(o, (uint8_t)(v >> (8 * i)));
}

void pb_put_string(pb_out_t *o, uint32_t field, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (!n) return;
    put_tag(o, field, 2);
    pb_put_varint_raw(o, n);
    for (size_t i = 0; i < n; i++) put_byte(o, (uint8_t)s[i]);
}

/* ---- reader ---- */

void pb_in_init(pb_in_t *in, const uint8_t *buf, size_t len)
{
    in->p = buf;
    in->end = buf + len;
}

int pb_read_varint(const uint8_t *buf, size_t len, uint64_t *v)
{
    uint64_t r = 0;
    for (size_t i = 0; i < 10; i++) {
        if (i >= len) return 0;
        r |= (uint64_t)(buf[i] & 0x7f) << (7 * i);
        if (!(buf[i] & 0x80)) {
            *v = r;
            return (int)i + 1;
        }
    }
    return -1;
}

int pb_next(pb_in_t *in, pb_field_t *f)
{
    if (in->p >= in->end) return 0;
    uint64_t tag;
    int n = pb_read_varint(in->p, (size_t)(in->end - in->p), &tag);
    if (n <= 0) return -1;
    in->p += n;
    f->field = (uint32_t)(tag >> 3);
    f->wire = tag & 7;
    f->u = 0;
    f->data = NULL;
    f->len = 0;
    if (!f->field) return -1;
    size_t left = (size_t)(in->end - in->p);
    switch (f->wire) {
    case 0:
        n = pb_read_varint(in->p, left, &f->u);
        if (n <= 0) return -1;
        in->p += n;
        return 1;
    case 1:
        if (left < 8) return -1;
        for (int i = 0; i < 8; i++) f->u |= (uint64_t)in->p[i] << (8 * i);
        in->p += 8;
        return 1;
    case 5:
        if (left < 4) return -1;
        for (int i = 0; i < 4; i++) f->u |= (uint64_t)in->p[i] << (8 * i);
        in->p += 4;
        return 1;
    case 2: {
        uint64_t l;
        n = pb_read_varint(in->p, left, &l);
        if (n <= 0 || l > left - (size_t)n) return -1;
        in->p += n;
        f->data = in->p;
        f->len = (size_t)l;
        in->p += l;
        return 1;
    }
    default:
        return -1;
    }
}

/* Copies a length-delimited field as a C string, truncated on a UTF-8 boundary. */
static void copy_str(const pb_field_t *f, char *out, size_t cap)
{
    if (f->wire != 2 || !cap) return;
    size_t n = f->len < cap - 1 ? f->len : cap - 1;
    if (n < f->len)
        while (n && ((uint8_t)f->data[n] & 0xc0) == 0x80) n--;
    memcpy(out, f->data, n);
    out[n] = 0;
}

/* ---- encoders ---- */

static int done(const pb_out_t *o)
{
    return o->overflow ? -1 : (int)o->len;
}

int esph_enc_hello_request(uint8_t *buf, size_t cap, const char *client_info)
{
    pb_out_t o;
    pb_out_init(&o, buf, cap);
    pb_put_string(&o, 1, client_info);
    pb_put_uint(&o, 2, ESPH_API_MAJOR);
    pb_put_uint(&o, 3, ESPH_API_MINOR);
    return done(&o);
}

int esph_enc_button_command(uint8_t *buf, size_t cap, uint32_t key)
{
    pb_out_t o;
    pb_out_init(&o, buf, cap);
    pb_put_fixed32(&o, 1, key);
    return done(&o);
}

int esph_enc_switch_command(uint8_t *buf, size_t cap, uint32_t key, bool state)
{
    pb_out_t o;
    pb_out_init(&o, buf, cap);
    pb_put_fixed32(&o, 1, key);
    pb_put_bool(&o, 2, state);
    return done(&o);
}

int esph_enc_get_time_response(uint8_t *buf, size_t cap, uint32_t epoch)
{
    pb_out_t o;
    pb_out_init(&o, buf, cap);
    pb_put_fixed32(&o, 1, epoch);
    return done(&o);
}

/* ---- decoders ---- */

#define FOR_FIELDS(buf, len)                  \
    pb_in_t in_;                              \
    pb_field_t f;                             \
    int r_;                                   \
    pb_in_init(&in_, buf, len);               \
    while ((r_ = pb_next(&in_, &f)) == 1)

int esph_dec_hello_response(const uint8_t *buf, size_t len, esph_hello_t *out)
{
    memset(out, 0, sizeof *out);
    FOR_FIELDS(buf, len)
    {
        switch (f.field) {
        case 1: out->api_major = (uint32_t)f.u; break;
        case 2: out->api_minor = (uint32_t)f.u; break;
        case 3: copy_str(&f, out->server_info, sizeof out->server_info); break;
        case 4: copy_str(&f, out->name, sizeof out->name); break;
        default: break;
        }
    }
    return r_ < 0 ? -1 : 0;
}

int esph_dec_auth_response(const uint8_t *buf, size_t len, bool *invalid_password)
{
    *invalid_password = false;
    FOR_FIELDS(buf, len)
    {
        if (f.field == 1) *invalid_password = f.u != 0;
    }
    return r_ < 0 ? -1 : 0;
}

int esph_dec_list_entity(const uint8_t *buf, size_t len, esph_entity_t *out)
{
    memset(out, 0, sizeof *out);
    FOR_FIELDS(buf, len)
    {
        switch (f.field) {
        case 1: copy_str(&f, out->object_id, sizeof out->object_id); break;
        case 2: out->key = (uint32_t)f.u; break;
        case 3: copy_str(&f, out->name, sizeof out->name); break;
        default: break;
        }
    }
    if (r_ < 0) return -1;
    if (!out->object_id[0]) esph_object_id_from_name(out->name, out->object_id, sizeof out->object_id);
    return 0;
}

int esph_dec_text_sensor_state(const uint8_t *buf, size_t len, esph_text_state_t *out)
{
    memset(out, 0, sizeof *out);
    FOR_FIELDS(buf, len)
    {
        switch (f.field) {
        case 1: out->key = (uint32_t)f.u; break;
        case 2: copy_str(&f, out->state, sizeof out->state); break;
        case 3: out->missing = f.u != 0; break;
        default: break;
        }
    }
    return r_ < 0 ? -1 : 0;
}

int esph_dec_switch_state(const uint8_t *buf, size_t len, esph_switch_state_t *out)
{
    memset(out, 0, sizeof *out);
    FOR_FIELDS(buf, len)
    {
        switch (f.field) {
        case 1: out->key = (uint32_t)f.u; break;
        case 2: out->state = f.u != 0; break;
        case 4: out->missing = f.u != 0; break;
        default: break;
        }
    }
    return r_ < 0 ? -1 : 0;
}

int esph_dec_sensor_state(const uint8_t *buf, size_t len, esph_sensor_state_t *out)
{
    memset(out, 0, sizeof *out);
    FOR_FIELDS(buf, len)
    {
        switch (f.field) {
        case 1: out->key = (uint32_t)f.u; break;
        case 2: {
            uint32_t u = (uint32_t)f.u;
            memcpy(&out->state, &u, sizeof u);
            break;
        }
        case 3: out->missing = f.u != 0; break;
        default: break;
        }
    }
    return r_ < 0 ? -1 : 0;
}

int esph_dec_button_command(const uint8_t *buf, size_t len, uint32_t *key)
{
    *key = 0;
    FOR_FIELDS(buf, len)
    {
        if (f.field == 1) *key = (uint32_t)f.u;
    }
    return r_ < 0 ? -1 : 0;
}

int esph_dec_switch_command(const uint8_t *buf, size_t len, uint32_t *key, bool *state)
{
    *key = 0;
    *state = false;
    FOR_FIELDS(buf, len)
    {
        if (f.field == 1) *key = (uint32_t)f.u;
        else if (f.field == 2) *state = f.u != 0;
    }
    return r_ < 0 ? -1 : 0;
}

int esph_dec_hello_request(const uint8_t *buf, size_t len, char *client_info, size_t cap, uint32_t *major,
                           uint32_t *minor)
{
    if (cap) client_info[0] = 0;
    *major = *minor = 0;
    FOR_FIELDS(buf, len)
    {
        switch (f.field) {
        case 1: copy_str(&f, client_info, cap); break;
        case 2: *major = (uint32_t)f.u; break;
        case 3: *minor = (uint32_t)f.u; break;
        default: break;
        }
    }
    return r_ < 0 ? -1 : 0;
}

void esph_object_id_from_name(const char *name, char *out, size_t cap)
{
    size_t n = 0;
    if (!cap) return;
    for (const unsigned char *p = (const unsigned char *)name; *p && n + 1 < cap; p++) {
        unsigned char c = *p;
        if ((c & 0xc0) == 0x80) continue; /* UTF-8 continuation: the lead byte already gave '_' */
        if (c == ' ') c = '_';
        else if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) c = '_';
        out[n++] = (char)c;
    }
    out[n] = 0;
}
