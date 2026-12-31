/*
 * The numbers of the printer's files, <output file>-001.png and so on: used for the pages of the
 * matrix printers and for the drawings of the plotter, so that both count the same way.
 */
#ifndef PAGE_NUMBER_H
#define PAGE_NUMBER_H

#include <stdio.h>
#include <string.h>
#include "filemanager.h"

/* The highest number in use for this output file and extension ("png"), 0 when there is none. */
static inline int highest_page_number(FileManager *fm, Path *path, const char *outfile, const char *extension)
{
    char dirname[64];
    const char *basename = strrchr(outfile, '/');
    int highest = 0;

    if (basename)
    {
        size_t length = basename - outfile;
        if (length >= sizeof(dirname))
            return 0;
        memcpy(dirname, outfile, length);
        dirname[length] = 0;
        basename++;
    }
    else
    {
        strcpy(dirname, ".");   /* No '/': the current directory */
        basename = outfile;
    }

    path->cd(dirname);
    IndexedList<FileInfo *> infos(8, NULL);
    if (fm->get_directory(path, infos, NULL) == FR_OK)
    {
        size_t baselength = strlen(basename);

        for (int i = 0; i < infos.get_elements(); i++)
        {
            FileInfo *inf = infos[i];
            const char *s = inf->lfname + baselength;

            /* The base name, and then -XXX.png and nothing more */
            if (!(inf->attrib & AM_DIR) && !strncmp(basename, inf->lfname, baselength) &&
                s[0] == '-' && s[1] >= '0' && s[1] <= '9' && s[2] >= '0' && s[2] <= '9' &&
                s[3] >= '0' && s[3] <= '9' && s[4] == '.' && !strcmp(s + 5, extension))
            {
                int number = (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
                if (number > highest)
                    highest = number;
            }
            delete inf;
        }
    }
    return highest;
}

#endif
