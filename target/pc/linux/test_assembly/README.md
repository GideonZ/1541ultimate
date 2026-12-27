# Assembly64 host regression

Run on Linux with GCC/G++, Make and POSIX sockets:

```sh
make -B -C target/pc/linux/test_assembly test
```

The executable links the production Assembly64 client, HTTP parser, multipart
collector, temporary-file writer, FileManager and FileSystemA64. Link wrappers
redirect DNS and connect calls to an ephemeral loopback listener. A small storage
adapter maps the `/Temp` medium to a private `mkdtemp` directory. No public server,
device, firmware installation or privileged port is used. The command has a
45-second execution guard and enables AddressSanitizer and UndefinedBehaviorSanitizer.

Coverage includes all three JSON callers and the binary download/cache path:

- Empty responses, incomplete headers, short fixed-length bodies and incomplete
  chunked bodies are rejected, even when the received prefix is valid JSON.
- Failed preset requests do not populate the preset cache.
- Repeated failed downloads issue new HTTP requests and leave no partial upload
  or cache files, live writer context or open storage handles.
- Incomplete multipart downloads discard every collected file.
- A complete retry returns the exact bytes; a subsequent cache hit needs no new
  HTTP request. Complete empty and chunked downloads remain usable.

A server that accepts and stays silent, stalls mid-body, or does not answer the
connect must be given up on after `HTTP_REQUEST_TIMEOUT_MS` (two seconds in this
build); a slow reply that keeps moving must still be accepted.

The browser reload case compiles the production Assembly64 wrapper and calls
child invalidation through the browser's base type. A fixture supplies disk
children and verifies that opening the refreshed listing reads the current
entries. The Jumpman Junior menu sequence and disk mount require a device.
