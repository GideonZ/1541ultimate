#include "../../io/usb/tests/host_test/host_test.h"
#include "../json.h"

#include <string.h>

extern "C" void outbyte(int)
{
}

static JSON *parse(const char *body, int &result)
{
    char text[256];
    strncpy(text, body, sizeof(text) - 1);
    text[sizeof(text) - 1] = 0;
    JSON *obj = NULL;
    result = convert_text_to_json_objects(text, strlen(text), 1024, &obj);
    return obj;
}

// The string in a list of one.
static mstring parsed_string(const char *body)
{
    int result;
    mstring text("none");
    JSON *obj = parse(body, result);
    if (obj && (obj->type() == eList)) {
        JSON *element = (*(JSON_List *)obj)[0];
        if (element->type() == eString) {
            text = ((JSON_String *)element)->get_string();
        }
    }
    delete obj;
    return text;
}

TEST(JsonStringTest, EscapesAreDecoded)
{
    EXPECT_TRUE(parsed_string("[\"plain\"]") == "plain");
    EXPECT_TRUE(parsed_string("[\"\"]") == "");
    EXPECT_TRUE(parsed_string("[\"a\\\"b\\\\c\\/d\"]") == "a\"b\\c/d");
    EXPECT_TRUE(parsed_string("[\"\\b\\f\\n\\r\\t\"]") == "\b\f\n\r\t");
    EXPECT_TRUE(parsed_string("[\"\\u0041\\u00e4\\u20AC!\"]") == "A\xC3\xA4\xE2\x82\xAC!");
    EXPECT_TRUE(parsed_string("[\"\\uD83D\\uDE00!\"]") == "\xF0\x9F\x98\x80!");
    EXPECT_TRUE(parsed_string("[\"\\udbff\\udfff\"]") == "\xF4\x8F\xBF\xBF");
    EXPECT_TRUE(parsed_string("[\"\\u0000\\uD83D\\u0041\\uDE00\\uD83D\\n\"]") == "??A??\n");
}

TEST(JsonStringTest, WhatIsWrittenIsReadBack)
{
    static const char *const strings[] = {
        "", "plain", "A\"B", "A\\B", "\\", "\"\"", "\",\"q", "a\nb\x01\x1f", "\xC3\xA4", "/a/",
    };
    for (size_t i = 0; i < sizeof(strings) / sizeof(strings[0]); i++) {
        JSON_Object *root = JSON::Obj();
        root->add("value", strings[i]);
        root->add(strings[i], 1);
        root->add("list", JSON::List()->add(strings[i]));

        StreamRamFile stream(16);
        root->render(&stream);
        char streamed[256] = { 0 };
        int length = stream.getLength();
        ASSERT_TRUE(length < (int)sizeof(streamed));
        for (int n = 0, got; n < length; n += got) {
            got = stream.read(streamed + n, length - n);
            ASSERT_TRUE(got > 0);
        }
        EXPECT_TRUE(strcmp(streamed, root->render()) == 0);

        int result;
        JSON *obj = parse(root->render(), result);
        ASSERT_TRUE(obj != NULL);
        JSON_Object *read = (JSON_Object *)obj;
        EXPECT_TRUE(strcmp(read->string_or("value", "none"), strings[i]) == 0);
        EXPECT_EQ(1, read->int_or(strings[i], 0));
        JSON_List *list = (JSON_List *)read->get("list");
        ASSERT_TRUE(list != NULL);
        EXPECT_TRUE(strcmp(((JSON_String *)(*list)[0])->get_string(), strings[i]) == 0);
        delete obj;
        delete root;
    }
}
