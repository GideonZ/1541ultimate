#include "routes.h"
#include "subsys.h"
#include "http_codes.h"
#include "data_streamer.h"

class StreamNameToInt : public Dict<const char *, int>
{
public:
    StreamNameToInt() : Dict(3, NULL, -1, &strcasecmp) {
        set("video", 0);
        set("audio", 1);
        set("debug", 2);
    }
};
static StreamNameToInt streamDict;

API_DOC(PUT, streams, start,
    TAG("Streams")
    SUMMARY("Start a data stream")
    DESCRIPTION("Sends the named stream to a listening host over UDP. `video` carries the VIC "
                "output, `audio` the sound, and `debug` a trace of the cartridge bus.\n"
                "\n"
                "`ip` may be an address or a host name, and may carry a port as `address:port`. "
                "Without a port the stream goes to 11000 for video, 11001 for audio and 11002 for "
                "debug. A multicast group from 232.0.0.0 to 239.255.255.255 is accepted in place "
                "of a single host, in which case every listener that joined the group receives "
                "the stream.\n"
                "\n"
                "To send to a single host the device looks up that host's hardware address on the "
                "wired port, or the gateway's when the host is on another subnet. When name "
                "resolution or the hardware-address lookup fails, the call fails with 404.\n"
                "\n"
                "Video and debug share hardware and cannot both run on the wire, so starting "
                "video on the wire stops debug first.\n"
                "\n"
                "By default the streams leave through the wired Ethernet port, whichever "
                "interface carried this request. Without an Ethernet link that has an IP address "
                "the call fails, even when WiFi is connected.\n"
                "\n"
                "`interface=wifi` sends video or audio over WiFi, to a single host. It can run "
                "beside the wired stream of the same kind. Starting it again applies the new "
                "options.\n"
                "\n"
                "The frame rate of WiFi video drops when the link cannot carry every frame. A WiFi "
                "stream stops when the WiFi link goes down or its address changes, and has to be "
                "started again.\n"
                "\n"
                "WiFi audio is mono, wired audio is stereo at 48 kHz. The packets of all streams are "
                "described in "
                "https://github.com/GideonZ/1541ultimate/blob/master/doc/stream_formats.md.")
    PATH("/v1/streams/{stream}:start", "startStream", "")
    PATH_PARAM("stream", "string", "Which stream to act on.", "video")
    PATH_PARAM_ENUM("stream", "video,audio,debug")
    PARAM("ip", "string", "Where to send the stream. An address, optionally followed by a port.", "", "192.168.1.10:11000")
    PARAM("palette", "integer", "For video: 1 also sends the VIC palette, in packets of its own. The most recent start on an interface sets this for every receiver there.", "", "0")
    PARAM("interface", "string", "The interface the stream leaves through.", "ethernet", "wifi")
    PARAM_ENUM("interface", "ethernet,wifi")
    PARAM("encoding", "string", "Only with `interface=wifi`. For video: `packbits`, the default, or `raw` for the packets of the wired stream. For audio: `pcm`, the default, for 16 bit samples, or `mulaw` for G.711 mu-law bytes.", "", "")
    PARAM_ENUM("encoding", "packbits,raw,pcm,mulaw")
    PARAM("interval", "integer(1..255)", "Only for video with `interface=wifi`: send at most one frame in this many. The default is 1.", "", "")
    PARAM("rate", "integer", "Only for audio with `interface=wifi`: the sample rate in Hz. The default is 24000.", "", "")
    PARAM_ENUM("rate", "24000,48000")
    RESPONSE("200", "application/json", "ErrorResponse", "The stream is running.", "")
    RESPONSE_ERROR("400", "Palette must be 0 or 1 and is only valid for the video stream", "")
    RESPONSE_ERROR("400", "Interface must be ethernet or wifi", "")
    RESPONSE_ERROR("400", "The debug stream is sent over Ethernet only", "")
    RESPONSE_ERROR("400", "Encoding, interval and rate are only valid with interface=wifi", "")
    RESPONSE_ERROR("400", "Encoding must be packbits or raw for video", "")
    RESPONSE_ERROR("400", "Encoding must be pcm or mulaw for audio", "")
    RESPONSE_ERROR("400", "Interval is only valid for the video stream", "")
    RESPONSE_ERROR("400", "Interval must be a whole number from 1 to 255", "")
    RESPONSE_ERROR("400", "Rate is only valid for the audio stream", "")
    RESPONSE_ERROR("400", "Rate must be 24000 or 48000", "")
    RESPONSE_ERROR("400", "A WiFi stream needs a single host, not a multicast group or broadcast", "")
    RESPONSE_ERROR("404", "Unrecognized stream name 'screen'", "")
    RESPONSE_ERROR("404", "Network Host Resolve Error", "")
    RESPONSE_ERROR("500", "Out of memory", "")
    RESPONSE_ERROR("501", "The FPGA has no WiFi stream block", "")
    RESPONSE_ERROR("503", "Wired Ethernet link is down or has no IP address", "")
    RESPONSE_ERROR("503", "WiFi link is down or has no IP address", "")
    RESPONSE_ERROR("503", "The WiFi stream hardware has not released its buffer yet", "")
)
API_CALL(PUT, streams, start, NULL, ARRAY ( { { "ip", P_REQUIRED }, { "palette", P_OPTIONAL }, { "interface", P_OPTIONAL },
                                              { "encoding", P_OPTIONAL }, { "interval", P_OPTIONAL },
                                              { "rate", P_OPTIONAL } }))
{
    const char *streamName = args.get_path(0);
    SubsysCommand *sys_command;

    if (!streamName) {
        resp->error("No stream name given in path");
        resp->json_response(HTTP_NOT_FOUND);
        return;
    }
    int streamIndex = streamDict[streamName];
    if (streamIndex < 0) {
        resp->error("Unrecognized stream name '%s'", streamName);
        resp->json_response(HTTP_NOT_FOUND);
        return;
    }

    // Checked before anything is stopped, so a rejected request changes nothing.
    int mode;
    const char *optionError = stream_start_mode(streamIndex, args.get_or("interface", NULL), args.get_or("palette", NULL),
                                                args.get_or("encoding", NULL), args.get_or("interval", NULL),
                                                args.get_or("rate", NULL), &mode);
    if (optionError) {
        resp->error(optionError);
        resp->json_response(HTTP_BAD_REQUEST);
        return;
    }
    if ((mode & STREAM_MODE_WIFI) && !wifiStreamer) {
        resp->error("The FPGA has no WiFi stream block");
        resp->json_response(HTTP_NOT_IMPLEMENTED);
        return;
    }

    if ((streamIndex == 0) && !(mode & STREAM_MODE_WIFI)) { // video streams require debug to be off
        sys_command = new SubsysCommand(NULL, -1, (int)dataStreamer, 2, "", "");
        sys_command->direct_call = DataStreamer :: S_stopStream;
        sys_command->execute();
    }

    sys_command = new SubsysCommand(NULL, -1, (int)dataStreamer, mode, args["ip"], "");
    sys_command->direct_call = DataStreamer :: S_startStream;
    SubsysResultCode_t retval = sys_command->execute();
    resp->error(SubsysCommand::error_string(retval.status));
    resp->json_response(SubsysCommand::http_response_map(retval.status));
}

API_DOC(PUT, streams, stop,
    TAG("Streams")
    SUMMARY("Stop a data stream")
    DESCRIPTION("Stops the named stream. Stopping a stream that is not running is not an error, "
                "so this is safe to call unconditionally when a client shuts down.\n"
                "\n"
                "Without `interface`, the stream stops on Ethernet and on WiFi. A WiFi video "
                "stream completes its frame first, so the call can take up to half a second.")
    PATH("/v1/streams/{stream}:stop", "stopStream", "")
    PATH_PARAM("stream", "string", "Which stream to act on.", "video")
    PATH_PARAM_ENUM("stream", "video,audio,debug")
    PARAM("interface", "string", "Stop the stream on this interface only.", "", "wifi")
    PARAM_ENUM("interface", "ethernet,wifi")
    RESPONSE("200", "application/json", "ErrorResponse", "The stream is stopped.", "")
    RESPONSE_ERROR("400", "Interface must be ethernet or wifi", "")
    RESPONSE_ERROR("400", "The debug stream is sent over Ethernet only", "")
    RESPONSE_ERROR("404", "Unrecognized stream name 'screen'", "")
)
API_CALL(PUT, streams, stop, NULL, ARRAY ( { { "interface", P_OPTIONAL } } ))
{
    SubsysCommand *sys_command;

    const char *streamName = args.get_path(0);
    if (!streamName) {
        resp->error("No stream name given in path");
        resp->json_response(HTTP_NOT_FOUND);
        return;
    }
    int streamIndex = streamDict[streamName];
    if (streamIndex < 0) {
        resp->error("Unrecognized stream name '%s'", streamName);
        resp->json_response(HTTP_NOT_FOUND);
        return;
    }

    int mode;
    const char *optionError = stream_stop_mode(streamIndex, args.get_or("interface", NULL), &mode);
    if (optionError) {
        resp->error(optionError);
        resp->json_response(HTTP_BAD_REQUEST);
        return;
    }

    sys_command = new SubsysCommand(NULL, -1, (int)dataStreamer, mode, "", "");
    sys_command->direct_call = DataStreamer :: S_stopStream;
    sys_command->execute();
    resp->json_response(HTTP_OK);
}
