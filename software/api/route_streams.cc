#include "routes.h"
#include "subsys.h"
#include "http_codes.h"
#include "data_streamer.h"
#include "json.h"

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

// The stream that the path names, or -1 after answering that there is none.
static int stream_index(ArgsURI &args, ResponseWrapper *resp)
{
    const char *name = args.get_path(0);
    const int index = name ? streamDict[name] : -1;
    if (!name) {
        resp->error("No stream name given in path");
    } else if (index < 0) {
        resp->error("Unrecognized stream name '%s'", name);
    }
    if (index < 0) {
        resp->json_response(HTTP_NOT_FOUND);
    }
    return index;
}

static SubsysResultCode_t stream_command(SubsysResultCode_e (*call)(SubsysCommand *), int mode, const char *path)
{
    SubsysCommand *sys_command = new SubsysCommand(NULL, -1, (int)dataStreamer, mode, path, "");
    sys_command->direct_call = call;
    return sys_command->execute();
}

API_DOC(GET, streams, none,
    TAG("Streams")
    SUMMARY("List the running data streams")
    DESCRIPTION("Reports every stream that is running, whether it was started by this API, from the "
                "menu or over the DMA service. The list is empty when nothing is being sent.\n"
                "\n"
                "The order is video, audio, debug, with Ethernet before WiFi. `ip`, `frame_interval`, "
                "`palette`, `sample_rate` and `channel_mode` have the same values as the options of "
                "`start_wifi`. `start` takes only `ip` and `palette`, as the format over Ethernet is fixed.\n"
                "\n"
                "The streams are sent over UDP, so a listed stream may have no receiver.")
    PATH("/v1/streams", "listStreams", "")
    RESPONSE("200", "application/json", "StreamsResponse", "The running streams.", "")
    RESPONSE_EXAMPLE("200", "Video over WiFi and audio over Ethernet", "{\n  \"streams\" : [\n    {\n      \"stream\" : \"video\",\n      \"interface\" : \"wifi\",\n      \"source_ip\" : \"192.168.1.21\",\n      \"ip\" : \"192.168.1.10:11000\",\n      \"stops_in_ms\" : 0,\n      \"encoding\" : \"context\",\n      \"frame_interval\" : 1,\n      \"palette\" : 0\n    },\n    {\n      \"stream\" : \"audio\",\n      \"interface\" : \"ethernet\",\n      \"source_ip\" : \"192.168.1.20\",\n      \"ip\" : \"239.0.1.65:11001\",\n      \"stops_in_ms\" : 0,\n      \"encoding\" : \"pcm\",\n      \"sample_rate\" : 48000,\n      \"channel_mode\" : \"stereo\"\n    }\n  ],\n  \"errors\" : []\n}", "")
)
API_CALL(GET, streams, none, NULL, ARRAY({ }))
{
    stream_info_t running[STREAM_INFO_MAX];
    const int count = dataStreamer->runningStreams(running);
    JSON_List *streams = JSON::List();
    resp->json->add("streams", streams);
    for (int i = 0; i < count; i++) {
        stream_info_json(streams, running[i]);
    }
    resp->json_response(HTTP_OK);
}

API_DOC(PUT, streams, start,
    TAG("Streams")
    SUMMARY("Start a data stream")
    DESCRIPTION("Sends the named stream to a listening host over UDP. `video` carries the VIC "
                "output, `audio` the sound, and `debug` a trace of the cartridge bus.\n"
                "\n"
                "`ip` may be an address or a host name, and may carry a port as `address:port`. "
                "Without a port the stream goes to 11000 for video, 11001 for audio and 11002 for "
                "debug. A multicast group from 224.0.0.0 to 239.255.255.255 is accepted in place "
                "of a single host, in which case every listener that joined the group receives "
                "the stream.\n"
                "\n"
                "To send to a single host the device looks up that host's hardware address on the "
                "wired port, or the gateway's when the host is on another subnet. When name "
                "resolution or the hardware-address lookup fails, the call fails with 404.\n"
                "\n"
                "Video and debug share hardware and cannot both run on the wire, so a "
                "start of one that succeeds ends the other.\n"
                "\n"
                "The stream leaves through the wired Ethernet port, whichever interface carried "
                "this request. Without an Ethernet link that has an IP address the call fails, "
                "even when WiFi is connected. `start_wifi` sends video and audio over WiFi.\n"
                "\n"
                "The packets are described in "
                "https://github.com/GideonZ/1541ultimate/blob/master/doc/stream_formats.md.")
    PATH("/v1/streams/{stream}:start", "startStream", "")
    PATH_PARAM("stream", "string", "Which stream to act on.", "video")
    PATH_PARAM_ENUM("stream", "video,audio,debug")
    PARAM("ip", "string", "Where to send the stream. An address, optionally followed by a port.", "", "192.168.1.10:11000")
    PARAM("palette", "integer", "For video: 1 also sends the VIC palette, in packets of its own. The most recent wired start sets this for every receiver.", "", "0")
    PARAM_ENUM("palette", "0,1")
    RESPONSE("200", "application/json", "ErrorResponse", "The stream is running.", "")
    RESPONSE_ERROR("400", "Palette must be 0 or 1 and is only valid for the video stream", "")
    RESPONSE_ERROR("400", "Invalid Parameter", "")
    RESPONSE_ERROR("404", "Unrecognized stream name 'screen'", "")
    RESPONSE_ERROR("404", "Network Host Resolve Error", "")
    RESPONSE_ERROR("503", "Wired Ethernet link is down or has no IP address", "")
)
API_CALL(PUT, streams, start, NULL, ARRAY ( { { "ip", P_REQUIRED }, { "palette", P_OPTIONAL } }))
{
    const int streamIndex = stream_index(args, resp);
    if (streamIndex < 0) {
        return;
    }
    // Checked before anything is stopped, so a rejected request changes nothing.
    int mode;
    const char *optionError = stream_start_mode(streamIndex, args.get_or("palette", NULL), &mode);
    if (optionError) {
        resp->error(optionError);
        resp->json_response(HTTP_BAD_REQUEST);
        return;
    }
    if (!*args["ip"]) { // an empty path would start the stream to the saved destination
        resp->error("Invalid Parameter");
        resp->json_response(HTTP_BAD_REQUEST);
        return;
    }
    SubsysResultCode_t retval = stream_command(DataStreamer :: S_startStream, mode, args["ip"]);
    resp->error(SubsysCommand::error_string(retval.status));
    resp->json_response(SubsysCommand::http_response_map(retval.status));
}

API_DOC(PUT, streams, start_wifi,
    TAG("Streams")
    SUMMARY("Start a data stream over WiFi")
    DESCRIPTION("Sends video or audio to a listening host over UDP, through the WiFi interface. "
                "The stream can run beside the wired one of the same kind. Starting it again "
                "applies the new options.\n"
                "\n"
                "`ip` may be an address or a host name of a single host, and may carry a port as "
                "`address:port`. Without a port the stream goes to 11000 for video and 11001 for "
                "audio. When name resolution or the lookup of the host's hardware address fails, "
                "the call fails with 404.\n"
                "\n"
                "The stream runs until `stop_wifi`, or until the WiFi link goes down or its address "
                "changes. The frame rate of the video drops when the link cannot carry every frame. "
                "Video and audio are compressed without loss of pixels or samples, except where "
                "`sample_rate` or `channel_mode` say otherwise.\n"
                "\n"
                "The packets are described in "
                "https://github.com/GideonZ/1541ultimate/blob/master/doc/stream_formats.md.")
    PATH("/v1/streams/video:start_wifi", "startVideoWifi", "Start the video stream over WiFi")
    PATH("/v1/streams/audio:start_wifi", "startAudioWifi", "Start the audio stream over WiFi")
    PARAM("ip", "string", "Where to send the stream. An address or host name, optionally followed by a port.", "", "192.168.1.10")
    PARAM_FOR("startVideoWifi", "palette", "integer", "1 also sends the VIC palette, in packets of its own.", "0", "")
    PARAM_ENUM_FOR("startVideoWifi", "palette", "0,1")
    PARAM_FOR("startVideoWifi", "frame_interval", "integer(1..255)", "Send at most one frame in this many.", "1", "")
    PARAM_FOR("startAudioWifi", "channel_mode", "string", "`auto` sends one channel while left and right are practically the same, and stereo otherwise. `stereo` always sends both without loss. `mono` always sends the mean of both, which leaves more of the link for the video.", "auto", "")
    PARAM_ENUM_FOR("startAudioWifi", "channel_mode", "auto,stereo,mono")
    PARAM_FOR("startAudioWifi", "sample_rate", "integer", "The sample rate in Hz. `24000` leaves more of the link for the video and removes the highest treble. For stereo sound, `24000` with `stereo` is closer to the original than `mono` with `48000`, at about the same data rate.", "48000", "")
    PARAM_ENUM_FOR("startAudioWifi", "sample_rate", "24000,48000")
    RESPONSE("200", "application/json", "ErrorResponse", "The stream is running.", "")
    RESPONSE_ERROR("400", "Palette must be 0 or 1 and is only valid for the video stream", "startVideoWifi")
    RESPONSE_ERROR("400", "Channel_mode is only valid for the audio stream", "startVideoWifi")
    RESPONSE_ERROR("400", "Sample_rate is only valid for the audio stream", "startVideoWifi")
    RESPONSE_ERROR("400", "Frame_interval must be a whole number from 1 to 255", "startVideoWifi")
    RESPONSE_ERROR("400", "Channel_mode must be auto, stereo or mono", "startAudioWifi")
    RESPONSE_ERROR("400", "Sample_rate must be 24000 or 48000", "startAudioWifi")
    RESPONSE_ERROR("400", "A WiFi stream needs a single host, not a multicast group or broadcast", "")
    RESPONSE_ERROR("400", "Invalid Parameter", "")
    RESPONSE_ERROR("404", "Network Host Resolve Error", "")
    RESPONSE_ERROR("500", "Out of memory", "")
    RESPONSE_ERROR("501", "The FPGA has no WiFi stream block", "")
    RESPONSE_ERROR("503", "WiFi link is down or has no IP address", "")
    RESPONSE_ERROR("503", "The WiFi stream hardware has not released its buffer yet", "")
)
API_CALL(PUT, streams, start_wifi, NULL, ARRAY ( { { "ip", P_REQUIRED }, { "palette", P_OPTIONAL }, { "channel_mode", P_OPTIONAL },
                                                   { "frame_interval", P_OPTIONAL }, { "sample_rate", P_OPTIONAL } }))
{
    const int streamIndex = stream_index(args, resp);
    if (streamIndex < 0) {
        return;
    }
    int mode;
    const char *optionError = stream_start_wifi_mode(streamIndex, args.get_or("palette", NULL), args.get_or("channel_mode", NULL),
                                                     args.get_or("frame_interval", NULL), args.get_or("sample_rate", NULL), &mode);
    if (optionError) {
        resp->error(optionError);
        resp->json_response(HTTP_BAD_REQUEST);
        return;
    }
    if (!wifiStreamer) {
        resp->error("The FPGA has no WiFi stream block");
        resp->json_response(HTTP_NOT_IMPLEMENTED);
        return;
    }
    SubsysResultCode_t retval = stream_command(DataStreamer :: S_startStream, mode, args["ip"]);
    resp->error(SubsysCommand::error_string(retval.status));
    resp->json_response(SubsysCommand::http_response_map(retval.status));
}

API_DOC(PUT, streams, stop,
    TAG("Streams")
    SUMMARY("Stop a data stream")
    DESCRIPTION("Stops the named stream on the wired Ethernet port. Stopping a stream that is not "
                "running is not an error, so this is safe to call unconditionally when a client "
                "shuts down. A stream started with `start_wifi` keeps running until `stop_wifi`.")
    PATH("/v1/streams/{stream}:stop", "stopStream", "")
    PATH_PARAM("stream", "string", "Which stream to act on.", "video")
    PATH_PARAM_ENUM("stream", "video,audio,debug")
    RESPONSE("200", "application/json", "ErrorResponse", "The stream is stopped.", "")
    RESPONSE_ERROR("404", "Unrecognized stream name 'screen'", "")
)
API_CALL(PUT, streams, stop, NULL, ARRAY ( { } ))
{
    const int streamIndex = stream_index(args, resp);
    if (streamIndex < 0) {
        return;
    }
    stream_command(DataStreamer :: S_stopStream, streamIndex, "");
    resp->json_response(HTTP_OK);
}

API_DOC(PUT, streams, stop_wifi,
    TAG("Streams")
    SUMMARY("Stop a data stream over WiFi")
    DESCRIPTION("Stops the named stream on the WiFi interface. Stopping a stream that is not "
                "running is not an error. A stream started with `start` keeps running until `stop`. "
                "Video sends the frames it has stored first, so the call can take up to a second.")
    PATH("/v1/streams/{stream}:stop_wifi", "stopStreamWifi", "")
    PATH_PARAM("stream", "string", "Which stream to act on.", "video")
    PATH_PARAM_ENUM("stream", "video,audio")
    RESPONSE("200", "application/json", "ErrorResponse", "The stream is stopped.", "")
    RESPONSE_ERROR("400", "The debug stream is sent over Ethernet only", "")
    RESPONSE_ERROR("404", "Unrecognized stream name 'screen'", "")
    RESPONSE_ERROR("501", "The FPGA has no WiFi stream block", "")
)
API_CALL(PUT, streams, stop_wifi, NULL, ARRAY ( { } ))
{
    const int streamIndex = stream_index(args, resp);
    if (streamIndex < 0) {
        return;
    }
    if (streamIndex == STREAM_ID_DEBUG) {
        resp->error("The debug stream is sent over Ethernet only");
        resp->json_response(HTTP_BAD_REQUEST);
        return;
    }
    SubsysResultCode_t retval = stream_command(DataStreamer :: S_stopStream, streamIndex | STREAM_MODE_WIFI, "");
    if (retval.status == SSRET_NOT_IMPLEMENTED) {
        resp->error("The FPGA has no WiFi stream block");
    }
    resp->json_response(SubsysCommand::http_response_map(retval.status));
}
