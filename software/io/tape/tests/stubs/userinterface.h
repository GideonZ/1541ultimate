// Stand-in for the user interface: the popups and the file name box that the tape code uses,
// recorded so that a test can read them back.
#ifndef TAPE_TESTS_USERINTERFACE_H
#define TAPE_TESTS_USERINTERFACE_H
#include <string>
#include <vector>
#include <set>
#include "keyboard.h"

#define BUTTON_OK     0x01
#define BUTTON_CANCEL 0x02
#define BUTTON_YES    0x04
#define BUTTON_NO     0x08

class UserInterface
{
public:
    static std::set<UserInterface *> &live() { static std::set<UserInterface *> s; return s; }
    static int &dead_calls() { static int n; return n; }   // methods called on a deleted object
    static bool is_live(UserInterface *ui) { return live().count(ui) != 0; }
    UserInterface() { live().insert(this); }
    ~UserInterface() { live().erase(this); }
    // Counts a call on a deleted object; true when the call is to be skipped (a sanitizer build runs it, to report it).
    bool dead() {
        if (live().count(this)) return false;
        dead_calls()++;
#ifdef __SANITIZE_ADDRESS__
        return false;
#else
        return true;
#endif
    }
    bool available = true;
    std::string name_to_give;            // what the string box returns
    std::vector<std::string> popups;     // every popup text, in order
    bool is_available() { if (dead()) return false; return available; }
    void appear() { if (dead()) return; available = true; }
    int popup(const char *msg, int) { if (dead()) return BUTTON_OK; popups.push_back(msg); return BUTTON_OK; }
    int string_box(const char *, char *buffer, int maxlen) {
        strncpy(buffer, name_to_give.c_str(), maxlen);
        buffer[maxlen] = 0;
        return (int)name_to_give.size();
    }
    void send_keystroke(int) { }
};
#endif
