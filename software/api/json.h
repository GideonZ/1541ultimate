#ifndef _JSON_H
#define _JSON_H
#include "mystring.h"
#include "dict.h"
#include "indexed_list.h"
#include <stdio.h>
#include "stream_ramfile.h"

class JSON_Object;
class JSON_List;
void url_encode(const char *src, mstring &dest);

typedef enum {
    eBase = 0,
    eString,
    eInteger,
    eBool,
    eObject,
    eList,
} JsonType_t;

class JSON
{
  public:
    JSON *parent;
    JSON() : parent(NULL) { }
    virtual const char *render() { return "base?"; }
    virtual const char *render_compact() { return render(); }
    virtual void render(StreamRamFile *s) { s->format("base?"); }
    virtual const char *url() { return render_compact(); }
    virtual void url(StreamRamFile *s) { render(s); }
    virtual ~JSON() {}
    virtual JsonType_t type() { return eBase; }
    static JSON_List *List();
    static JSON_Object *Obj();
};

// Writes `s` as a JSON string, with the quotes, to an mstring or a StreamRamFile.
static inline void json_put(mstring &out, char c) { out += c; }
static inline void json_put(StreamRamFile &out, char c) { out.charout(c); }

template <class T> void json_quote(T &out, const char *s)
{
    json_put(out, '"');
    for (; *s; s++) {
        uint8_t c = (uint8_t)*s;
        if (c < 0x20) {
            const char *hex = "0123456789ABCDEF";
            const char text[] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15] };
            for (int i = 0; i < 6; i++) {
                json_put(out, text[i]);
            }
            continue;
        }
        if ((c == '"') || (c == '\\')) {
            json_put(out, '\\');
        }
        json_put(out, *s);
    }
    json_put(out, '"');
}

class JSON_String : public JSON
{
    mstring str;
    mstring renderspace;
public:
    JSON_String(const char *s) {
        str += s;
    }
    JsonType_t type() { return eString; }
    const char *get_string() { return str.c_str(); }
    void set_string(const char *val) { str = val; }
    const char *render() {
        renderspace = "";
        json_quote(renderspace, str.c_str());
        return renderspace.c_str();
    }
    const char *render_compact() {
        return str.c_str();
    }
    void render(StreamRamFile *s) { json_quote(*s, str.c_str()); }
};

class JSON_Integer : public JSON
{
    int value;
    char work[12];
public:
    JSON_Integer(int v) : value(v) {}
    JsonType_t type() { return eInteger; }
    const char *render() {
        sprintf(work, "%d", value);
        return work;
    }
    void render(StreamRamFile *s) { s->format("%d", value); }
    int get_value() { return value; }
    void set_value(int val) { value = val; }
};

class JSON_Bool : public JSON
{
    bool value;
public:
    JSON_Bool(bool v) : value(v) {}
    JsonType_t type() { return eBool; }
    const char *render() {
        return value ? "true" : "false";
    }
    void render(StreamRamFile *s) {
        s->format(value ? "true" : "false");
    }
    bool get_value() { return value; }
    void set_value(bool val) { value = val; }
};

class JSON_Object : public JSON
{
    IndexedList<const char *>keys;
    IndexedList<JSON *>values;
    mstring renderspace;
    bool own_keys;
public:
    JSON_Object() : keys(4, NULL), values(4, NULL), own_keys(false) { }
    JSON_Object(bool owned) : keys(4, NULL), values(4, NULL), own_keys(owned) { }
    JsonType_t type() { return eObject; }

    ~JSON_Object() {
        for (int i=0;i<values.get_elements();i++) {
            delete values[i];
        }
        if (own_keys) {
            for (int i=0;i<keys.get_elements();i++) {
                delete[] keys[i];
            }
        }
    }

    void remove(JSON *el) {
        int idx = values.remove(el);
        if (idx >= 0) {
            if (own_keys) {
                delete[] keys[idx];
            }
            keys.remove_idx(idx);
        }
    }

    JSON_Object *add(const char *key, JSON *value) {
        if (own_keys) {
            // not using strdup, because we use delete[] above
            int len = strlen(key);
            char *newstr = new char[1+len];
            strcpy(newstr, key);
            keys.append(newstr);
        } else {
            keys.append(key);
        }
        values.append(value);
        value->parent = this;
        return this;
    }

    JSON_Object *add(const char *key, const char *str) {
        return add(key, new JSON_String(str));
    }

    JSON_Object *add(const char *key, int val) {
        return add(key, new JSON_Integer(val));
    }

    JSON_Object *add(const char *key, const bool val) {
        return add(key, new JSON_Bool(val));
    }

    JSON_Object *set(const char *key, int val) {
        for (int i=0;i<keys.get_elements();i++) {
            if (strcasecmp(keys[i], key) == 0) { // key exists!
                delete values[i];
                values.replace_idx(i, new JSON_Integer(val));
                values[i]->parent = this;
                return this;
            }
        }
        return add(key, val);
    }

    JSON_Object *set(const char *key, bool b) {
        for (int i=0;i<keys.get_elements();i++) {
            if (strcasecmp(keys[i], key) == 0) { // key exists!
                delete values[i];
                values.replace_idx(i, new JSON_Bool(b));
                values[i]->parent = this;
                return this;
            }
        }
        return add(key, b);
    }

    JSON_Object *set(const char *key, const char *str) {
        for (int i=0;i<keys.get_elements();i++) {
            if (strcasecmp(keys[i], key) == 0) { // key exists!
                delete values[i];
                values.replace_idx(i, new JSON_String(str));
                values[i]->parent = this;
                return this;
            }
        }
        return add(key, str);
    }

    const char *render() {
        renderspace = "{ \n";
        for (int i=0;i<keys.get_elements();i++) {
            renderspace += "  ";
            json_quote(renderspace, keys[i]);
            renderspace += " : ";
            renderspace += values[i]->render();
            if (i != keys.get_elements()-1) {
                renderspace += ",";
            }
            renderspace += "\n";
        }
        renderspace += "}";
        return renderspace.c_str();
    }

    const char *render_compact() {
        renderspace = "{";
        for (int i=0;i<keys.get_elements();i++) {
            renderspace += keys[i];
            renderspace += ":";
            renderspace += values[i]->render_compact();
            if (i != keys.get_elements()-1) {
                renderspace += ",";
            }
        }
        renderspace += "}";
        return renderspace.c_str();
    }

    void render(StreamRamFile *s) {
        s->format("{ \n");
        for (int i=0;i<keys.get_elements();i++) {
            s->format("  ");
            json_quote(*s, keys[i]);
            s->format(" : ");
            values[i]->render(s);
            if (i != keys.get_elements()-1) {
                s->charout(',');
            }
            s->charout('\n');
        }
        s->charout('}');
    }


    const char *url() {
        renderspace = "";
        for (int i=0;i<keys.get_elements();i++) {
            renderspace += keys[i];
            renderspace += "=";
            const char *val = values[i]->render_compact();
            url_encode(val, renderspace); // this will add!
            if (i != keys.get_elements()-1) {
                renderspace += "&";
            }
        }
        return renderspace.c_str();
    }

    void url(StreamRamFile *s) {
        for (int i=0;i<keys.get_elements();i++) {
            s->format("%s", keys[i]);
            s->charout('=');
            const char *val = values[i]->render_compact();
            renderspace = "";
            url_encode(val, renderspace);
            s->format("%s", renderspace.c_str());
            if (i != keys.get_elements()-1) {
                s->charout('&');
            }
        }
    }

    JSON * get(const char *key) {
        for (int i=0;i<keys.get_elements();i++) {
            if (strcasecmp(key, keys[i]) == 0) {
                return values[i];
            }
        }
        return NULL;
    }

    const char *string_or(const char *key, const char *alt) {
        JSON *val = get(key);
        if (!val || val->type() != eString) {
            return alt;
        }
        return ((JSON_String *)val)->get_string();
    }

    int int_or(const char *key, const int alt) {
        JSON *val = get(key);
        if (!val || val->type() != eInteger) {
            return alt;
        }
        return ((JSON_Integer *)val)->get_value();
    }

    IndexedList<const char *> *get_keys() {
        return &keys;
    }

    IndexedList<JSON *> *get_values() {
        return &values;
    }
};

class JSON_List : public JSON
{
    IndexedList<JSON *> members;
    mstring renderspace;
public:
    JSON_List() : members(4, NULL) { }
    JsonType_t type() { return eList; }

    ~JSON_List() {
        for (int i=0;i<members.get_elements();i++) {
            delete members[i];
        }
    }

    int get_num_elements() {
        return members.get_elements();
    }
    JSON * operator[] (int i) {
        return members[i];
    }

    void remove(JSON *el) {
        members.remove(el);
    }

    JSON_List *add(JSON *value) {
        members.append(value);
        value->parent = this;
        return this;
    }

    JSON_List *add(const char *str) {
        add(new JSON_String(str));
        return this;
    }

    JSON_List *add(int val) {
        add(new JSON_Integer(val));
        return this;
    }

    JSON_List *add(const bool val) {
        add(new JSON_Bool(val));
        return this;
    }

    const char *render() {
        renderspace = "[ ";
        for (int i=0;i<members.get_elements();i++) {
            renderspace += members[i]->render();
            if (i != members.get_elements()-1) {
                renderspace += ", ";
            }
        }
        renderspace += " ]";
        return renderspace.c_str();
    }

    const char *render_compact() {
        renderspace = "[";
        for (int i=0;i<members.get_elements();i++) {
            renderspace += members[i]->render_compact();
            if (i != members.get_elements()-1) {
                renderspace += ",";
            }
        }
        renderspace += "]";
        return renderspace.c_str();
    }

    void render(StreamRamFile *s) {
        s->format("[ ");
        for (int i=0;i<members.get_elements();i++) {
            members[i]->render(s);
            if (i != members.get_elements()-1) {
                s->format(", ");
            }
        }
        s->format(" ]");
    }
};

// Returns the number of JSON values, names included, or one of these errors. They are
// part of the replies of the REST API. The text is overwritten.
#define JSON_TOO_MANY_VALUES (-1)       // more than max_values
#define JSON_INVALID (-2)
#define JSON_INCOMPLETE (-3)            // the text ends too early
#define JSON_ILLEGAL (-4)               // there is no text, or its values do not form a whole
#define JSON_ALLOC_FAILED (-10)
int convert_text_to_json_objects(char *text, size_t text_size, size_t max_values, JSON **out, int flags = 0);

#define JSON_VALID_ONLY     1   // refuse a text that is not valid JSON
#define JSON_EXACT_INTEGERS 2   // with the above: a null, or a number that is not a 32 bit integer, has the type eBase
#define JSON_RAW_STRINGS    4   // do not decode the escapes in strings

// Lists and objects may be nested this deep, counted from the root. Task stacks are
// small, and rendering and deleting them recurses.
#define JSON_MAX_DEPTH 31

#endif
