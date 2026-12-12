#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

JSON_List *JSON::List() { return new JSON_List(); }

JSON_Object *JSON::Obj() { return new JSON_Object(); }

static bool is_digit(char c)
{
    return (c >= '0') && (c <= '9');
}

// Reads four hex digits at `p`, and moves it. Returns their value, or an error.
static int read_hex(char *&p, char *end)
{
    int code = 0;
    for (int i = 0; i < 4; i++) {
        if ((p == end) || !*p) {
            return JSON_INCOMPLETE;
        }
        char c = *p++;
        char letter = c | 0x20;
        if (is_digit(c)) {
            c -= '0';
        } else if ((letter >= 'a') && (letter <= 'f')) {
            c = letter - 'a' + 10;
        } else {
            return JSON_INVALID;
        }
        code = (code << 4) | c;
    }
    return code;
}

// Reads the string that starts at `p`, after its quote, and moves `p` to the end of it.
// It is decoded in place: the result is never longer. A code above 7F becomes UTF-8; a
// zero or half of a surrogate pair becomes '?'. Returns an error, or 0. Clears `valid`
// if a control character makes it so.
static int read_string(char *&p, char *end, int flags, bool &valid)
{
    char *d = p;

    while ((p < end) && *p) {
        char c = *p++;
        if (c == '"') {
            *d = 0;
            return 0;
        }
        if (((uint8_t)c < 0x20) && (flags & JSON_VALID_ONLY)) {
            valid = false;
        }
        if (c != '\\') {
            *d++ = c;
            continue;
        }
        if (p == end) {
            break;
        }
        int code;
        c = *p++;
        if (c == 'u') {
            code = read_hex(p, end);
            if (code < 0) {
                return code;
            }
        } else {
            // each escape, and what it stands for
            static const char escapes[] = "\"\"\\\\//b\bf\fn\nr\rt\t";
            const char *e = escapes;
            while (*e != c) {
                e += 2;
                if (!*e) {
                    return JSON_INVALID;
                }
            }
            code = e[1];
        }
        if (flags & JSON_RAW_STRINGS) {
            d = p;
            continue;
        }
        if (((code >> 10) == 0x36) && (end - p >= 6) && (p[0] == '\\') && (p[1] == 'u')) {
            char *next = p + 2;
            int low = read_hex(next, end);
            if ((low >> 10) == 0x37) {
                code = 0x10000 + ((code & 0x3FF) << 10) + (low & 0x3FF);
                p = next;
            }
        }
        if ((code == 0) || ((code >> 11) == 0x1B)) {
            code = '?';
        }
        if (code < 0x80) {
            *d++ = code;
            continue;
        }
        int shift = (code < 0x800) ? 6 : (code < 0x10000) ? 12 : 18;
        *d++ = (0xF80 >> (shift / 6)) | (code >> shift);
        while (shift) {
            shift -= 6;
            *d++ = 0x80 | ((code >> shift) & 0x3F);
        }
    }
    return JSON_INCOMPLETE;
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

// Reads the number between `p` and `end`. Returns false if it is malformed. Sets
// `exact` if it is an integer that fits, which may be written as 1.0 or 1e3.
static bool read_number(const char *p, const char *end, int &result, bool &exact)
{
    bool negative = (*p == '-');
    bool fraction = false;
    uint32_t value = 0; // without the zeros at its end
    int zeros = 0;
    int scale = 0;      // the power of ten to multiply it with
    const char *start;

    exact = true;
    p += negative ? 1 : 0;
    for (;;) {
        for (start = p; (p < end) && is_digit(*p); p++) {
            scale -= fraction ? 1 : 0;
            zeros++;
            if (*p != '0') {
                for (; zeros > 1; zeros--) {
                    exact = exact && add_digit(value, 0);
                }
                zeros = 0;
                exact = exact && add_digit(value, *p - '0');
            }
            if (!value) {
                zeros = 0;
            }
        }
        if ((p == start) || (!fraction && (*start == '0') && (p > start + 1))) {
            return false;
        }
        if (fraction || (p == end) || (*p != '.')) {
            break;
        }
        fraction = true;
        p++;
    }
    if ((p < end) && ((*p | 0x20) == 'e')) {
        int exponent = 0;
        bool minus = (++p < end) && (*p == '-');
        if ((p < end) && (minus || (*p == '+'))) {
            p++;
        }
        for (start = p; (p < end) && is_digit(*p); p++) {
            if (exponent < 100000) {
                exponent = exponent * 10 + (*p - '0');
            }
        }
        if (p == start) {
            return false;
        }
        scale += minus ? -exponent : exponent;
    }
    if (p != end) {
        return false;
    }
    for (scale += zeros; value && exact && scale; scale--) {
        exact = (scale > 0) && add_digit(value, 0);
    }
    if ((value == 0x80000000UL) && !negative) {
        exact = false;
    }
    result = negative ? (int)(0 - value) : (int)value;
    return true;
}

// Makes an object of the literal or number between `p` and `end`, or returns NULL.
static JSON *read_scalar(const char *p, const char *end, int flags)
{
    const char *word = (*p == 't') ? "true" : (*p == 'f') ? "false" : (*p == 'n') ? "null" : NULL;
    int value;
    bool exact = false;

    if (flags & JSON_VALID_ONLY) {
        if (!word) {
            if (!read_number(p, end, value, exact)) {
                return NULL;
            }
        } else if (((size_t)(end - p) != strlen(word)) || (memcmp(p, word, end - p) != 0)) {
            return NULL;
        }
    }
    if (word && (*p != 'n')) {
        return new JSON_Bool(*p == 't');
    }
    if (!(flags & JSON_EXACT_INTEGERS)) {
        value = strtol(p, NULL, 0);
    } else if (!exact) {
        return new JSON();
    }
    return new JSON_Integer(value);
}

// Lists and objects may be nested this deep. Task stacks are small, and deleting them
// recurses.
#define JSON_MAX_DEPTH 31

// Parses the text into `root`. What is in there when it fails is for the caller to delete.
// A text may be wrong in two ways. What makes no sense at all is an error right away. For
// the rest, `valid` is cleared, and reading goes on without making objects: the error is
// the first one of the other kind, if there is one.
// `frames` has room for max_values characters. It holds what the next value belongs to: the
// opening brackets, and what had a colon after it. That is a quote for a string, or a 'v'
// if it has a value already, and an 'x' for a number. A closing bracket replaces the
// opening one, as a misplaced colon may bring frames back.
static int parse(char *p, char *end, char *frames, int max_values, JSON *&root, int flags)
{
    bool strict = (flags & JSON_VALID_ONLY) != 0;
    bool valid = true;
    int count = 0;
    int depth = 0;            // the number of brackets in `frames`
    int top = 0;              // the number of frames
    int last_top = 0;         // the number of frames that led to the last value or name
    char last = 0;            // the frame for that one, which a colon adds
    char outer = 0;           // the last bracket that was opened outside all others
    JSON *current = NULL;     // the innermost open list or object
    const char *name = NULL;
    enum { eOpened, eValue, eComma, eName, eColon } previous = eOpened;

    while (p < end) {
        char *start = p;
        char c = *p++;
        char frame = top ? frames[top - 1] : 0;

        switch (c) {
        case 0: // ends the text, which is not valid then
            valid = valid && !strict;
            p = end;
            continue;
        case ' ':
        case '\t':
        case '\r':
        case '\n':
            continue;
        case ':':
            valid = valid && ((previous == eName) || (!strict && (last != '"')));
            previous = eColon;
            if (count) {
                top = last_top;
                frames[top++] = last;
            }
            continue;
        case ',':
            valid = valid && (!strict || ((previous == eValue) && depth));
            previous = eComma;
            if ((frame == '"') || (frame == 'v') || (frame == 'x')) {
                top--;
            }
            continue;
        case '}':
        case ']': {
            char opening = (c == '}') ? '{' : '[';
            if (!depth && top && (outer == opening)) {
                continue;
            }
            while (top && (frames[top - 1] != '{') && (frames[top - 1] != '[')) {
                top--;
            }
            if (!top || (frames[--top] != opening)) {
                return JSON_INVALID;
            }
            valid = valid && (!strict || (previous == eOpened) || (previous == eValue));
            if (valid) {
                current = current->parent;
            }
            frames[top] = c;
            if (last_top == top) {
                last = c; // it is empty
            }
            previous = eValue;
            depth--;
            continue;
        }
        case '{':
        case '[':
            break;
        case '"': {
            int error = read_string(p, end, flags, valid);
            if (error) {
                return error;
            }
            break;
        }
        default:
            if ((!is_digit(c) && !strchr("-tfn", c)) || (frame == '{') || (frame == '}') || (frame == 'v')) {
                return JSON_INVALID;
            }
            for (; (p < end) && !strchr(" \t\r\n,]}", *p); p++) {
                if ((*p < ' ') || (*p > '~')) {
                    return JSON_INVALID;
                }
            }
            if ((p == end) || !*p) {
                return JSON_INCOMPLETE;
            }
        }

        // a value, or the name of one
        if (++count > max_values) {
            return JSON_TOO_MANY_VALUES;
        }
        bool bracket = (c == '{') || (c == '[');
        if (bracket && ((frame == '{') || (frame == '}'))) {
            return JSON_INVALID;
        }
        if (strict) {
            valid = valid && ((frame == '"') ? (previous == eColon) : ((previous == eOpened) || (previous == eComma)));
        }
        last_top = top;
        last = (bracket || (c == '"')) ? c : 'x';
        if (frame == '{') {
            name = start + 1;
            previous = eName;
            continue;
        }
        valid = valid && ((frame == '"') || (frame == '[') || (!frame && !root));
        if (bracket && (++depth > JSON_MAX_DEPTH) && strict) {
            valid = false;
        }
        if (valid) {
            JSON *value = (c == '{') ? new JSON_Object(true) :
                          (c == '[') ? (JSON *)JSON::List() :
                          (c == '"') ? new JSON_String(start + 1) : read_scalar(start, p, flags);
            if (!value) {
                valid = false;
            } else if (!frame) {
                root = value;
            } else if (frame == '[') {
                ((JSON_List *)current)->add(value);
            } else {
                ((JSON_Object *)current)->add(name, value);
            }
            if (bracket) {
                current = value;
            }
        }
        if (frame == '"') {
            frames[top - 1] = 'v';
        } else if (!frame) {
            outer = c;
        }
        if (bracket) {
            frames[top++] = c;
        }
        previous = bracket ? eOpened : eValue;
    }
    if (depth) {
        return JSON_INCOMPLETE;
    }
    return (valid && root) ? count : strict ? JSON_INVALID : JSON_ILLEGAL;
}

int convert_text_to_json_objects(char *text, size_t text_size, size_t max_values, JSON **out, int flags)
{
    *out = NULL;
    if ((text_size == 0) || (max_values == 0)) {
        return JSON_ILLEGAL;
    }
    char *frames = (char *)malloc(max_values);
    if (!frames) {
        return JSON_ALLOC_FAILED;
    }
    int result = parse(text, text + text_size, frames, max_values, *out, flags);
    free(frames);
    if (result < 0) {
        printf("Parsing JSON failed with error %d\n", result);
        delete *out;
        *out = NULL;
    }
    return result;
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
