// Scripted pad input (see hds_input_script.h).
#include "hds_input_script.h"

#include <stdlib.h>
#include <string.h>

static int parse_keys(const char *s, u16 *keys)
{
    static const char *const names[14] = { "A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y", "MIC", "LID" };
    char tok[16];
    while (*s)
    {
        int n = 0, i;
        while (*s && *s != '+' && n < 15) tok[n++] = *s++;
        tok[n] = 0;
        if (*s == '+') s++;
        for (i = 0; i < 14; i++)
            if (!strcmp(tok, names[i])) { *keys |= (u16)(1u << i); break; }
        if (i == 14) return -1;
    }
    return 0;
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }

void hds_input_free(HdsInputScript *s)
{
    free(s->rules);
    s->rules = 0;
    s->count = 0;
    s->lastFrame = -1;
}

int hds_input_parse(HdsInputScript *s, const char *text, u32 len, int *errLine)
{
    char *buf = (char *)malloc(len + 1), *line, *end;
    int cap = 0, lineNo = 0;
    s->rules = 0;
    s->count = 0;
    s->lastFrame = -1;
    if (errLine) *errLine = 0;
    if (!buf) return -1;
    memcpy(buf, text, len);
    buf[len] = 0;
    for (line = buf; line; line = end ? end + 1 : 0)
    {
        char *p, *hash;
        HdsInputRule r;
        end = strchr(line, '\n');
        if (end) *end = 0;
        lineNo++;
        hash = strchr(line, '#');
        if (hash) *hash = 0;
        p = line;
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (!*p) continue;
        memset(&r, 0, sizeof(r));
        if (!is_digit(*p)) goto bad;
        r.a = strtol(p, &p, 10);
        r.b = r.a;
        if (*p == '-')
        {
            if (!is_digit(p[1])) goto bad;
            r.b = strtol(p + 1, &p, 10);
        }
        if (r.b < r.a) goto bad;
        for (;;)
        {
            char tok[64];
            int k = 0;
            while (*p == ' ' || *p == '\t' || *p == '\r') p++;
            if (!*p) break;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && k < 63) tok[k++] = *p++;
            tok[k] = 0;
            if (!strcmp(tok, "touch"))
            {
                while (*p == ' ' || *p == '\t') p++;
                r.touch = 1;
                r.x = (int)strtol(p, &p, 10);
                if (*p == ',') r.y = (int)strtol(p + 1, &p, 10);
            }
            else if (parse_keys(tok, &r.keys)) goto bad;
        }
        if (s->count == cap)
        {
            HdsInputRule *n;
            cap = cap ? cap * 2 : 32;
            n = (HdsInputRule *)realloc(s->rules, (size_t)cap * sizeof(HdsInputRule));
            if (!n) goto bad;
            s->rules = n;
        }
        s->rules[s->count++] = r;
        if (r.b > s->lastFrame) s->lastFrame = r.b;
    }
    free(buf);
    return 0;
bad:
    if (errLine) *errLine = lineNo;
    free(buf);
    hds_input_free(s);
    return -1;
}

void hds_input_at(const HdsInputScript *s, long frame, u16 *keys, int *touch, int *x, int *y)
{
    int i;
    *keys = 0;
    *touch = 0;
    *x = *y = 0;
    for (i = 0; i < s->count; i++)
    {
        const HdsInputRule *r = &s->rules[i];
        if (frame < r->a || frame > r->b) continue;
        *keys |= r->keys;
        if (r->touch) { *touch = 1; *x = r->x; *y = r->y; }
    }
}
