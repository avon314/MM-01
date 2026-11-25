# HTTPS test tools (FW1_MM-01_R1, Monitor Module-01)

PC-side tools for testing the device's TLS 1.2 client. They come from the reference firmware TFW1_BMS_SERVER_R1, which uses the same TLS code and configuration (rev 3: ECDHE-ECDSA- and ECDHE-RSA-AES128-GCM-SHA256, P-256, no max_fragment_length). Run them on Linux, macOS, or Windows with Git Bash and Python 3.

## Steps

1. **Make a server certificate:** `./make_certs.sh mm01-test.local rsa` (or `ecdsa`). This writes `srv.key` and `srv.pem`. Both key types work with this firmware.
2. **Seed:** nothing to do. On first use the device creates its own seed in the last 4 KB of flash and logs `TLS: default seed created`. Builds with `MM_TLS_TEST_FIXED_SEED=1` in the project symbols use a fixed compiled-in seed instead (lab only; never ship).
3. **Run a server**, using either of these:
   - `./s_server.sh 8443 rsa`: handshake only, with the full message trace. Answers every request with a status page, so the device will not find a JSON reply.
   - `python3 post_echo.py 8443`: the real POST and JSON round trip. Edit `REPLY` to send the JSON the device expects.
4. **Point the device at the server:** set the server endpoint in the configuration Utility (`ServerCfg.server_endpoint`) to `https://<PC-IP>:8443/api/method/avon_iot.apis.iot.endpoint`, or just `<PC-IP>:8443` (the default path is then used). An `http://` endpoint is rejected by an HTTPS build. Use a dummy token with any echo server.

The device posts on the application's own poll timer (`gb_rtc_send_to_server_f`).

## What to check

| Check | Where |
|---|---|
| Cipher suite, group P-256 | s_server output, or the cipher post_echo prints |
| No `max_fragment_length` extension in the ClientHello | `s_server -msg` trace |
| First-boot seed | device UART `TLS: default seed created` (only when no valid seed record exists) |
| Full handshake time | device UART `TLS: handshake ms = ...` (first poll) |
| Resumed handshake on later polls | s_server shows `Reused session`; device handshake time much shorter |
| TLS pool peak, task stack, heaps (`MM_MEM_STATS=1` in the project symbols) | device `TLSMEM ...`, `TLS pool used/peak/size`, `FreeRTOS heap free / size`, `Client stack unused words` |

## Expected failures

The device should log a failure, send nothing, close cleanly and try again at the next poll in each of these cases:
- **TLS 1.3-only server:** `openssl s_server -tls1_3 ...`.
- **Wrong host / no DNS:** `TLS: DNS lookup failed`.
- **Server unreachable or cable pulled:** `Failed to connect to server.` (or a `netconn_write err` during the handshake).

Because the device uses `VERIFY_NONE`, it **accepts** a self-signed, wrong-hostname or expired certificate. That is the decided behaviour. It still parses every certificate the server sends: a chain with a SHA-384 signature or a P-384 key makes the handshake fail (`probe_server.sh` shows the chain).

`probe_server.sh <host>` characterises a real server. If it prints `INTERCEPTED`, antivirus HTTPS scanning on the PC answered instead of the server: use another machine.
