#include "json.h"
#define JSMN_STRICT 1
#define JSMN_PARENT_LINKS 1
#include "jsmn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

JSON_List *JSON::List() { return new JSON_List(); }

JSON_Object *JSON::Obj() { return new JSON_Object(); }

// static const char *types[] = { "???", "OBJ", "LST", "STR", "PRM", "KEY" };

static int parse_json(char *text, size_t text_size, jsmntok_t *tokens, size_t token_count)
{
    jsmn_parser parser;
    jsmn_init(&parser);
    int num_tokens = jsmn_parse(&parser, text, text_size, tokens, token_count);
    return num_tokens;
}

static int hex_value(char c)
{
    return (c <= '9') ? (c - '0') : ((c & 0x0f) + 9);
}

static int hex_code(const char *s)
{
    int code = 0;
    for (int i = 0; i < 4; i++) {
        code = (code << 4) | hex_value(s[i]);
    }
    return code;
}

// Decodes the escapes of the string at `s`, which jsmn has checked. The result is
// never longer. A code above 7F becomes UTF-8; a zero or half of a surrogate pair
// becomes '?'.
static void unescape(char *s)
{
    char *d = s;
    for (; *s; s++) {
        if (*s != '\\') {
            *d++ = *s;
            continue;
        }
        s++;
        switch (*s) {
        case 'b': *d++ = '\b'; break;
        case 'f': *d++ = '\f'; break;
        case 'n': *d++ = '\n'; break;
        case 'r': *d++ = '\r'; break;
        case 't': *d++ = '\t'; break;
        case 'u': {
            int code = hex_code(s + 1);
            s += 4;
            if ((code >= 0xD800) && (code < 0xDC00) && (s[1] == '\\') && (s[2] == 'u')) {
                int low = hex_code(s + 3);
                if ((low >= 0xDC00) && (low < 0xE000)) {
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    s += 6;
                }
            }
            if ((code == 0) || ((code >= 0xD800) && (code < 0xE000))) {
                code = '?';
            }
            if (code < 0x80) {
                *d++ = code;
            } else if (code < 0x800) {
                *d++ = 0xC0 | (code >> 6);
                *d++ = 0x80 | (code & 0x3F);
            } else {
                if (code < 0x10000) {
                    *d++ = 0xE0 | (code >> 12);
                } else {
                    *d++ = 0xF0 | (code >> 18);
                    *d++ = 0x80 | ((code >> 12) & 0x3F);
                }
                *d++ = 0x80 | ((code >> 6) & 0x3F);
                *d++ = 0x80 | (code & 0x3F);
            }
            break;
        }
        default: *d++ = *s; break; // a quote, a slash or a backslash
        }
    }
    *d = 0;
}

static const char *skip_space(const char *p, const char *end)
{
    while ((p < end) && ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n'))) {
        p++;
    }
    return p;
}

// The skip functions below return the position after what they skip, or NULL if it
// is not there.

// jsmn has checked the escapes, but not for control characters.
static const char *skip_string(const char *p, const char *end)
{
    if ((p >= end) || (*p != '"')) {
        return NULL;
    }
    for (p++; (p < end) && (*p != '"'); p++) {
        if ((uint8_t)*p < 0x20) {
            return NULL;
        }
        if (*p == '\\') {
            p++;
        }
    }
    return (p < end) ? p + 1 : NULL;
}

static const char *skip_digits(const char *p, const char *end)
{
    const char *start = p;
    while ((p < end) && (*p >= '0') && (*p <= '9')) {
        p++;
    }
    return (p > start) ? p : NULL;
}

static const char *skip_number(const char *p, const char *end)
{
    if ((p < end) && (*p == '-')) {
        p++;
    }
    const char *start = p;
    p = skip_digits(p, end);
    if (!p || ((*start == '0') && (p > start + 1))) {
        return NULL;
    }
    if ((p < end) && (*p == '.')) {
        p = skip_digits(p + 1, end);
        if (!p) {
            return NULL;
        }
    }
    if ((p < end) && ((*p == 'e') || (*p == 'E'))) {
        p++;
        if ((p < end) && ((*p == '+') || (*p == '-'))) {
            p++;
        }
        p = skip_digits(p, end);
    }
    return p;
}

// A string, a number, true, false or null.
static const char *skip_scalar(const char *p, const char *end)
{
    static const char *const words[] = { "true", "false", "null" };

    if ((p < end) && (*p == '"')) {
        return skip_string(p, end);
    }
    for (int i = 0; i < 3; i++) {
        size_t length = strlen(words[i]);
        if (((size_t)(end - p) >= length) && (memcmp(p, words[i], length) == 0)) {
            return p + length;
        }
    }
    return skip_number(p, end);
}

// The name of an object member and the colon after it.
static const char *skip_name(const char *p, const char *end)
{
    p = skip_string(skip_space(p, end), end);
    if (!p) {
        return NULL;
    }
    p = skip_space(p, end);
    return ((p < end) && (*p == ':')) ? p + 1 : NULL;
}

// Checks what jsmn does not: commas, colons and the spelling of literals. Keeps the
// open brackets in a bit field instead of recursing, as task stacks are small.
static bool is_valid_json(const char *p, size_t size)
{
    const char *end = p + size;
    uint32_t objects = 0; // bit n is set if the bracket at depth n is a brace
    int depth = 0;

    while (p) {
        // a value is next
        p = skip_space(p, end);
        bool closed = false;
        if ((p < end) && ((*p == '{') || (*p == '['))) {
            bool object = (*p == '{');
            if (++depth >= 32) {
                return false;
            }
            objects = object ? (objects | (1UL << depth)) : (objects & ~(1UL << depth));
            p = skip_space(p + 1, end);
            closed = (p < end) && (*p == (object ? '}' : ']'));
            if (!closed) {
                if (object) {
                    p = skip_name(p, end);
                }
                continue;
            }
        } else {
            p = skip_scalar(p, end);
            if (!p) {
                return false;
            }
        }
        // after a value: closing brackets, then a comma or the end
        for (;;) {
            p = skip_space(p, end);
            bool object = (objects & (1UL << depth)) != 0;
            if (depth == 0) {
                return p == end;
            }
            if (p == end) {
                return false;
            }
            if (*p != (object ? '}' : ']')) {
                break;
            }
            p++;
            depth--;
        }
        if (*p != ',') {
            return false;
        }
        p = ((objects & (1UL << depth)) != 0) ? skip_name(p + 1, end) : p + 1;
    }
    return false;
}

// Appends `digit` to `value`, unless the result does not fit an integer.
static bool add_digit(uint32_t &value, uint32_t digit)
{
    if (value > (0x80000000UL - digit) / 10) {
        return false;
    }
    value = value * 10 + digit;
    return true;
}

// Reads a JSON number, which may be an integer although it is written as 1.0 or 1e3.
// Returns false if it is not, does not fit, or is a null.
static bool exact_integer(const char *p, int &out)
{
    bool negative = (*p == '-');
    bool fraction = false;
    uint32_t value = 0; // without the zeros at its end
    int scale = 0;      // the power of ten to multiply it with

    if (*p == 'n') {
        return false;
    }
    int zeros = 0;
    for (p += negative ? 1 : 0; *p && (*p != 'e') && (*p != 'E'); p++) {
        if (*p == '.') {
            fraction = true;
            continue;
        }
        scale -= fraction ? 1 : 0;
        if (*p == '0') {
            zeros++;
            continue;
        }
        for (; zeros && value; zeros--) {
            if (!add_digit(value, 0)) {
                return false;
            }
        }
        zeros = 0;
        if (!add_digit(value, *p - '0')) {
            return false;
        }
    }
    if (value) {
        scale += zeros;
        if (*p) {
            long exponent = strtol(p + 1, NULL, 10);
            scale += (exponent > 99) ? 99 : (exponent < -9999) ? -9999 : exponent;
        }
        if (scale < 0) {
            return false;
        }
        for (; scale; scale--) {
            if (!add_digit(value, 0)) {
                return false;
            }
        }
    }
    if ((value == 0x80000000UL) && !negative) {
        return false;
    }
    out = negative ? (int)(0 - value) : (int)value;
    return true;
}

static JSON *convert(char *text, jsmntok_t *tokens, size_t num_tokens, int flags)
{
    if (num_tokens == 0) {
        return NULL;
    }
    JSON **objects = (JSON **)malloc(sizeof(JSON *) * num_tokens);
    if (!objects) {
        return NULL;
    }
    memset(objects, 0, num_tokens * sizeof(JSON *));
    bool invalidJson = false;

    for (unsigned int i = 0; i < num_tokens; i++) {
        jsmntok_t *current = &(tokens[i]);
        if ((current->start < 0) || (current->end < current->start)) {
            invalidJson = true;
            break;
        }
        text[current->end] = 0;
        jsmntok_t *parent = current->parent < 0 ? NULL : (&tokens[current->parent]);

        switch (current->type) {
        case JSMN_STRING:
            // printf("STR %.*s\n", current->end - current->start, raw_space + current->start);
            if (!(flags & JSON_RAW_STRINGS)) {
                unescape(text + current->start);
            }
            //  If the parent is an object, then the string is a key value. For key values
            //  we don't create a string object.
            if (!parent || (parent->type != JSMN_OBJECT)) {
                objects[i] = new JSON_String(text + current->start);
            } else {
                current->type = JSMN_KEY;
            }
            break;
        case JSMN_PRIMITIVE:
            // printf("PRIM %.*s\n", current->end - current->start, raw_space + current->start);
            switch (text[current->start]) {
            case 't':
                objects[i] = new JSON_Bool(true);
                break;
            case 'f':
                objects[i] = new JSON_Bool(false);
                break;
            default:
                int value;
                if (!(flags & JSON_EXACT_INTEGERS)) {
                    value = strtol(text + current->start, NULL, 0);
                } else if (!exact_integer(text + current->start, value)) {
                    objects[i] = new JSON();
                    break;
                }
                objects[i] = new JSON_Integer(value);
            }
            break;
        case JSMN_ARRAY:
            objects[i] = JSON::List();
            // printf("LIST\n");
            break;
        case JSMN_OBJECT:
            objects[i] = new JSON_Object(true); //JSON::Obj();
            // printf("OBJ\n");
            break;
        case JSMN_KEY:
            printf("Warning! JSON Key encountered at %d\n", current->start);
            break;
        case JSMN_UNDEFINED:
            printf("Warning! JSON UNDEFINED encountered at %d\n", current->start);
            break;
        }

        // {
        //     jsmntok *t = current;
        //     printf("%d %s (%d-%d):'%.*s' P=%d\n", i, types[t->type], t->start, t->end, t->end - t->start, text + t->start, t->parent);
        // }

        // A second top-level value: the caller takes objects[0] only, so nothing
        // would ever own this one. Reject the document and free it here.
        if (!parent && i > 0) {
            invalidJson = true;
            delete objects[i];
            objects[i] = NULL;
        }

        if (parent) {
            if (parent->type == JSMN_KEY) {
                if (objects[i] == NULL) {
                    //printf("Internal error. Current object is (nil)\n");
                    invalidJson = true;
                } else {
                    JSON *o = objects[parent->parent];
                    if (!o || o->type() != eObject) {
                        //printf("Can't attach current object %s to item %d\n", objects[i]->render(), parent->parent);
                        invalidJson = true;
                        delete objects[i];
                        objects[i] = NULL;
                    } else {
                        ((JSON_Object *)o)->add(text + parent->start, objects[i]);
                    }
                }
            } else if (parent->type == JSMN_ARRAY) {
                JSON *o = objects[current->parent];
                if (!o || o->type() != eList || !objects[i]) {
                    invalidJson = true;
                    delete objects[i];
                    objects[i] = NULL;
                } else {
                    ((JSON_List *)o)->add(objects[i]);
                }
            } else if (objects[i]) {
                //printf("Current object %s cannot be attached.\n", objects[i]->render());
                invalidJson = true;
                delete objects[i];
                objects[i] = NULL;
            }
        }
    }
    JSON *retval = objects[0];
    if (invalidJson) {
        delete retval;
        retval = NULL;
    }
    free(objects); // This doesn't free the objects themselves, but the array with pointers to these objects.
    return retval;
}

int convert_text_to_json_objects(char *text, size_t text_size, size_t max_tokens, JSON **out, int flags)
{
    *out = NULL;
    if ((text_size == 0) || (max_tokens == 0)) {
        return JSMN_ERROR_ILLEGAL;
    }
    jsmntok_t *tokens = (jsmntok_t *)malloc(sizeof(jsmntok_t) * max_tokens);
    if (!tokens) {
        return JSON_ALLOC_FAILED;
    }
    // memset(tokens, 0, max_tokens * sizeof(jsmntok_t)); // not necessary?
    int tokens_used = parse_json(text, text_size, tokens, max_tokens);

    // for (int i=0;i<tokens_used;i++) {
    //     jsmntok *t = &tokens[i];
    //     printf("%d %s (%d-%d):'%.*s' P=%d\n", i, types[t->type], t->start, t->end, t->end - t->start, text + t->start, t->parent);
    // }

    if ((tokens_used >= 0) && (flags & JSON_VALID_ONLY) && !is_valid_json(text, text_size)) {
        tokens_used = JSMN_ERROR_INVAL;
    }
    if (tokens_used < 0) {
        printf("Parsing JSON failed with error %d\n", tokens_used);
        free(tokens);
        return tokens_used;
    }
    *out = convert(text, tokens, tokens_used, flags);
    free(tokens);
    if (!(*out)) {
        return JSMN_ERROR_ILLEGAL;
    }
    return tokens_used;
}

#ifdef JSON_TEST
int main()
{
    // Try to build a JSON object
    JSON_Object obj;
    obj.add("integer", 1)
        ->add("string", "koeiereet")
        ->add("list",
              JSON::List()->add("hoi")->add(1)->add(obj.Obj()->add("kaas", 3)->add("eten", "lekker"))->add("listlast"))
        ->add("objlast", -1);
    printf("%s\n", obj.render());

    JSON *list = JSON::List()->add(1)->add(2)->add(3);
    printf("%s\n", list->render());
    delete list;
}
#endif
