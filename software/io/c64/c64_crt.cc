#include "c64_crt.h"
#include "dump_hex.h"
#include "subsys.h"

extern uint8_t _eapi_65_start[768];

#define CRTHDR_HDRSIZE 0x10
#define CRTHDR_TYPE    0x16
#define CRTHDR_EXROM   0x18
#define CRTHDR_GAME    0x19
#define CRTHDR_SUBTYPE 0x1A

#define CRTCHP_PKTLEN  0x04
#define CRTCHP_TYPE    0x08
#define CRTCHP_BANK    0x0A
#define CRTCHP_LOAD    0x0C
#define CRTCHP_SIZE    0x0E

const struct C64_CRT::t_cart C64_CRT::c_recognized_c64_carts[] = {
    {  0, 0xFF, CART_NORMAL,    "Normal cartridge" },
    {  1, 0xFF, CART_ACTION,    "Action Replay" }, // max 4 banks of 8K
    {  2, 0xFF, CART_KCS,       "KCS Power Cartridge" },
    {  3, 0xFF, CART_FINAL3,    "Final Cartridge III" }, // max 16 banks (FC3+)
    {  4, 0xFF, CART_SBASIC,    "Simons Basic" },
    {  5, 0xFF, CART_OCEAN_8K,  "Ocean type 1" }, // max 64 banks of 8K, with the exception of the 16K carts, which are limited to 16 banks of 16K
    {  6, 0xFF, CART_NOT_IMPL,  "Expert Cartridge" },
    {  7, 0xFF, CART_NOT_IMPL,  "Fun Play" },
    {  8, 0xFF, CART_SUPERGAMES,"Super Games" },
    {  9, 0xFF, CART_NORDIC,    "Atomic Power" }, // max 8 banks of 8K
    { 10, 0xFF, CART_EPYX,      "Epyx Fastload" },
    { 11, 0xFF, CART_WESTERMANN,"Westermann" },
    { 12, 0xFF, CART_NOT_IMPL,  "Rex" },
    { 13, 0xFF, CART_FINAL12,   "Final Cartridge I" },
    { 14, 0xFF, CART_NOT_IMPL,  "Magic Formel" },
    { 15, 0xFF, CART_SYSTEM3,   "C64 Game System" },
    { 16, 0xFF, CART_NOT_IMPL,  "Warpspeed" },
    { 17, 0xFF, CART_NOT_IMPL,  "Dinamic" },
    { 18, 0xFF, CART_ZAXXON,    "Zaxxon" },
    { 19, 0xFF, CART_DOMARK,    "Magic Desk, Domark, HES Australia" }, // max 16 banks of 16K
    { 20, 0xFF, CART_SUPERSNAP, "Super Snapshot 5" },
    { 21, 0xFF, CART_COMAL80,   "COMAL 80" },
    { 32, 0xFF, CART_EASYFLASH, "EasyFlash" }, // max 64 banks
    { 33, 0xFF, CART_NOT_IMPL,  "EasyFlash X-Bank" },
    { 34, 0xFF, CART_NOT_IMPL,  "Capture" },
    { 35, 0xFF, CART_NOT_IMPL,  "Action Replay 3" },
    { 36, 0xFF, CART_RETRO,     "Retro Replay" }, // max 8 banks of 8K
    { 37, 0xFF, CART_NOT_IMPL,  "MMC64" },
    { 38, 0xFF, CART_NOT_IMPL,  "MMC Replay" },
    { 39, 0xFF, CART_IDE64,     "IDE64" }, // max 32 banks of 16K
    { 40, 0xFF, CART_NOT_IMPL,  "Super Snapshot V4" },
    { 41, 0xFF, CART_NOT_IMPL,  "IEEE 488" },
    { 42, 0xFF, CART_NOT_IMPL,  "Game Killer" },
    { 43, 0xFF, CART_NOT_IMPL,  "Prophet 64" },
    { 44, 0xFF, CART_EXOS,      "EXOS" }, // Currently max 1 bank
    { 45, 0xFF, CART_NOT_IMPL,  "Freeze Frame" },
    { 46, 0xFF, CART_NOT_IMPL,  "Freeze Machine" },
    { 47, 0xFF, CART_NOT_IMPL,  "Snapshot64" },
    { 48, 0xFF, CART_NOT_IMPL,  "Super Explode V5" },
    { 49, 0xFF, CART_NOT_IMPL,  "Magic Voice" },
    { 50, 0xFF, CART_NOT_IMPL,  "Action Replay 2" },
    { 51, 0xFF, CART_NOT_IMPL,  "MACH 5" },
    { 52, 0xFF, CART_NOT_IMPL,  "Diashow Maker" },
    { 53, 0xFF, CART_PAGEFOX,   "Pagefox" },
    { 54, 0xFF, CART_BBASIC,    "Kingsoft Business Basic" },
    { 55, 0xFF, CART_NOT_IMPL,  "Silver Rock 128" },
    { 56, 0xFF, CART_NOT_IMPL,  "Formel 64" },
    { 57, 0xFF, CART_NOT_IMPL,  "RGCD" },
    { 58, 0xFF, CART_NOT_IMPL,  "RR-Net MK3" },
    { 59, 0xFF, CART_NOT_IMPL,  "Easy Calc" },
    { 60, 0xFF, CART_GMOD2,     "GMod2" },
    { 61, 0xFF, CART_NOT_IMPL,  "MAX Basic" },
    { 62, 0xFF, CART_NOT_IMPL,  "GMod3" },
    { 63, 0xFF, CART_NOT_IMPL,  "ZIPP-CODE 48" },
    { 64, 0xFF, CART_BLACKBOX8, "Blackbox V8" },
    { 65, 0xFF, CART_BLACKBOX3, "Blackbox V3" },
    { 66, 0xFF, CART_BLACKBOX4, "Blackbox V4" },
    { 67, 0xFF, CART_NOT_IMPL,  "REX RAM-Floppy" },
    { 68, 0xFF, CART_NOT_IMPL,  "BIS-Plus" },
    { 69, 0xFF, CART_NOT_IMPL,  "SD-BOX" },
    { 70, 0xFF, CART_NOT_IMPL,  "MultiMAX" },
    { 71, 0xFF, CART_BLACKBOX9, "Blackbox V9" },
    { 72, 0xFF, CART_NOT_IMPL,  "Lt. Kernal Host Adaptor" },
    { 73, 0xFF, CART_NOT_IMPL,  "RAMLink" },
    { 74, 0xFF, CART_NOT_IMPL,  "Drean" },
    { 75, 0xFF, CART_NOT_IMPL,  "IEEE Flash! 64" },
    { 76, 0xFF, CART_NOT_IMPL,  "Turtle Graphics II" },
    { 77, 0xFF, CART_NOT_IMPL,  "Freeze Frame MK2" },
    { 78, 0xFF, CART_NOT_IMPL,  "Partner 64" },
    { 79, 0xFF, CART_NOT_IMPL,  "Hyper-BASIC" },
    { 80, 0xFF, CART_NOT_IMPL,  "Universal Cartridge 1" },
    { 81, 0xFF, CART_NOT_IMPL,  "Universal Cartridge 1.5" },
    { 82, 0xFF, CART_NOT_IMPL,  "Universal Cartridge 2" },
    { 83, 0xFF, CART_NOT_IMPL,  "BMP Data Turbo" },
    { 84, 0xFF, CART_NOT_IMPL,  "Profi-DOS" },
    { 85, 0xFF, CART_NOT_IMPL,  "Magic Desk 16" },
    { 86, 0xFF, CART_MEGABYTER, "Protovision Megabyter" },
    // VICE assigns 87 to Magic Desk Plus (CARTRIDGE_MAGIC_DESK_PLUS, and its
    // CARTRIDGE_LAST), and every released Magic Desk Plus image carries it.
    // TwoMegabyter has no assigned id at all, so it moves off the one it was
    // borrowing and takes the next free number in anticipation of getting it.
    { 87, 0xFF, CART_MDPLUS,    "Magic Desk Plus" },
    { 88, 0xFF, CART_TWOMEGABYTER, "Protovision TwoMegabyter" },

    { 0xFFFF, 0xFF, CART_NOT_IMPL, "" } };

const struct C64_CRT::t_cart C64_CRT::c_recognized_c128_carts[] = {
    { 0, 0xFF, CART_C128_STD,    "C128 Cartridge" },
    { 1, 0xFF, CART_C128_STD_IO, "C128 Cartridge with I/O Mirror" },
    { 0xFFFF, 0xFF, CART_NOT_IMPL, "" } };

__inline static uint16_t get_word(uint8_t *p)
{
    return (uint16_t(p[0]) << 8) + p[1];
}

__inline static uint32_t get_dword(uint8_t *p)
{
    return uint32_t(get_word(p) << 16) + get_word(p + 2);
}

C64_CRT *C64_CRT :: get_instance()
{
    static C64_CRT *crt = NULL;
    if (!crt) {
        crt = new C64_CRT();
    }
    return crt;
}

C64_CRT::C64_CRT() : chip_chunks(64, NULL)
{
    eeprom_buffer = NULL;
    original_eapi = NULL;
    initialize(NULL, 0);
}

void C64_CRT::initialize(uint8_t *mem, uint32_t max_size)
{
    cleanup();

    cart_memory = mem;
    max_cart = max_size;
    local_type = CART_NOT_IMPL;
    machine = 0;
    total_read = 0;
    max_bank = 0xFF;
    highest_bank = 0;
    a000_seen = false;
    bank_multiplier = 16 * 1024;
}

void C64_CRT::cleanup()
{
    for (int i=0; i<chip_chunks.get_elements(); i++) {
        t_crt_chip_chunk *cc = chip_chunks[i];
        if (cc) {
            delete cc;
        }
    }
    chip_chunks.clear_list();

    if (eeprom_buffer) {
        delete[] eeprom_buffer;
        eeprom_buffer = NULL;
    }
    eeprom_size = 0;

    if (original_eapi) {
        delete[] original_eapi;
        original_eapi = NULL;
    }
}

void C64_CRT::clear_definition(cart_def *def)
{
    def->custom_addr = 0;
    def->length = 0;
    def->require = 0;
    def->prohibit = 0;
    def->disabled = 0;
    def->filename = "";
    def->type = CART_TYPE_NONE;
    def->name = "None";
}

SubsysResultCode_e C64_CRT::check_header(File *f, cart_def *def)
{
    uint32_t bytes_read = 0;
    FRESULT res = f->read(crt_header, 0x40, &bytes_read);
    if (bytes_read != 0x40) {
        return SSRET_FILE_READ_FAILED; // unable to read file header
    }
    machine = 0;
    const struct t_cart *cart_list;
    if (strncmp((char*)crt_header, "C64 CARTRIDGE   ", 16) == 0) {
        machine = 64;
        cart_list = c_recognized_c64_carts;
    } else if (strncmp((char*)crt_header, "C128 CARTRIDGE  ", 16) == 0) {
        machine = 128;
        cart_list = c_recognized_c128_carts;
    } else {
        return SSRET_ERROR_IN_FILE_FORMAT; // unrecognized file header
    }

    uint16_t hw_type = get_word(crt_header + CRTHDR_TYPE);
    printf("CRT Hardware type: %d ", hw_type);
    local_type = CART_NOT_IMPL;

    while (cart_list->crt_type != 0xFFFF) {
        if (uint8_t(cart_list->crt_type) == hw_type) {
            def->name = cart_list->cart_name;
            local_type = cart_list->local_type;
            max_bank = cart_list->max_bank;
            if (local_type == CART_NOT_IMPL) {
                printf("%s - Not implemented\n", cart_list->cart_name);
                return SSRET_NOT_IMPLEMENTED;
            }
            if (local_type == CART_MDPLUS) {
                // The revision byte is what says which parts this cart has, so
                // one the format does not define leaves nothing to fit.
                if (crt_header[CRTHDR_SUBTYPE] > MDPLUS_REV_MAX) {
                    printf("Magic Desk Plus revision %d; it must be 0 to %d.\n",
                           crt_header[CRTHDR_SUBTYPE], MDPLUS_REV_MAX);
                    return SSRET_ERROR_IN_FILE_FORMAT;
                }
            }
            if ((local_type == CART_MDPLUS) && !C64::has_magic_desk_plus()) {
                printf("Magic Desk Plus mapper not in this FPGA image.\n");
                return SSRET_NOT_IMPLEMENTED;
            }
            if (local_type == CART_GMOD2) {
                if (!(getFpgaCapabilities() & CAPAB_EEPROM)) {
                    printf("GMOD2 EEPROM Not implemented.\n", cart_list->cart_name);
                    return SSRET_NOT_IMPLEMENTED;
                }
            }
            if (local_type == CART_IDE64) {
                if (!C64::has_ide64()) {
                    printf("IDE64 not in this FPGA image.\n");
                    return SSRET_NOT_IMPLEMENTED;
                }
            }
            return SSRET_OK;
        }
        cart_list++;
    }
    return SSRET_NOT_IMPLEMENTED;
}

SubsysResultCode_e C64_CRT::read_chip_packet(File *f, t_crt_chip_chunk *chunk)
{
    uint8_t *chip_header = chunk->header;
    chunk->ram_location = NULL;
    chunk->mandatory = true;
    chunk->last = false;

    uint32_t bytes_read;
    FRESULT res = f->read(chip_header, 0x10, &bytes_read);
    // dump_hex_relative(chip_header, 0x10);
    if ((res != FR_OK) || (bytes_read != 0x10)) {
        chunk->last = true;
        return SSRET_OK; // stop, no error
    }
    if (strncmp((char*)chip_header, "CHIP", 4)) {
        if (chip_chunks.get_elements()) { // data after the last packet, e.g. transfer padding
            chunk->last = true;
            return SSRET_OK; // stop, no error
        }
        return SSRET_ERROR_IN_FILE_FORMAT; // stop, error
    }

    uint32_t total_length = get_dword(chip_header + CRTCHP_PKTLEN);
    uint16_t bank = get_word(chip_header + CRTCHP_BANK);
    uint16_t load = get_word(chip_header + CRTCHP_LOAD);
    uint16_t size = get_word(chip_header + CRTCHP_SIZE);
    uint16_t type = get_word(chip_header + CRTCHP_TYPE);

    // Detect E2PROM
    if (load == 0xDE00) {
        printf("Reading EEPROM data, size $%4x.\n", size);
        if (size > 0x800) {
            printf("EEPROM too large!\n");
            return SSRET_EEPROM_TOO_LARGE;
        }
        if (eeprom_buffer) { //
            printf("EEPROM already read!\n");
            return SSRET_EEPROM_ALREADY_DEFINED;
        }
        eeprom_buffer = new uint8_t[size];
        eeprom_size = size;

        chunk->ram_location = eeprom_buffer;
        res = f->read(eeprom_buffer, size, &bytes_read);

        if (getFpgaCapabilities() & CAPAB_EEPROM) {
            C64 :: set_eeprom_data(eeprom_buffer);
        }

        if (res != FR_OK) {
            return SSRET_FILE_READ_FAILED;
        } else {
            return SSRET_OK; // OK
        }
    }

    if (load == 0xA000) {
        a000_seen = true; // an Ocean CRT with $A000 chips needs 16K mode
    }

    // A Magic Desk Plus keeps its SRAM and EEPROM in files beside the image
    // (load_mdp_store), so a chunk at its DF00 window is not one of its ROM
    // banks and would land on one. VICE refuses such an image as well.
    if ((local_type == CART_MDPLUS) && (load == 0xDF00)) {
        printf("Magic Desk Plus store in the CRT; it belongs in %s and %s files beside it.\n",
               MDPLUS_SRAM_EXT, MDPLUS_EEPROM_EXT);
        return SSRET_ERROR_IN_FILE_FORMAT;
    }

    // Detect C128 mode carts. This asks the ROM chunks only, which is why it
    // comes after the store above.
    if ((load == 0xC000) || (size == 0x8000)) {
        bank_multiplier = 32 * 1024;
    }

    // if ((load == 0xA000) && !a000_seen) {
    //     a000_seen = true;
    //     if (bank > 0) { // strange; first time A000 is seen, it is not bank 0.
    //         max_bank = bank - 1;
    //     }
    // }
    // bank &= max_bank;

    uint32_t offset = uint32_t(bank) * bank_multiplier;
    offset += (load & 0x2000); // switch between 8000 and A000
    if (offset >= max_cart) { // exceeds max size
        return SSRET_ROM_IMAGE_TOO_LARGE;
    }

    // Valid for ROM only
    uint8_t *mem_addr = cart_memory;
    mem_addr += offset; // by default 16K; unless it is a C128 cart.
    printf("Reading chip data bank %d ($%4x) with size $%4x to 0x%8x.\n", bank, load, size, mem_addr);

    if (size && ((type == 0) || (type == 2))) {
        chunk->ram_location = mem_addr;
        res = f->read(mem_addr, size, &bytes_read);
        total_read += bytes_read;
        if (bytes_read != size) {
            printf("Just read %4x bytes\n", bytes_read);
            return SSRET_FILE_READ_FAILED;
        }
        if (bank > highest_bank) {
            highest_bank = bank;
        }
        if (bytes_read < 8192) {
            // round up to the nearest multiple of 2, minimum 256 bytes
            for (int i=256; i<size; i*=2) {
                if (bytes_read < i) {
                    bytes_read = i;
                    break;
                }
            }
            // mirror data up to 8K block
            while (bytes_read < 8192) {
                printf("Mirroring %4x bytes from %p to %p.\n", bytes_read, mem_addr, mem_addr + bytes_read);
                memcpy(mem_addr + bytes_read, mem_addr, bytes_read);
                bytes_read <<= 1;
            }
        }
    } else {
        printf("Skipping Chip packet Type %d with size %4x.\n", type, size);
    }
    return SSRET_OK;
}

void C64_CRT::clear_cart_mem(void)
{
    memset(cart_memory, 0xff, max_cart); // clear the whole cartridge region
}

void C64_CRT::auto_mirror(void)
{
    if (bank_multiplier == 32 * 1024) {
        return; // C128 mode
    }    
    // bank size is 16k. highest_bank is the highest bank number seen in the file.
    // First round up to the nearest power of 2, then mirror it.

    int size = 1;
    while (size <= highest_bank) {
        size <<= 1;
    }
    // mirror up to the end of the cart memory, which is what the FPGA can address
    int max_banks = max_cart / bank_multiplier;
    while(size < max_banks) {
        // mirror the data
        printf("Mirroring %6x bytes from %p to %p.\n", size * bank_multiplier, cart_memory, cart_memory + size * bank_multiplier);
        memcpy(cart_memory + size * bank_multiplier, cart_memory, size * bank_multiplier);
        size <<= 1;
    }
}

void C64_CRT::regenerate_easyflash_chunks()
{
    if (local_type == CART_EASYFLASH) {
        for (int i=0; i<chip_chunks.get_elements(); i++) {
            t_crt_chip_chunk *cc = chip_chunks[i];
            if (cc) {
                delete cc;
            }
        }
        chip_chunks.clear_list();
        
        static const uint8_t chip_header[16] = { 0x43, 0x48, 0x49, 0x50, 0x00, 0x00, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x20, 0x00};

        for (int i=0; i<64; i++)
        {
            t_crt_chip_chunk *ch = new t_crt_chip_chunk;
            ch->mandatory = false;
            memcpy(ch->header, chip_header, 16);
            ch->header[11] = (uint8_t) i;
            ch->header[12] = 0x80;
            ch->ram_location = cart_memory + uint32_t(i) * 16384;
            chip_chunks.append(ch);

            ch = new t_crt_chip_chunk;
            ch->mandatory = false;
            memcpy(ch->header, chip_header, 16);
            ch->header[11] = (uint8_t) i;
            ch->header[12] = 0xA0;
            ch->ram_location = cart_memory + uint32_t(i) * 16384 + 8192;
            chip_chunks.append(ch);
        }
    }
}
void C64_CRT::patch_easyflash_eapi()
{
    if (local_type == CART_EASYFLASH) {
        uint8_t* eapi = cart_memory + 0x3800;
        if (eapi[0] == 0x65 && eapi[1] == 0x61 && eapi[2] == 0x70 && eapi[3] == 0x69) {
            original_eapi = new uint8_t[768];
            memcpy(original_eapi, eapi, 768);
            memcpy(eapi, _eapi_65_start, 768);
            printf("EAPI successfully patched!\n");
        }
    }
}

SubsysResultCode_e C64_CRT::read_crt(File *file, cart_def *def)
{
    clear_cart_mem();

    SubsysResultCode_e retval = check_header(file, def); // pointer is now at 0x20
    if (retval != SSRET_OK) { // something went wrong
        return retval;
    }
    uint32_t dw = get_dword(crt_header + CRTHDR_HDRSIZE);
    if (dw < 0x40) {
        dw = 0x40;
    }

    printf("Header OK. Now reading chip packets starting from %6x.\n", dw);
    FRESULT fres = file->seek(dw);
    if (fres != FR_OK) {
        return SSRET_FILE_SEEK_FAILED;
    }

    do {
        t_crt_chip_chunk *chunk = new t_crt_chip_chunk;
        retval = read_chip_packet(file, chunk);

        if (retval == SSRET_OK) {
            if (chunk->last) {
                delete chunk;
                break;
            }
            chip_chunks.append(chunk);
        } else {
            delete chunk;
            break;
        }

    } while (1);

    if (retval != SSRET_OK) {
        return retval;
    }

    if ((local_type == CART_IDE64) && is_ide64_v3()) {
        printf("IDE64 V3 ROM - Not implemented\n");
        return SSRET_NOT_IMPLEMENTED;
    }

    patch_easyflash_eapi();
    auto_mirror();
    regenerate_easyflash_chunks();
    configure_cart(def);

    return SSRET_OK;
}

void C64_CRT::configure_cart(cart_def *def)
{
    printf("Total ROM size read: %6x bytes.\n", total_read);

    // The store starts erased, because its memory would otherwise hold whatever
    // the Magic Desk Plus before it left there. Whatever files beside the image
    // bring is read over it after this (load_mdp_store).
    if (local_type == CART_MDPLUS) {
        uint8_t *store = C64::get_cartridge_store_addr();
        memset(store, 0xFF, MDPLUS_EEPROM_32K);
        memset(store + MDPLUS_SRAM_OFFSET, 0xFF, MDPLUS_SRAM_SIZE);
    }

    uint16_t cart_type = CART_TYPE_NONE;
    uint16_t require = 0;
    uint16_t prohibit = 0;

    switch (local_type) {
        case CART_NORMAL:
            if ((crt_header[CRTHDR_EXROM] == 1) && (crt_header[CRTHDR_GAME] == 0)) {
                cart_type = CART_TYPE_UMAX;
            } else if ((crt_header[CRTHDR_EXROM] == 0) && (crt_header[CRTHDR_GAME] == 0)) {
                cart_type = CART_TYPE_16K;
            } else if ((crt_header[CRTHDR_EXROM] == 0) && (crt_header[CRTHDR_GAME] == 1)) {
                cart_type = CART_TYPE_8K;
            }
            break;
        case CART_ACTION:
            cart_type = CART_TYPE_ACTION;
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_RETRO:
            cart_type = CART_TYPE_RETRO;
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_DOMARK:
            cart_type = CART_TYPE_DOMARK;
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_MDPLUS:
            // 128 banks of 8K instead of 64, a page register at DE01, a control
            // register at DE03 and a 256 byte window at DF00 onto the store,
            // which has its own memory above the cartridge RAM.
            //
            // The header's revision byte says which parts are fitted, and with
            // them the page mask: a 32K EEPROM has 128 pages and masks the page
            // register to 0x7F, an 8K one has 32 and masks it to 0x1F. Reading
            // it from the EEPROM chunk instead would get a released image wrong,
            // because a released image carries no store and still has both parts
            // -- Murder on the Mississippi Remastered is revision 0, 32 ROM
            // banks and nothing else, with its store in files beside the image.
            //
            // A revision that fits no EEPROM leaves the mask with nothing to
            // choose, so it takes the 0x1F one and never uses it.
            cart_type = CART_TYPE_MDPLUS;
            if ((crt_header[CRTHDR_SUBTYPE] == MDPLUS_REV_SRAM_EEPROM_32K) ||
                (crt_header[CRTHDR_SUBTYPE] == MDPLUS_REV_EEPROM_32K)) {
                cart_type |= VARIANT_1;
            }
            // The window is the whole of DF00..DFFF and the registers sit at
            // DE00..DE03, so nothing else may have either page: that rules out
            // the UCI at DF1C, the sampler, an ACIA at either address, and the
            // REU, whose registers are at DF00.
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_OCEAN_8K:
            prohibit = CART_PROHIBIT_DEXX;
            if (a000_seen) { // special case!
                cart_type = CART_TYPE_OCEAN_16K | VARIANT_3; // 16 banks of 16K
            } else {
                cart_type = CART_TYPE_OCEAN_8K;
            }
            break;
        case CART_EASYFLASH:
            cart_type = CART_TYPE_EASY_FLASH; // EasyFlash
            if (crt_header[CRTHDR_SUBTYPE] == 1) {
                prohibit = CART_PROHIBIT_ALL_BUT_REU;
                require = CART_UCI_DE1C;
            } else {
                prohibit = CART_PROHIBIT_IO;
                require = CART_UCI_DE1C;
            }
            break;
        case CART_SUPERSNAP:
            cart_type = CART_TYPE_SS5; // Snappy
            prohibit = CART_PROHIBIT_DEXX;
            if (total_read > 65536) {
                cart_type |= VARIANT_1;
            }
            break;
        case CART_ZAXXON:
            cart_type = CART_TYPE_ZAXXON;
            // in this special case, the first chip chunk should be copied to both banks
            // the read chip chunk routine should already have doubled the 4K to 8K.
            printf("Mirroring 2000 bytes from %p to %p.\n", cart_memory, cart_memory + 0x4000);
            memcpy(cart_memory + 0x4000, cart_memory, 0x2000);
            break;
        case CART_EPYX:
            cart_type = CART_TYPE_EPYX; // Epyx
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_FINAL3:
            cart_type = CART_TYPE_FC3; // Final3
            if (crt_header[CRTHDR_SUBTYPE] == 1) {
                prohibit = CART_PROHIBIT_ALL_BUT_REU;
            } else {
                prohibit = CART_PROHIBIT_IO;
            }
            if (total_read > 65536) {
                cart_type |= VARIANT_1;
            }
            break;
        case CART_SYSTEM3:
            cart_type = CART_TYPE_SYSTEM3; // System3
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_KCS:
            cart_type = CART_TYPE_KCS; // System3
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_FINAL12:
            cart_type = CART_TYPE_FINAL12;
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_COMAL80:
            if (crt_header[CRTHDR_SUBTYPE] == 1) {
                cart_type = CART_TYPE_OCEAN_16K | VARIANT_2; // Grey Comal 80: bit 6 does not switch the cartridge off
            } else if (total_read > 65536) {
                cart_type = CART_TYPE_OCEAN_16K | VARIANT_1; // Comal 80 Pakma // V5: Type = Ocean_16K, Variant = 1
            } else {
                cart_type = CART_TYPE_OCEAN_16K; // Comal 80 // V5: Type = Ocean_16K, Variant = 0
            }
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_SBASIC:
            cart_type = CART_TYPE_SBASIC; // Simons Basic
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_WESTERMANN:
            cart_type = CART_TYPE_WESTERMANN; // Westermann
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_BBASIC:
            cart_type = CART_TYPE_BBASIC; // Business Basic
            prohibit = CART_PROHIBIT_DEXX;
            // CHIPs have been loaded at 0000, 4000 and 8000; while they should be at 0000, 2000 and 6000
            // So source and destinations do not overlap; we can simply copy the data
            memcpy(cart_memory + 0x2000, cart_memory + 0x4000, 0x2000);
            memcpy(cart_memory + 0x6000, cart_memory + 0x8000, 0x2000);
            break;
        case CART_PAGEFOX:
            cart_type = CART_TYPE_PAGEFOX; // Pagefox
            // No prohibits!
            break;
        case CART_SUPERGAMES:
            cart_type = CART_TYPE_SUPERGAMES; // Super Games, 16K banks
            prohibit = CART_PROHIBIT_DFXX;
            break;
        case CART_NORDIC:
            cart_type = CART_TYPE_NORDIC;
            require = CART_WMIRROR | CART_DYNAMIC;
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_BLACKBOX3:
            cart_type = CART_TYPE_BLACKBOX_V3;
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_BLACKBOX4:
            cart_type = CART_TYPE_BLACKBOX_V4;
            prohibit = CART_PROHIBIT_IO;
            break;
        case CART_BLACKBOX8:
            cart_type = CART_TYPE_BLACKBOX_V8;
            prohibit = CART_PROHIBIT_DFXX;
            break;
        case CART_BLACKBOX9:
            cart_type = CART_TYPE_BLACKBOX_V9;
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_MEGABYTER:
            cart_type = CART_TYPE_MEGABYTER;
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_TWOMEGABYTER:
            cart_type = CART_TYPE_MEGABYTER | VARIANT_1;
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_IDE64:
            // V4.1 has 8 banks of 16K, V4.2 has 32. IDE64 owns all of IO1.
            cart_type = CART_TYPE_IDE64 | ((highest_bank > 7) ? VARIANT_2 : VARIANT_1);
            prohibit = CART_PROHIBIT_DEXX;
            break;
        case CART_GMOD2:
            prohibit = CART_PROHIBIT_DEXX;
            cart_type = CART_TYPE_GMOD2;
            find_eeprom();
            break;
        case CART_EXOS:
            require = CART_KERNAL;
            break;
        case CART_C128_STD:
            cart_type = CART_TYPE_128;
            break;

        case CART_C128_STD_IO:
            cart_type = CART_TYPE_128 | VARIANT_3; // with IO

            if (crt_header[CRTHDR_SUBTYPE] == 1) {
                prohibit = CART_PROHIBIT_ALL_BUT_REU;
                require = CART_UCI;
            } else if (crt_header[CRTHDR_SUBTYPE] == 2) {
                prohibit = CART_PROHIBIT_ALL_BUT_REU_AND_ACIA_DE; // leaves room for ACIA at DE00, REU and UCI at DF00
                require = CART_UCI;
                cart_type = CART_TYPE_128 | VARIANT_7; // with IO and ROM banking
            } else {
                prohibit = CART_PROHIBIT_IO;
            }
            break;

        default:
            break;
    }
    printf("*%b*\n", cart_type);

    def->type = cart_type;
    def->prohibit = prohibit;
    def->require = require;
}

SubsysResultCode_e C64_CRT::load_crt(const char *path, const char *filename, cart_def *def, uint8_t *mem)
{
    File *file = 0;
    FileInfo *inf;
    FileManager *fm = FileManager::getFileManager();

    clear_definition(def);
    def->filename = filename;

    FRESULT fres = fm->fopen(path, filename, FA_READ, &file);
    if (fres != FR_OK) {
        return { SSRET_CANNOT_OPEN_FILE };
    }

    C64_CRT *work = get_instance(); // Singleton.
    work->initialize(mem, C64::get_cartridge_max_rom()); // Clear previous definitions
    SubsysResultCode_e retval = work->read_crt(file, def);
    fm->fclose(file);

    if (retval != SSRET_OK) {
        work->initialize(NULL, 0); // clear remaining stuff if not successful
    } else if (work->local_type == CART_MDPLUS) {
        work->load_mdp_store(path, filename);
    }
    return { retval };
}

// The parts a Magic Desk Plus has, as its header's revision byte declares them.
bool C64_CRT::mdp_has_sram(void)
{
    uint8_t rev = crt_header[CRTHDR_SUBTYPE];
    return (rev == MDPLUS_REV_SRAM_EEPROM_32K) || (rev == MDPLUS_REV_SRAM_EEPROM_8K) ||
           (rev == MDPLUS_REV_SRAM);
}

uint32_t C64_CRT::mdp_eeprom_size(void)
{
    switch (crt_header[CRTHDR_SUBTYPE]) {
        case MDPLUS_REV_SRAM_EEPROM_32K:
        case MDPLUS_REV_EEPROM_32K:
            return MDPLUS_EEPROM_32K;
        case MDPLUS_REV_SRAM_EEPROM_8K:
        case MDPLUS_REV_EEPROM_8K:
            return MDPLUS_EEPROM_8K;
        default:
            return 0;
    }
}

// The name of a store file: the CRT's name with its extension replaced. Only a
// dot in the last component is an extension: REST passes the whole path as the
// name, and a dot in a directory above must not cut it short.
static char *mdp_store_name(const char *filename, const char *ext)
{
    int len = strlen(filename);
    const char *base = strrchr(filename, '/');
    const char *dot = strrchr(base ? base + 1 : filename, '.');
    if (dot) {
        len = dot - filename;
    }
    char *name = new char[len + strlen(ext) + 1];
    memcpy(name, filename, len);
    strcpy(name + len, ext);
    return name;
}

static void mdp_read_part(const char *path, const char *filename, const char *ext,
                          uint8_t *dest, uint32_t size)
{
    FileManager *fm = FileManager::getFileManager();
    char *name = mdp_store_name(filename, ext);
    File *f = 0;
    if (fm->fopen(path, name, FA_READ, &f) != FR_OK) {
        printf("Magic Desk Plus: no %s, starting erased.\n", name);
    } else {
        uint32_t file_size = f->get_size();
        uint32_t bytes_read = 0;
        if (file_size != size) {
            printf("Magic Desk Plus: %s is %d bytes, want %d; starting erased.\n", name, file_size, size);
        } else if ((f->read(dest, size, &bytes_read) != FR_OK) || (bytes_read != size)) {
            printf("Magic Desk Plus: reading %s failed; starting erased.\n", name);
            memset(dest, 0xFF, size);
        } else {
            printf("Magic Desk Plus: read %s.\n", name);
        }
        fm->fclose(f);
    }
    delete[] name;
}

// Read the SRAM and EEPROM a Magic Desk Plus left beside its image, over the
// erased store configure_cart prepared. A part the revision does not fit is not
// read, and a file of the wrong size is left alone rather than half applied.
void C64_CRT::load_mdp_store(const char *path, const char *filename)
{
    uint8_t *store = C64::get_cartridge_store_addr();
    if (mdp_has_sram()) {
        mdp_read_part(path, filename, MDPLUS_SRAM_EXT, store + MDPLUS_SRAM_OFFSET, MDPLUS_SRAM_SIZE);
    }
    if (mdp_eeprom_size()) {
        mdp_read_part(path, filename, MDPLUS_EEPROM_EXT, store, mdp_eeprom_size());
    }
}

// The path and name as one pathname, for the calls that take only that.
static void mdp_pathname(const char *path, const char *name, mstring &full)
{
    full = path;
    int len = strlen(path);
    if (len && (path[len - 1] != '/')) {
        full += '/';
    }
    full += name;
}

static bool mdp_file_exists(const char *path, const char *name)
{
    FileManager *fm = FileManager::getFileManager();
    File *f = 0;
    if (fm->fopen(path, name, FA_READ, &f) != FR_OK) {
        return false;
    }
    fm->fclose(f);
    return true;
}

// The store files a save would write, as a list of extensions and sizes. A part
// the revision does not fit has no file.
struct mdp_part {
    const char *ext;
    const char *temp_ext;
    uint32_t offset;
    uint32_t size;
};

static int mdp_parts(bool has_sram, uint32_t eeprom_size, mdp_part *parts)
{
    int n = 0;
    if (has_sram) {
        parts[n++] = { MDPLUS_SRAM_EXT, MDPLUS_SRAM_EXT ".tmp", MDPLUS_SRAM_OFFSET, MDPLUS_SRAM_SIZE };
    }
    if (eeprom_size) {
        parts[n++] = { MDPLUS_EEPROM_EXT, MDPLUS_EEPROM_EXT ".tmp", 0, eeprom_size };
    }
    return n;
}

static FRESULT mdp_write_file(const char *path, const char *name, const uint8_t *src, uint32_t size)
{
    FileManager *fm = FileManager::getFileManager();
    File *f = 0;
    FRESULT res = fm->fopen(path, name, FA_WRITE | FA_CREATE_ALWAYS, &f);
    if (res == FR_OK) {
        uint32_t written = 0;
        res = f->write(src, size, &written);
        if ((res == FR_OK) && (written != size)) {
            res = FR_DISK_FULL;
        }
        fm->fclose(f);
    }
    return res;
}

// Whether a save as `filename` would replace store files that are already
// there, so that the caller can ask before it does.
bool C64_CRT::store_exists(const char *path, const char *filename)
{
    C64_CRT *crt = get_instance();
    if (!crt->machine || (crt->local_type != CART_MDPLUS)) {
        return false;
    }
    mdp_part parts[2];
    int n = mdp_parts(crt->mdp_has_sram(), crt->mdp_eeprom_size(), parts);
    bool found = false;
    for (int i = 0; i < n; i++) {
        char *name = mdp_store_name(filename, parts[i].ext);
        found |= mdp_file_exists(path, name);
        delete[] name;
    }
    return found;
}

// Write the store of a loaded Magic Desk Plus beside the CRT that Save
// Cartridge wrote as `filename`, one raw image per part it has. Any other
// cartridge has nothing to write here.
//
// Every part is written to a temporary file first, and the store files are
// only replaced once all of them were written in full. A save that fails,
// for want of space or because the medium went away, leaves the previous
// save as it was rather than a truncated file the next load would discard.
SubsysResultCode_e C64_CRT::save_store(const char *path, const char *filename)
{
    C64_CRT *crt = get_instance();
    if (!crt->machine || (crt->local_type != CART_MDPLUS)) {
        return SSRET_OK;
    }
    FileManager *fm = FileManager::getFileManager();
    const uint8_t *store = C64::get_cartridge_store_addr();
    mdp_part parts[2];
    int n = mdp_parts(crt->mdp_has_sram(), crt->mdp_eeprom_size(), parts);

    FRESULT res = FR_OK;
    int written = 0;
    for (; (written < n) && (res == FR_OK); written++) {
        char *temp = mdp_store_name(filename, parts[written].temp_ext);
        res = mdp_write_file(path, temp, store + parts[written].offset, parts[written].size);
        delete[] temp;
    }
    for (int i = 0; i < n; i++) {
        char *temp = mdp_store_name(filename, parts[i].temp_ext);
        char *name = mdp_store_name(filename, parts[i].ext);
        mstring temp_path;
        mdp_pathname(path, temp, temp_path);
        if (res != FR_OK) {
            if (i < written) {
                fm->delete_file(temp_path.c_str());
            }
        } else {
            mstring name_path;
            mdp_pathname(path, name, name_path);
            fm->delete_file(name_path.c_str()); // the rename does not replace a file
            res = fm->rename(temp_path.c_str(), name_path.c_str());
            printf("Magic Desk Plus: wrote %s: %s\n", name, FileSystem::get_error_string(res));
        }
        delete[] temp;
        delete[] name;
    }
    if (res != FR_OK) {
        printf("Magic Desk Plus: saving the store failed: %s\n", FileSystem::get_error_string(res));
    }
    return (res == FR_OK) ? SSRET_OK : SSRET_DISK_ERROR;
}

// Copy the store files beside a CRT along with it, for a cartridge flashed as
// the default one under a name of its own. A store file the source does not
// have is removed at the destination, so that a cartridge flashed under a name
// used before does not start with someone else's save.
FRESULT C64_CRT::copy_store(const char *path, const char *filename, const char *dest, const char *dest_filename)
{
    FileManager *fm = FileManager::getFileManager();
    const char *exts[] = { MDPLUS_SRAM_EXT, MDPLUS_EEPROM_EXT };
    FRESULT res = FR_OK;
    for (int i = 0; (i < 2) && (res == FR_OK); i++) {
        char *name = mdp_store_name(filename, exts[i]);
        char *dest_name = mdp_store_name(dest_filename, exts[i]);
        if (mdp_file_exists(path, name)) {
            res = fm->fcopy(path, name, dest, dest_name, true);
        } else {
            mstring dest_path;
            mdp_pathname(dest, dest_name, dest_path);
            fm->delete_file(dest_path.c_str());
        }
        delete[] name;
        delete[] dest_name;
    }
    return res;
}

SubsysResultCode_e C64_CRT::save_crt(File *fo)
{
    C64_CRT *crt = get_instance();

    if (!crt->machine) {
        return SSRET_SUBSYS_NOT_PRESENT;
    }

    uint32_t written;

    FRESULT res = fo->write(crt->crt_header, 0x40, &written);
    if (res != FR_OK) {
        return SSRET_DISK_ERROR;
    }

    // Memory holds our EAPI; the file gets the one it came with. Written from the saved copy, because
    // restoring it in place would change code that a running C64 may be executing.
    uint8_t *eapi = NULL;
    if (crt->original_eapi && (crt->local_type == CART_EASYFLASH)) {
        eapi = crt->cart_memory + 0x3800;
    }

    for (int i=0; i<crt->chip_chunks.get_elements(); i++) {
        t_crt_chip_chunk *cc = crt->chip_chunks[i];
        uint16_t size = get_word(cc->header + CRTCHP_SIZE);
        uint16_t load = get_word(cc->header + CRTCHP_LOAD);
        

        // Get EEPROM state from Hardware
        if ((load == 0xDE00) && (size == 0x800)) {
            if (getFpgaCapabilities() & CAPAB_EEPROM) {
                if (C64 :: get_eeprom_dirty()) {
                    // if not dirty, there is no need to update buffer
                    C64 :: get_eeprom_data(cc->ram_location);
                }
            }
        }

        if (!cc->mandatory)
        {
           bool empty = true;
           uint32_t *ram_location_32bit = (uint32_t *) cc->ram_location;
           
           for (int i=0; i<size/4; i++)
              if (ram_location_32bit[i] != 0xFFFFFFFF)
                 empty = false;
                 
           if (empty)
               continue;
        }
        
        
        res = fo->write(cc->header, 0x10, &written);
        if (res != FR_OK) {
            break;
        }

        uint8_t *data = cc->ram_location;
        if (eapi && (eapi >= data) && (eapi + 768 <= data + size)) {
            uint32_t before = eapi - data;
            res = fo->write(data, before, &written);
            if (res == FR_OK) {
                res = fo->write(crt->original_eapi, 768, &written);
            }
            if (res == FR_OK) {
                res = fo->write(eapi + 768, size - before - 768, &written);
            }
        } else {
            res = fo->write(data, size, &written);
        }
        if (res != FR_OK) {
            break;
        }
    }

    if (res == FR_OK) {
        return SSRET_OK;
    } else {
        return SSRET_DISK_ERROR;
    }
}

// IDEDOS for V3 banks with STA $DE32-$DE35, V4 with STA $DE60-$DE7F. Like VICE
// (ide64_common_attach), the first such store in the $DE60-$DEFF ROM window of
// bank 0 decides.
bool C64_CRT :: is_ide64_v3(void)
{
    for (int i = 0x1E60; i < 0x1EFD; i++) {
        if ((cart_memory[i] == 0x8D) && (cart_memory[i + 2] == 0xDE)) {
            uint8_t lo = cart_memory[i + 1];
            if (((lo - 2) & 0xFC) == 0x30) {
                return true;
            }
            if ((lo & 0xF8) == 0x60) {
                return false;
            }
        }
    }
    return false;
}

void C64_CRT :: find_eeprom(void)
{
    // If the hardware doesn't support EEPROM, there is no need to modify the CRT.
    if (!(getFpgaCapabilities() & CAPAB_EEPROM)) {
        return;
    }

    // If the CRT contains an eeprom chunk, no modification is required.
    for(int i=0; i < chip_chunks.get_elements(); i++) {
        t_crt_chip_chunk *ch = chip_chunks[i];
        uint16_t load = get_word(ch->header + CRTCHP_LOAD);
        uint16_t size = get_word(ch->header + CRTCHP_SIZE);
        if ((load == 0xDE00) && (size <= 0x800)) {
            // EEPROM found, no action required
            return;
        }
    }

    // EEPROM chunk not found, so let's create one and clear it.
    t_crt_chip_chunk *ch = new t_crt_chip_chunk;
    ch->mandatory = true;
    const uint8_t eeprom_header[16] = { 0x43, 0x48, 0x49, 0x50, 0x00, 0x00, 0x08, 0x10,
                                        0x00, 0x00, 0x00, 0x00, 0xDE, 0x00, 0x08, 0x00
    };
    memcpy(ch->header, eeprom_header, 16);

    // This shouldn't happen
    if (eeprom_buffer) {
        delete[] eeprom_buffer;
        eeprom_buffer = 0;
    }
    // New bit of memory, cleared
    eeprom_buffer = new uint8_t[0x800];
    eeprom_size = 0x800;
    memset(eeprom_buffer, 0xFF, 0x800);
    ch->ram_location = eeprom_buffer;

    // Add it to the chunks of the file
    chip_chunks.append(ch);

    // Clear EEPROM in hardware as well
    C64 :: set_eeprom_data(eeprom_buffer);
}

int C64_CRT :: clear_crt(void)
{
    C64_CRT *work = get_instance(); // Singleton.
    work->initialize(NULL, 0);
    return 0;
}

bool C64_CRT :: is_valid(void)
{
    C64_CRT *crt = get_instance(); // Singleton.
    return (crt->machine != 0);
}
