// Host test of ContextMenu::perform_quick_seek and select_item (context_menu.cc), cut out
// of the file as they are: greyed-out items can't be found by typing or selected (#1317).
#include <stdio.h>
#include <string.h>
#include "host_test/host_test.h"
#include "pattern.h"

extern "C" void outbyte(int) { }

class UserInterface;

class Action {
    const char *name;
    bool enabled;
public:
    Action(const char *n, bool e) : name(n), enabled(e) { }
    const char *getDisplayName(UserInterface *) { return name; }
    bool isEnabled(void) { return enabled; }
};

// Stand-in for the part of IndexedList that the menu uses
class ActionList {
    Action *a[8];
    int count;
public:
    ActionList() : count(0) { }
    void append(Action *x) { a[count++] = x; }
    int get_elements(void) { return count; }
    Action *operator[](int i) { return (i >= 0 && i < count) ? a[i] : 0; }
};

class ContextMenu {
public:
    UserInterface *user_interface;
    ActionList actions;
    Action *selectedAction;
    int item_index;
    char quick_seek_string[32];
    int quick_seek_length;

    ContextMenu() : user_interface(0), selectedAction(0), item_index(0), quick_seek_length(0) { }
    bool perform_quick_seek(void);
    int select_item(void);
    bool type(const char *s) {
        quick_seek_length = strlen(s);
        strcpy(quick_seek_string, s);
        return perform_quick_seek();
    }
};

#include "output/menu_disabled.cc"

static Action eject("Flush/Eject", false), reset("Reset", false), on("Turn On", true), refresh("Refresh", true);

static void fill(ContextMenu &m)
{
    m.actions.append(&on);
    m.actions.append(&eject);
    m.actions.append(&reset);
    m.actions.append(&refresh);
}

TEST(MenuDisabled, TypingDoesNotFindAGreyedOutItem)
{
    ContextMenu m;
    fill(m);
    EXPECT_FALSE(m.type("flus"));
    EXPECT_EQ(0, m.item_index);
    EXPECT_TRUE(m.type("re")); // not Reset, that is greyed out
    EXPECT_EQ(3, m.item_index);
}

TEST(MenuDisabled, AGreyedOutItemCannotBeSelected)
{
    ContextMenu m;
    fill(m);
    m.item_index = 1;
    EXPECT_EQ(0, m.select_item());
    EXPECT_TRUE(m.selectedAction == 0);
    m.item_index = 3;
    EXPECT_EQ(1, m.select_item());
    EXPECT_TRUE(m.selectedAction == &refresh);
}
