# D2B HTTP adapter HOST regression

The test includes the real `d2b_http_adapter.cpp` and compiles the unmodified
ESP-IDF v5.5.4 `httpd_ws.c`. HTTP dispatch, session metadata and FreeRTOS are
HOST shims. A real Linux TCP connection binds only to `127.0.0.1`; no device,
AP, USB or serial access is used. This is not an ESP-IDF task-scheduling or
lwIP/physical delivery qualification.

```bash
cmake -S components/wifi_config_service/test/host -B build-adapter \
  -DIDF_PATH="$IDF_PATH" -DCMAKE_BUILD_TYPE=Debug
cmake --build build-adapter
ctest --test-dir build-adapter --output-on-failure
```

Set `IDF_PATH` to a separately verified v5.5.4 SDK checkout. Configuration
prints the SHA-256 of the SDK source actually compiled. For sanitizers add
`-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"`
and the same flags as `CMAKE_C_FLAGS` in a fresh output directory.

Coverage includes binary 4 bytes, text 2049 bytes, SDK pending data, malformed
JSON, invalid state/authentication, send-header/payload failure (error and Close),
mid-receive disconnect, enormous advertised frames, slow-drip absolute receive
deadline, receive-override failure, fragmented input, normal hello/start/stop,
end/stopped ordering, close and reconnect. Close must precede owner release.

For the before comparison, copy this test directory into a separate worktree
at `888df9b44960277a92b076ea92bb09bafe4a90dc`; leave its adapter unchanged.
Run the executable with `--expect-legacy` to record old behavior, then without
that flag to demonstrate the regression assertion fails on unconsumed payload.
Use a different build directory for the modified adapter. The legacy flag
selects expectations only; it does not substitute another adapter or WS server.
