/* SPDX-License-Identifier: MIT
 * Bounded HTTP/1.1 reader. Each request uses a fresh TLS connection.
 * Incomplete, ambiguous or oversized replies never advance the journal. */
static int ascii_equal(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if (y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if (x != y) return 0;
    }
    return !*a && !*b;
}

static bool take(stream_t *s, char *out, size_t n)
{
    while (n) {
        if (s->pos == s->size) {
            int got = receive_tls(s);
            if (got <= 0 || got > (int)sizeof(s->buffer)) return false;
            s->pos = 0;
            s->size = (size_t)got;
        }
        size_t step = s->size - s->pos;
        if (step > n) step = n;
        memcpy(out, s->buffer + s->pos, step);
        s->pos += step;
        out += step;
        n -= step;
    }
    return true;
}

#define LINE_LIMIT 1024U
static bool get_line(stream_t *s, char *line)
{
    for (unsigned i = 0; i < LINE_LIMIT; ++i) {
        char c;
        if (!take(s, &c, 1)) return false;
        if (c == '\r') {
            line[i] = 0;
            return take(s, &c, 1) && c == '\n';
        }
        if (((unsigned char)c < 32U && c != '\t') || c == 127) return false;
        line[i] = c;
    }
    return false;
}

static bool parse_size(const char *value, unsigned base, size_t *out)
{
    size_t size = 0;
    if (!*value) return false;
    while (*value) {
        unsigned char c = (unsigned char)*value++;
        unsigned d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        if (d >= base || size > (REC_HTTP_MAX - 1U - d) / base) return false;
        size = size * base + d;
    }
    *out = size;
    return true;
}

static bool read_reply(stream_t *s, char *response, int *status)
{
    char line[LINE_LIMIT];
    if (!get_line(s, line) ||
        (strncmp(line, "HTTP/1.1 ", 9) && strncmp(line, "HTTP/1.0 ", 9)) ||
        line[9] < '2' || line[9] > '5' ||
        line[10] < '0' || line[10] > '9' || line[11] < '0' || line[11] > '9' ||
        (line[12] != ' ' && line[12])) return false;
    int code = (line[9]-'0')*100 + (line[10]-'0')*10 + line[11]-'0';
    bool length = false, chunked = false;
    size_t bytes = 0;
    for (unsigned i = 0; ; ++i) {
        if (i >= 64 || !get_line(s, line)) return false;
        if (!line[0]) break;
        char *value = strchr(line, ':');
        if (!value || value == line) return false;
        for (char *p=line; p != value; ++p)
            if (*p == ' ' || *p == '\t') return false;
        *value++ = 0;
        while (*value == ' ' || *value == '\t') ++value;
        char *end = value + strlen(value);
        while (end > value && (end[-1]==' ' || end[-1]=='\t')) *--end = 0;
        if (ascii_equal(line, "Content-Length")) {
            if (length || chunked || !parse_size(value, 10, &bytes)) return false;
            length = true;
        } else if (ascii_equal(line, "Transfer-Encoding")) {
            if (length || chunked || !ascii_equal(value, "chunked")) return false;
            chunked = true;
        } else if (ascii_equal(line,"Content-Encoding") && !ascii_equal(value,"identity")) {
            return false;
        }
    }
    if (length) {
        if (!take(s, response, bytes)) return false;
    } else if (chunked) {
        for (unsigned i = 0; ; ++i) {
            size_t chunk;
            if (i >= 1024U || !get_line(s, line) || !parse_size(line,16,&chunk) ||
                chunk >= REC_HTTP_MAX - bytes) return false;
            if (!chunk) {
                if (!get_line(s, line) || line[0]) return false;
                break;
            }
            if (!take(s,response+bytes,chunk) || !get_line(s,line) || line[0]) return false;
            bytes += chunk;
        }
    } else return false;
    if (memchr(response, 0, bytes)) return false;
    response[bytes]=0;
    *status = code;
    return true;
}
