#ifndef FILETYPE_SID_H
#define FILETYPE_SID_H

#include "filetypes.h"
#include "browsable_root.h"

class FileTypeSID : public FileType
{
	FileManager *fm;
	SubsysCommand *cmd;
	mstring path_string;
	mstring file_string;
	mstring ssl_filename;

	File *file;
	uint8_t sid_header[0x80];
	int header_version;
	int file_version;                      // the version in the file: header_version is 2 for a v1 file
	uint16_t song;
	uint16_t default_song;
	uint16_t start;
	uint16_t end;
	uint16_t header_location;
	uint32_t data_offset;
	uint16_t flags;
	bool header_valid;
	int number_of_songs;
	bool mus_file;
	bool sid_file;
	int load_length;                       // number of bytes to load into C64 memory
	int song_length_entries;               // v5: number of song length entries at the end of the file, 0 = none
	bool has_embedded_song_lengths;        // v5: song lengths read from the end of the SID file
	uint8_t embedded_song_lengths[0x200];  // in SSL format: minutes and seconds in BCD per song
	bool force_ulti_sids;                  // use the UltiSIDs for this tune, chosen by the user
	char metadata[3][0x61];                // name, author and released, complete and null-terminated

	SubsysResultCode_e prepare(bool);
	void getDataFileName(mstring &filename);
	SubsysResultCode_e seekC64Data(File *f, uint32_t dataOffset, uint16_t *loadAddress, int *bytesToSkip);
	SubsysResultCode_e readLoadRange(uint16_t *loadAddress, int *length);
	void load(void);
	int loadFile(File *file, int offset, int max_length);
	SubsysResultCode_e readEmbeddedSongLengths(uint32_t table_offset);
	bool tryLoadStereoMus(int offset);
    SubsysResultCode_e execute(SubsysCommand *cmd);
    static SubsysResultCode_e execute_st(SubsysCommand *cmd);
    int readHeader(void);
	SubsysResultCode_e processHeader(void);
	int createMusHeader(void);
    void showInfo(void);
    void readSongLengths(void);
	void configureMusEnv(int offsetLoadEnd);
    bool ConfigSIDs(void);
    void checkSidConfig(void);
public:
    FileTypeSID(BrowsableDirEntry *n);
	FileTypeSID(const char *filename, const char *sslfile, bool mus);

    ~FileTypeSID();

    int fetch_context_items(IndexedList<Action *> &list);
    static FileType *test_type(BrowsableDirEntry *obj);
	static SubsysResultCode_e play_file(const char *filename, const char *sslfile, int song);
};

#endif
