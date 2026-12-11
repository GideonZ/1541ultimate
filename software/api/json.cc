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

static JSON *convert(char *text, jsmntok_t *tokens, size_t num_tokens)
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
            unescape(text + current->start);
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
                int value = strtol(text + current->start, NULL, 0);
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

int convert_text_to_json_objects(char *text, size_t text_size, size_t max_tokens, JSON **out)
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

    if (tokens_used < 0) {
        printf("Parsing JSON failed with error %d\n", tokens_used);
        free(tokens);
        return tokens_used;
    }
    *out = convert(text, tokens, tokens_used);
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
