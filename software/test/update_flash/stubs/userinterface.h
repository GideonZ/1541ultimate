#ifndef USERINTERFACE_H
#define USERINTERFACE_H
class UserInterface {
public:
    int answers[8], asked;
    char last[128];
    int popup(const char *msg, int count, const char **names, const char *keys);
};
#endif
