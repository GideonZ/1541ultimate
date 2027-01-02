/*
 * browsable_root.h
 *
 *  Created on: May 5, 2015
 *      Author: Gideon
 */

#ifndef USERINTERFACE_BROWSABLE_ROOT_H_
#define USERINTERFACE_BROWSABLE_ROOT_H_

#include "browsable.h"
#include "filemanager.h"
#include "filetypes.h"
#include "x00_wrapper.h"
#include "size_str.h"
#include "user_file_interaction.h"
#include "network_interface.h"
#include "assembly_search.h"

class UserInterface;

class BrowsableNetwork : public Browsable
{
    Browsable *parent;
    int index;

  public:
    BrowsableNetwork(Browsable *parent, int index)
    {
        this->parent = parent;
        this->index = index;
    }

    const char *getName()
    {
        NetworkInterface *ni = NetworkInterface ::getInterface(index);
        if (ni) {
            return ni->identify();
        }
        return "Unknown Network";
    }

    void getDisplayString(char *buffer, int width, UserInterface *ui)
    {
        NetworkInterface *ni = NetworkInterface ::getInterface(index);
        if (!ni) {
            sprintf(buffer, "Net%d%#s\eJRemoved", index, width - 17, "");
            return;
        }
        ni->getDisplayString(index, buffer, width);
    }

    IndexedList<Browsable *> *getSubItems(int &error)
    {
        NetworkInterface *ni = NetworkInterface ::getInterface(index);
        if (!ni) {
            error = -1;
            return &children;
        }
        ni->getSubItems(this, children, error);
        return &children;
    }

    void fetch_context_items(IndexedList<Action *> &items)
    {
        NetworkInterface *ni = NetworkInterface ::getInterface(index);
        if (ni) {
            ni->fetch_context_items(items);
        }
    }
};

class BrowsableDirEntry : public Browsable
{
	Browsable *parent;
	FileInfo *info;
	FileType *type;
	char *fatname;
	// The name a P00, S00, U00 or R00 file carries in its header; NULL for other files. Read
	// once, because the host name of such a file does not identify it (SI-144).
	char *cbm_name;
	bool cbm_probed;
	// Readable PETSCII text from the filename or authoritative name; NULL uses stored text.
	char *cbm_text;
	bool cbm_text_probed;
	Path *path;
	Path *parent_path;

	// The CBM name inside an x00 wrapper, or NULL. The file is opened once per entry;
	// the drive's own listing reads the same header for the same reason (SI-144).
	const char *wrappedName(void) {
		if (cbm_probed) {
			return cbm_name;
		}
		cbm_probed = true;
		char letter = 0;
		if (!info || (info->attrib & (AM_DIR | AM_VOL)) ||
		    !x00_extension(info->extension, &letter)) {
			return NULL;
		}
		mstring full(parent_path->get_path());
		if (full[-1] != '/') {
			full += "/";
		}
		full += info->lfname;
		char name[17];
		if (!x00_read_header(FileManager::getFileManager(), full.c_str(), name, NULL) ||
		    !x00_shown_name(name)) {
			return NULL; // nothing to show, so the row keeps the host name
		}
		cbm_name = new char[strlen(name) + 1];
		strcpy(cbm_name, name);
		return cbm_name;
	}

	const char *cbmText(void) {
		if (cbm_text_probed) {
			return cbm_text;
		}
		cbm_text_probed = true;
		if (!info || (info->attrib & AM_VOL) || (info->name_format & NAME_FORMAT_DIRECT)) {
			return NULL;
		}
		char pet[17];
		const char *wrapped = wrappedName();
		if (wrapped) {
			strcpy(pet, wrapped);
		} else if (!info->get_cbm_name(pet, false)) {
			return NULL;
		}
		char text[4 * sizeof(pet) + 1];
		petscii_to_text(pet, text, sizeof(text), false);
		cbm_text = new char[strlen(text) + 1];
		strcpy(cbm_text, text);
		return cbm_text;
	}

	void setPath(void) {
		if (!path) {
			path = FileManager :: getFileManager() -> get_new_path(info->lfname);
			path->cd(parent_path->get_path());
			path->cd(info->lfname);
		}
	}
public:
	BrowsableDirEntry(Path *pp, Browsable *parent, FileInfo *info, bool sel) {
		this->info = info;
		this->type = NULL;
		this->selectable = sel;
		this->path = 0;
		this->parent = parent;
		this->parent_path = pp;
		this->fatname = NULL;
		this->cbm_name = NULL;
		this->cbm_probed = false;
		this->cbm_text = NULL;
		this->cbm_text_probed = false;
	}

	virtual ~BrowsableDirEntry() {
		if (type)
			delete type;
		if (info)
			delete info;
		if (fatname)
		    delete fatname;
		if (cbm_name)
		    delete[] cbm_name;
		if (cbm_text)
		    delete[] cbm_text;
		if (path)
			FileManager :: getFileManager() -> release_path(path);
	}

	FileInfo *getInfo(void) {
		return this->info;
	}

    bool hasCbmName(void) { return cbmText() != NULL; }

    // Called at the end of fetch_context_items when set, to add entries that are not part of the firmware
    typedef void (*context_items_func_t)(BrowsableDirEntry *entry, IndexedList<Action *> &items);
    static context_items_func_t &extra_context_items(void) {
        static context_items_func_t func = NULL;
        return func;
    }

    FileInfo *getFileInfo()
    {
        return info;
    }

	Path *getPath(void) {
		return parent_path;
	}

	Browsable *getParent(void) {
		return parent;
	}

	virtual IndexedList<Browsable *> *getSubItems(int &error) {
		if (children.get_elements() != 0) {
			error = 0;
			return &children; // cached version OK
		}

		if ((!type) && (!(this->info->attrib & AM_DIR)))
			type = FileType :: getFileTypeFactory()->create(this);
		if (type) {
		    if (type->getCustomBrowsables(this, children) >= 0) {
		        error = 0;
		        return &children; // filetype returned custom browsables
		    }
		}

		setPath();
		IndexedList<FileInfo *> *infos = new IndexedList<FileInfo *>(8, NULL);
		if (FileManager :: getFileManager()->get_directory(path, *infos, NULL) != FR_OK) {
			delete infos;
			error = -1;
		} else {
		    error = 0;
			for(int i=0;i<infos->get_elements();i++) {
				FileInfo *inf = (*infos)[i];
				bool selectable = true;
				if (inf->attrib & AM_VOL) {
					selectable = false;
				}
				if (inf->attrib & AM_DIR) {
					selectable = true;
				}
				children.append(new BrowsableDirEntry(path, this, inf, selectable)); // pass ownership of the FileInfo to the browsable object
			}
			delete infos; // deletes the indexed list, but not the FileInfos
		}
		return &children;
	}

    virtual const char *getName() {
        if (!info) {
            return "No info!";
        }
        if (!(info->name_format & NAME_FORMAT_CBM)) {
            return info->lfname;
        }
        if (!fatname) {
            fatname = new char[info->lfsize + 4];
            info->generate_fat_name(fatname, info->lfsize + 4);
        }
        return fatname;
    }

    virtual const char *getDisplayName(UserInterface *ui) {
        const char *shown = (ui && ui->cbm_names) ? cbmText() : wrappedName();
        return shown ? shown : getName();
    }

    int squeezeToDisplayString(const char *string_to_squeeze, char *squeezed_string, int max_width, int squeeze_quarter = 0)
    {
        int len = strlen(string_to_squeeze);

        if (squeeze_quarter < 0 || squeeze_quarter > 3) {
            squeeze_quarter = 0;
        }

        if (len <= max_width || max_width <= 10 || squeeze_quarter == 0) {
            // We can fit into available space or its too short anyways or no squeeze
            strncpy(squeezed_string, string_to_squeeze, max_width);
        } else {
            // Need to squeeze the string
            int remainder = (max_width * squeeze_quarter) % 4;
            int cut_off_point = (max_width * squeeze_quarter) / 4;      // Where's our cut-off point
            int tail_length = max_width - cut_off_point;                // How much needs to be copied after cut-off
            strncpy(squeezed_string, string_to_squeeze, cut_off_point); // Copy the beginning
            strncpy(squeezed_string + cut_off_point, string_to_squeeze + len - tail_length,
                    tail_length); // Copy the end

            squeezed_string[cut_off_point] = '~';
        }
        // strcat(squeezed_string, "\er");
        // return 2;
        return 0;
    }

    virtual void getDisplayString(char *buffer, int width, UserInterface *ui) {
        static char sizebuf[8];
        int extra;
        if (info->name_format & NAME_FORMAT_DIRECT) {
            FileManager::getFileManager()->get_display_string(parent_path, info->lfname, buffer, width);
        } else {
            int display_space = width - 11;
            int squeeze_option = ui->filename_overflow_squeeze;
            char tmp_buffer[display_space + 5];
            memset(tmp_buffer, '\0', display_space * sizeof(char));

            char sel = getSelection() ? '\x13' : ' ';
            const char *cbm = ui->cbm_names ? cbmText() : NULL;
            const char *source = "";
            if (ui->cbm_names && !(info->attrib & AM_VOL)) {
                source = !cbm ? "S " : ((wrappedName() || (info->name_format & NAME_FORMAT_CBM)) ? "N " : "D ");
                display_space -= 2;
            }
            if (info->is_directory()) {
                extra = squeezeToDisplayString(cbm ? cbm : info->lfname, tmp_buffer, display_space, squeeze_option);
                sprintf(buffer, "%#s\eJ %sDIR%c", display_space + extra, tmp_buffer, source, sel);
            } else if (info->attrib & AM_VOL) {
                extra = squeezeToDisplayString(info->lfname, tmp_buffer, display_space, squeeze_option);
                sprintf(buffer, "\eR%#s\er VOLUME", display_space + extra, tmp_buffer);
            } else {
                size_to_string_bytes(info->size, sizebuf);
                // A wrapper shows the name it carries, as its host name does not identify it; the
                // extension still says P00 (SI-144).
                const char *shown = cbm ? cbm : wrappedName();
                extra = squeezeToDisplayString(shown ? shown : info->lfname, tmp_buffer,
                                               display_space, squeeze_option);
                sprintf(buffer, "%#s\e7 %s%3s%c%s", display_space + extra, tmp_buffer, source,
                        info->extension, sel, sizebuf);
            }
        }
    }

	virtual void fetch_context_items(IndexedList<Action *>&items) {
		if ((!type) && (!(this->info->attrib & AM_DIR)))
			type = FileType :: getFileTypeFactory()->create(this);
		if (type) {
			type->fetch_context_items(items);
		}

		UserFileInteraction :: getUserFileInteractionObject() -> fetch_context_items(this, items);
		if (extra_context_items()) {
			extra_context_items()(this, items);
		}
	}
};

class WithBrowsableRootEntry
{
public:
	static IndexedList<WithBrowsableRootEntry*>* getObjects() {
    	static IndexedList<WithBrowsableRootEntry*> objects(8, NULL);
    	return &objects;
    }

	WithBrowsableRootEntry() {
		getObjects() -> append(this);
	}
	virtual ~WithBrowsableRootEntry() {
		getObjects() -> remove(this);
	}

	virtual Browsable *create_browsable(Browsable *parent) { return NULL; }
};

class BrowsableRoot : public Browsable
{
	Path *root;
	FileManager *fm;
public:
	BrowsableRoot()  {
		fm = FileManager :: getFileManager();
		root = fm -> get_new_path("Browsable Root");
		UserFileInteraction :: getUserFileInteractionObject(); // just to make sure the UserFileInteraction class has been initialized
	}
	virtual ~BrowsableRoot() {
		fm -> release_path(root);
	}

public:
	virtual IndexedList<Browsable *> *getSubItems(int &error) {
		if (children.get_elements() == 0) {
			IndexedList<FileInfo *> *infos = new IndexedList<FileInfo *>(8, NULL);
			fm -> get_directory(root, *infos, NULL);
			// printf("Root get sub items: get_directory of %s returned %d elements.\n", root->get_path(), infos->get_elements());
			for(int i=0;i<infos->get_elements();i++) {
				FileInfo *inf = (*infos)[i];
				children.append(new BrowsableDirEntry(root, this, inf, true)); // pass ownership of the FileInfo to the browsable object
			}
			delete infos; // deletes the indexed list, but not the FileInfos

            // non-file root entries
            IndexedList<WithBrowsableRootEntry*> *objects_with_root_entry = WithBrowsableRootEntry::getObjects();
            for(int i=0; i < objects_with_root_entry->get_elements(); i++) {
                Browsable *b = (*objects_with_root_entry)[i]->create_browsable(this);
                if (b) {
                    children.append(b);
                }
            }
            // Also list network interfaces. Todo: Make these part of the objects_with_root_entry
            for(int i=0; i < NetworkInterface :: getNumberOfInterfaces(); i++) {
                children.append(new BrowsableNetwork(this, i));
            }
		}
		error = 0;
		return &children;
	}

	virtual const char *getName() { return "*Root*"; }
};

#endif /* USERINTERFACE_BROWSABLE_ROOT_H_ */
