#include "../../io/usb/tests/host_test/host_test.h"
#include "../json.h"

#include <string.h>

extern "C" void outbyte(int)
{
}

static JSON *parse(const char *body, int &result, int flags = 0)
{
    char text[256];
    strncpy(text, body, sizeof(text) - 1);
    text[sizeof(text) - 1] = 0;
    JSON *obj = NULL;
    result = convert_text_to_json_objects(text, strlen(text), 1024, &obj, flags);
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

static const int STRICT = JSON_VALID_ONLY | JSON_EXACT_INTEGERS;

// The type of the first element of the list in `body`.
static JsonType_t element_type(const char *body, int flags)
{
    int result;
    JSON *obj = parse(body, result, flags);
    JsonType_t type = eObject;
    if (obj && (obj->type() == eList)) {
        type = (*(JSON_List *)obj)[0]->type();
    }
    delete obj;
    return type;
}

TEST(JsonValidTest, MalformedJsonIsRefused)
{
    static const char *const bodies[] = {
        "[}", "{]", "]", "[]]", "{1:2}", "[\"\\x\"]", "[\"\\u12G4\"]", "[\"\\u123\"]",
        "[1,]", "[,1]", "[1,,2]", "[1 2]", "{\"a\":1,}", "{,}", "{\"a\":}", "{\"a\":,\"b\":1}",
        "{\"a\",\"b\"}", "{\"a\" \"b\"}", "[1abc]", "[01]", "[-01]", "[0x10]", "[-]", "[1.]", "[.5]",
        "[1e]", "[+1]", "[truex]", "[fals]", "[nul]", "[True]", "[] x", "{},", "[]:",
        "[\"a\nb\"]", "[\"\x1f\"]",
    };
    for (size_t i = 0; i < sizeof(bodies) / sizeof(bodies[0]); i++) {
        int result;
        JSON *obj = parse(bodies[i], result, JSON_VALID_ONLY);
        EXPECT_EQ(-2, result);
        EXPECT_TRUE(obj == NULL);
        delete obj;
    }
}

TEST(JsonValidTest, IncompleteJsonIsRefused)
{
    static const char *const bodies[] = {
        "[", "{", "[1,", "[1", "{\"a\"", "{\"a\":", "{\"a\":1", "[[]", "\"a", "[\"a\\", "1", "true",
    };
    for (size_t i = 0; i < sizeof(bodies) / sizeof(bodies[0]); i++) {
        int result;
        JSON *obj = parse(bodies[i], result, JSON_VALID_ONLY);
        EXPECT_EQ(JSON_INCOMPLETE, result);
        EXPECT_TRUE(obj == NULL);
        delete obj;
    }
}

// These numbers are in the replies of the REST API.
TEST(JsonValidTest, TheErrorTellsWhatIsWrong)
{
    static const struct { const char *body; int error; } cases[] = {
        { "", -4 }, { " ", -2 }, { "[] []", -2 }, { "[,,", -3 }, { "{\"a\":[1,}", -2 }, { "{\"a\":[1,,2}", -2 },
        { "{\"a\" 1", -2 }, { "{\"a\" \"b\"", -3 }, { "[1,,x", -2 }, { "[1 2", -3 }, { "[01", -3 }, { "{}}", -2 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int result;
        JSON *obj = parse(cases[i].body, result, JSON_VALID_ONLY);
        EXPECT_EQ(cases[i].error, result);
        EXPECT_TRUE(obj == NULL);
        delete obj;
    }
}

// Names count as well.
TEST(JsonValidTest, TheNumberOfValuesIsLimited)
{
    for (int max = 5; max <= 6; max++) {
        char text[] = "{\"a\":[1,{},\"b\"]}";
        JSON *obj = NULL;
        int result = convert_text_to_json_objects(text, strlen(text), max, &obj, STRICT);
        EXPECT_EQ((max == 6) ? 6 : JSON_TOO_MANY_VALUES, result);
        EXPECT_EQ((max == 6), (obj != NULL));
        delete obj;
    }
}

TEST(JsonValidTest, ValidJsonIsAccepted)
{
    static const char *const bodies[] = {
        "{}", "[]", " { } ", "[ ]\r\n", "[[],{}]", "[{\"a\":1},[1,2]]", "[[1],{\"a\":[]},2]", "{\"a\":{}}",
        "\"x\"", "[0,-0,10,-7]", "[true,false,null]", "[1.5,-0.25,1e3,1E+3,2.5e-1]",
        "{\"a\" : [ 1 , { \"b\" : \"c\" } ] ,\n\t\"d\":true}",
        "[\"\",\"\\\"\",\"\\\\\",\"a\\\\\\\"]\",\"{[,:\",\"\\u0041\",\"\xff\"]",
    };
    for (size_t i = 0; i < sizeof(bodies) / sizeof(bodies[0]); i++) {
        int result;
        JSON *obj = parse(bodies[i], result, STRICT);
        EXPECT_TRUE(result > 0);
        EXPECT_TRUE(obj != NULL);
        delete obj;
    }
}

TEST(JsonValidTest, NestingIsLimited)
{
    for (int depth = 31; depth <= 32; depth++) {
        char body[80] = { 0 };
        int result;
        memset(body, '[', depth);
        memset(body + depth, ']', depth);
        JSON *obj = parse(body, result, JSON_VALID_ONLY);
        EXPECT_EQ((depth == 31), (result > 0));
        delete obj;
    }
}

// The integer in a list of one, or -99 if it is not one.
static int parsed_integer(const char *number)
{
    char body[80];
    int result;
    int value = -99;
    sprintf(body, "[%s]", number);
    JSON *obj = parse(body, result, STRICT);
    if (obj && ((*(JSON_List *)obj)[0]->type() == eInteger)) {
        value = ((JSON_Integer *)(*(JSON_List *)obj)[0])->get_value();
    }
    delete obj;
    return value;
}

TEST(JsonIntegerTest, IntegersMayBeWrittenInAnyWay)
{
    EXPECT_EQ(0, parsed_integer("0"));
    EXPECT_EQ(0, parsed_integer("-0"));
    EXPECT_EQ(0, parsed_integer("0.00e5"));
    EXPECT_EQ(0, parsed_integer("0e-5"));
    EXPECT_EQ(1, parsed_integer("1.0"));
    EXPECT_EQ(1, parsed_integer("1e0"));
    EXPECT_EQ(1000, parsed_integer("1e3"));
    EXPECT_EQ(1000, parsed_integer("1E+03"));
    EXPECT_EQ(-20, parsed_integer("-2.0e1"));
    EXPECT_EQ(15, parsed_integer("1.50e1"));
    EXPECT_EQ(10203, parsed_integer("10203"));
    EXPECT_EQ(1, parsed_integer("0.0001e4"));
    EXPECT_EQ(1, parsed_integer("100000000000000000000e-20"));
    EXPECT_EQ(2147483647, parsed_integer("2147483647"));
    EXPECT_EQ(-2147483647 - 1, parsed_integer("-2147483648"));
}

TEST(JsonIntegerTest, OtherNumbersAreNotIntegers)
{
    EXPECT_EQ(eBase, element_type("[1.9]", STRICT));
    EXPECT_EQ(eBase, element_type("[-0.5]", STRICT));
    EXPECT_EQ(eBase, element_type("[15e-1]", STRICT));
    EXPECT_EQ(eBase, element_type("[1e-99999999]", STRICT));
    EXPECT_EQ(eBase, element_type("[1e99999999]", STRICT));
    EXPECT_EQ(eBase, element_type("[1e-99999999999999999999]", STRICT));
    EXPECT_EQ(eBase, element_type("[1e21474836483]", STRICT));
    EXPECT_EQ(eBase, element_type("[1e10]", STRICT));
    EXPECT_EQ(eBase, element_type("[2147483648]", STRICT));
    EXPECT_EQ(eBase, element_type("[-2147483649]", STRICT));
    EXPECT_EQ(eBase, element_type("[4294967297]", STRICT));
    EXPECT_EQ(eBase, element_type("[10000000001]", STRICT));
    EXPECT_EQ(eBase, element_type("[null]", STRICT));
    EXPECT_EQ(eBool, element_type("[true]", STRICT));
    EXPECT_EQ(eBool, element_type("[false]", STRICT));
    EXPECT_EQ(eString, element_type("[\"1.9\"]", STRICT));
    EXPECT_EQ(eInteger, element_type("[1.9]", JSON_VALID_ONLY));
    EXPECT_EQ(eInteger, element_type("[null]", 0));
}

TEST(JsonValidTest, WithoutFlagsItIsNotChecked)
{
    int result;
    JSON *obj = parse("{\"a\":[1,],}", result);
    EXPECT_TRUE(result > 0);
    delete obj;
}
