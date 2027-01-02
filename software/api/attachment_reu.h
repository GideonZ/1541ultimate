#ifndef ATTACHMENT_REU
#define ATTACHMENT_REU

#include "routes.h"

// should come from linker file
#define REU_MEMORY_BASE 0x1000000
#define REU_MAX_SIZE    0x1000000

extern "C" {
    #include "multipart.h"
}

class REUWriter
{
    size_t file_size;
    bool complete;   // one file is in; what other parts of the form hold is ignored
    uint32_t offset; // where in the REU the data goes
    uint32_t limit;  // how much fits there; the rest is counted, but not written
    HTTPReqMessage *req;
    HTTPRespMessage *resp;
    ArgsURI *args;
    const ApiCall_t *func;
public:
    REUWriter() {
        req = NULL;
        resp = NULL;
        args = NULL;
        func = NULL;
        file_size = 0;
        complete = false;
        offset = 0;
        limit = REU_MAX_SIZE;
    }

    ~REUWriter()
    {
    }

    void create_callback(HTTPReqMessage *req, HTTPRespMessage *resp, ArgsURI *args, const ApiCall_t *func)
    {
        this->req = req;
        this->resp = resp;
        this->args = args;
        this->func = func;
    }

    void set_range(uint32_t offset, uint32_t limit)
    {
        this->offset = offset;
        this->limit = limit;
    }

    size_t get_size(void) { return file_size; }

    static void collect_wrapper(BodyDataBlock_t *block)
    {
        REUWriter *writer = (REUWriter *)block->context;
        writer->collect(block);
    }

    void collect(BodyDataBlock_t *block)
    {
        char filename[128];
        HTTPHeaderField *f;
        int len;

        switch(block->type) {
            case eStart:
                break;
            case eDataStart:
            case eSubHeader:
                break;
            case eDataBlock:
                if (complete) {
                    break;
                }
                len = block->length;
                if (file_size < limit) {
                    int fits = (len > (int)(limit - file_size)) ? (int)(limit - file_size) : len;
                    memcpy((uint8_t *)(REU_MEMORY_BASE) + offset + file_size, block->data, fits);
                }
                file_size += len;
                break;
            case eDataEnd:
                complete = true;
                break;
            case eTerminate:
                printf("Uploaded data to REU has size %d:\n", (int)file_size);

                // The actual function should now be called to do something with these files
                if (func) {
                    ResponseWrapper respw(resp);
                    if (args->Validate(*func, &respw) != 0) {
                        respw.json_response(HTTP_BAD_REQUEST);
                    } else {
                        func->proc(*args, req, &respw, this); // this = body (attachment writer object)
                    }
                    delete args;
                }
                delete this;
                break;
            case eAbort:
                // Connection torn down before the body finished: release the
                // request args and this writer without running the incomplete
                // API call.
                if (args) {
                    delete args;
                }
                delete this;
                break;
        }
    }
};

REUWriter *attachment_reu(HTTPReqMessage *req, HTTPRespMessage *resp, const ApiCall_t *func, ArgsURI *args);

#endif
