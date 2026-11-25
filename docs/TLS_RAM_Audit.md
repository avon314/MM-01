# TLS client RAM audit — TFW1_BMS_SERVER_R1 (Phase 1 audit + Phase 2 baseline)

> **Copied into FW1_MM-01_R1 on 2026-11-25** from the reference firmware TFW1_BMS_SERVER_R1
> (`K_Git_Hub_2300_Test_Firmware`, branch `feature/https-client`). The measurements below are the
> reference firmware's. MM-01 uses the same TLS configuration (rev 3) and libraries; its own
> differences: the seed is an append log in one 4 KB flash block (0x004FF000) with a default seed
> created on the device, lwIP `MEM_SIZE` 8 KB, FreeRTOS heap 0x7000. Re-measure on MM-01 with
> `MM_MEM_STATS=1` before changing any size (section 4).

Date: 2026-11-18. Branch `feature/https-client`, after commit 89451d1 (both cipher suites).
Status: **Phases 1–2 done. No optimisation has been made yet: Phase 3 waits for approval.**

## 0. The platform, as detected from the project

The brief assumed XC32 / MPLAB Harmony 3 / ATSAME53. The project is different:

| Item | Actual |
|---|---|
| MCU | ATSAM4E16E (Cortex-M4F, 1 MB flash, 128 KB RAM) |
| Toolchain / IDE | arm-none-eabi-gcc 6.3.1 / Atmel Studio 7 (ASF 3), `-Os` libraries |
| RTOS / stack | FreeRTOS 7.3.0 (heap_4, 26,624 B), lwIP 1.4.1 netconn API |
| TLS | Mbed TLS 4.1.1 + TF-PSA-Crypto 1.1.1, prebuilt `ThirdParty/mbedtls41/{Debug,Release}/libmbedtls41.a` |
| Entropy | no TRNG on the SAM4E: NV seed only (`MBEDTLS_ENTROPY_NV_SEED`, 2 flash slots) |

Therefore the measurements use `arm-none-eabi-size` and the GNU ld map file, not `xc32-size`. There is no Harmony 3 crypto driver to evaluate.

## 1. Files on the TLS path

| Role | File |
|---|---|
| TLS/X.509 config | `TFW1_BMS_SERVER_R1/src/config/mbedtls/mm01_mbedtls_config.h` |
| Crypto config (PSA_WANT_*) | `TFW1_BMS_SERVER_R1/src/config/mbedtls/mm01_crypto_config.h` |
| TLS client, BIO callbacks (netconn), pool | `src/network/tls_client.c/.h` |
| Time, NV seed (entropy) | `src/network/tls_platform.c/.h` |
| App/library config match check | `src/network/tls_cfg_guard.c/.h` |
| Transport wrapper | `src/network/net_xport.c/.h` |
| HTTP client and task | `src/network/https_client.c/.h`, endpoint/token in `src/config/conf_https.h` |
| Seed provisioning over UART | `src/Factory/factory_cmd.c` |
| Task creation and stack | `src/RTOS/user_rtos.c/.h`, stack size in `https_client.h` |
| Debug-only diagnostics (temporary) | `src/network/tls_diag.c` (`--wrap` linker flags, Debug only) |
| CA certificate storage | **none**: there is no CA certificate, CA buffer or `mbedtls_ssl_conf_ca_chain` call |

## 2. Phase 1 — audit

### 2a. Config options that affect RAM or code size
Every macro in this table was checked by grep in `ThirdParty/mbedtls-4.1.1` (4.1.1 headers, not 3.x documentation).

| Option (where) | Now | Effect | Recommendation |
|---|---|---|---|
| `MBEDTLS_SSL_IN_CONTENT_LEN` (tls) | 16384 | ~16.4 KB of pool per connection | **Keep.** Frappe Cloud's nginx does not negotiate max_fragment_length (no MFL in the SSL Labs data), so records can be 16 KB. |
| `MBEDTLS_SSL_OUT_CONTENT_LEN` (tls) | 2048 | ~2.1 KB of pool | **Change to 1024.** The request is ~350 B (headers + 90 B JSON). `tls_client_write` splits larger writes anyway. |
| `MBEDTLS_SSL_MAX_FRAGMENT_LENGTH` (tls) + `conf_max_frag_len(2048)` | on | small flash; the request is ignored by nginx | **Remove** together with the OUT change (MFL must be ≤ OUT, and it brings nothing with Frappe). |
| `MBEDTLS_SSL_VARIABLE_BUFFER_LENGTH` | off | shrinks the buffers *after* the handshake, to the negotiated MFL | **Keep off.** No MFL is negotiated, and the connection is closed after each POST, so the peak does not change. |
| `MBEDTLS_SSL_KEEP_PEER_CERTIFICATE` (tls, Debug only) | Debug: on | keeps a DER copy of the whole chain in the session (and in `s_session` between polls) | **Turn off in Debug too.** Release already has it off. Used only for the fingerprint log. |
| `MBEDTLS_SSL_SESSION_TICKETS` | on | flash ~1–2 KB, the ticket is kept in `s_session` | **Remove.** Frappe Cloud: `sessionTickets = 0` (not supported), `sessionResumption = 2` (session IDs work). Session-ID resumption needs no option. |
| `MBEDTLS_SSL_SERVER_NAME_INDICATION` | on | needed | **Keep** (design decision 3: Frappe Cloud is multi-tenant). |
| `MBEDTLS_SSL_EXTENDED_MASTER_SECRET` | on | small | **Keep** (security, RFC 7627). |
| `MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED` | on | needed | **Keep**: every Frappe Cloud cert seen so far is RSA. |
| `MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED` | on (since 89451d1) | ~1 KB flash | **Keep only as the one fallback**, and only together with finding F1 below. |
| `MBEDTLS_SSL_CIPHERSUITES` + `mbedtls_ssl_conf_ciphersuites` | ECDHE-ECDSA/RSA-AES128-GCM-SHA256 | — | **Keep.** Frappe offers ECDHE-RSA-AES128-GCM-SHA256. |
| Groups (`mbedtls_ssl_conf_groups`) | secp256r1 only | — | **Keep.** Frappe accepts secp256r1 (Java 8 / OpenSSL 1.0.2 simulations). x25519 would add flash for no RAM gain. |
| `MBEDTLS_X509_USE_C`, `MBEDTLS_X509_CRT_PARSE_C`, `MBEDTLS_PK_C`, `MBEDTLS_PK_PARSE_C`, `MBEDTLS_ASN1_PARSE_C` | on | needed | **Keep.** The server key for ServerKeyExchange is taken from the parsed leaf certificate (`mbedtls_ssl_parse_certificate`). |
| `MBEDTLS_X509_REMOVE_INFO` | on | saves flash | **Keep.** |
| `MBEDTLS_ASN1_WRITE_C` | on | ~0.5 KB flash | **Check in Phase 3** whether 4.1 still needs it (ECDSA DER conversion uses it). |
| PEM, PK write, X.509 write, FS_IO, SSL server, DTLS, PSK, TLS 1.3, renegotiation | off | — | Already removed. |
| `MBEDTLS_DEBUG_C`, `MBEDTLS_ERROR_C` | Debug only | Debug flash ~22 KB | **Keep** Debug-only. |
| `PSA_WANT_KEY_TYPE_RSA_KEY_PAIR_BASIC` | on | links the RSA private-key code (`mbedtls_rsa_private` 1 KB and others) | **Keep.** 4.1 requires it for ECDHE-RSA (`mbedtls_check_config.h:61`). Flash only, no RAM. |
| `MBEDTLS_PSA_STATIC_KEY_SLOTS`, `MBEDTLS_PSA_KEY_SLOT_COUNT 8`, `..._SLOT_BUFFER_SIZE 600` | 5,092 B static | 8 slots × ~636 B | **Measure the slots in use, then reduce to 5–6.** 600 B is required: the Frappe chain contains an RSA-4096 key (DER 526 B). |
| `MBEDTLS_MPI_MAX_SIZE` (default 1024) | default | a limit only, no static RAM | Keep. |
| `MBEDTLS_MPI_WINDOW_SIZE` (default 3, `bignum.h:63`) | default | heap during exp_mod | **No gain.** The client does only public-key RSA (e = 65537, window 1 anyway). |
| `MBEDTLS_ECP_WINDOW_SIZE`, `MBEDTLS_ECP_FIXED_POINT_OPTIM` | — | — | **Not applicable**: ECC runs on the p256-m driver, the built-in ECP module is not compiled. |
| `MBEDTLS_AES_ROM_TABLES`, `MBEDTLS_AES_FEWER_TABLES`; `MBEDTLS_GCM_LARGE_TABLE` off | on / off | AES tables in flash, not RAM | **Keep.** `MBEDTLS_BLOCK_CIPHER_NO_DECRYPT` exists, but GCM needs only encrypt; check in Phase 3 (flash only). |
| `MBEDTLS_SHA256_SMALLER` | on | flash | Keep. |
| `MBEDTLS_HAVE_TIME` / `MBEDTLS_HAVE_TIME_DATE` | on / off | — | Keep. Time is used only to age sessions; no wall clock (decision 4 already applied). |
| `MBEDTLS_MEMORY_BUFFER_ALLOC_C` + `MBEDTLS_PLATFORM_MEMORY` | on | static pool (`s_pool`, 40,960 B) | **Keep the strategy** (no FreeRTOS heap fragmentation), **resize** from the measured peak. |
| `MBEDTLS_MEMORY_DEBUG` | Debug only | pool statistics | Keep Debug-only. |

### 2b. Context lifetime

| Object | Allocated | Freed | Remarks |
|---|---|---|---|
| `s_conf` (`mbedtls_ssl_config`, 96 B static) | once, in `tls_platform_init()` | never | Correct: one config for the life of the device. |
| PSA core, CTR_DRBG, entropy (`global_data` 436 B + key slots 5,092 B, static) | once, in `psa_crypto_init()` | never | **One DRBG only**: there is no separate `mbedtls_ctr_drbg_context` or entropy context. |
| `s_ssl` (224 B static) + its buffers, handshake, transform (pool) | every POST, in `tls_client_connect()` | every POST, in `tls_client_close()` → `mbedtls_ssl_free()` | Correct. `mbedtls_ssl_free()` runs on every error path (`goto fail`). |
| Server certificate chain (pool) | during the handshake | Release: right after it is used. Debug: kept with the session until `mbedtls_ssl_free()`, and **copied into `s_session`** | The Debug copy also stays in `s_session` between polls (see KEEP_PEER_CERTIFICATE above). |
| `s_session` (132 B static + ticket/cert in the pool) | after each successful handshake | replaced at the next success; dropped after a failed handshake | Intended (resumption). |
| `netconn`, `netbuf` (lwIP pools) | per POST | in `tls_client_close()` on every path | No leak found. |

There are no duplicate contexts and no leaks on error paths. The Phase 2 instrumentation checks the leak question on hardware: the pool "used" value after close must be the same every poll.

### 2c. Connection pattern
- **A new TCP connection and TLS handshake for every POST** (`Connection: close`, every 10 s).
- The client tries to resume: it keeps the session and calls `mbedtls_ssl_set_session()`.
  - Frappe Cloud does not issue tickets, but it resumes by **session ID** (SSL Labs `sessionResumption = 2`), so the abbreviated handshake should work. **Not yet confirmed on the device.**
  - httpbin.org (the test server) never resumed (AWS load balancer).
- **RAM:** a resumed handshake still allocates the 16 KB input and 2 KB output buffers. It saves the certificate parsing and the ECDHE/RSA work, so the peak drops by only a few KB, but the handshake time drops a lot.
- **Keep-alive is not a RAM saving.** A persistent connection holds ~19 KB of buffers all the time instead of only during the POST. It saves time and traffic, not RAM.

### 2d. Robustness findings
| # | Finding | Severity |
|---|---|---|
| **F1** | **Under VERIFY_NONE the client still parses every certificate in the chain, and one unsupported algorithm anywhere aborts the handshake.** `ssl_parse_certificate_chain()` (ssl_tls.c:6949) tolerates only `MBEDTLS_ERR_X509_UNKNOWN_OID`. A SHA-384 signature gives `UNKNOWN_SIG_ALG` (x509.c:742, the OID table needs `PSA_WANT_ALG_SHA_384`, x509_oid.c:456). A P-384 key gives `PK_UNKNOWN_NAMED_CURVE` (pkparse.c:388). Both are fatal. **Effect: echo.free.beeceptor.com (commit 89451d1) will fail.** Its intermediate is signed ecdsa-with-SHA384 and its root has a P-384 key. The same applies to any Let's Encrypt **ECDSA** certificate: E-series intermediates are P-384, and their leaves are signed with SHA-384. Frappe Cloud's RSA chain is not affected. | **High** (compatibility) |
| F2 | `MM_TLS_TEST_FIXED_SEED = 1` (conf_https.h): every boot starts the RNG from the same compiled-in seed, so TLS keys are predictable. It must be 0 with a provisioned seed (`SEED` UART command) before shipping. | High (security; known, test builds only) |
| F3 | The verify mode is a literal at one call site (`tls_client.c`, `mbedtls_ssl_conf_authmode(..., MBEDTLS_SSL_VERIFY_NONE)`), not a project macro (design decision 1). | Low |
| F4 | `tls_client_write()` / `tls_client_read()` loop on `WANT_READ/WANT_WRITE` without a bound. With these blocking BIO callbacks those codes never occur, but there is no guard. | Low |
| F5 | Timeouts: reads are bounded (5 s per record); connect, DNS and write are bounded only by lwIP retransmission limits (tens of seconds to minutes). There is no backoff after failures (a retry every 10 s). | Low |
| F6 | The HTTP reader does not decode `Transfer-Encoding: chunked` (Frappe and beeceptor use it), so the chunk sizes appear in the printed body. Harmless for the current print, but a problem as soon as the reply is parsed. | Medium (functional) |
| F7 | Temporary diagnostics are still in Debug builds: `tls_diag.c` + `--wrap` flags, and `psa_selftest()` at boot. The watchdog is disabled in `main()`. | Low |
| F8 | The return codes of `mbedtls_ssl_close_notify()` and `mbedtls_ssl_set_session()` are deliberately ignored (a best-effort alert, and a fallback to a full handshake). OK. | — |

### 2e. What VERIFY_NONE removed, and what it saves (design decision 5)
VERIFY_NONE was applied when the client was designed on MM-01. **Nothing CA-related exists to remove in this repo:**
- no CA certificate in flash and no CA chain or CA buffers;
- no `mbedtls_ssl_conf_ca_chain` call;
- `MBEDTLS_HAVE_TIME_DATE` is off, and there is no SNTP or RTC dependency in the TLS path (`_gettimeofday` returns uptime, used only to age sessions).

There is no measured "before" figure, because a VERIFY_REQUIRED build was never made here. The saving below is therefore an **estimate**:

| Item a VERIFY_REQUIRED build would need | Flash | RAM |
|---|---|---|
| Root CA in flash (ISRG Root X1, RSA-4096) | ~1.4 KB | — |
| Parsed CA certificate in the pool | — | ~1.5–2 KB during the handshake |
| RSA-4096 signature checks (Root YR → YR2) and RSA-2048 (YR2 → leaf) | already linked | ~3–5 KB extra pool peak (bignum temporaries) |
| Wall-clock time (SNTP client, `MBEDTLS_HAVE_TIME_DATE`) | ~3–5 KB | ~1 KB (UDP PCB, buffers) |

**Code still linked although unreachable under VERIFY_NONE:** `x509_crt_verify_restartable_ca_cb` (1,024 B), `mbedtls_ssl_verify_certificate` (324 B) and helpers, about 2 KB of flash in total, with no RAM cost. 4.1 has no option to drop it; only a source patch could.

## 3. Phase 2 — measurement

### 3a. Instrumentation added (build flag `MM_MEM_STATS=1`, default 0)
- `tls_client.c`: `tls_measure_print()`. The pool peak is reset at each connect (`mbedtls_memory_buffer_alloc_max_reset`), and one line is printed after the handshake and one after close:
  ```
  TLSMEM after handshake: pool used U peak P of 40960, task stack unused words W, suite <name>, leaf key RSA 2048 bits, cert DER N B
  TLSMEM after close: pool used U peak P of 40960, task stack unused words W
  ```
  - "after handshake" peak = the handshake peak.
  - "after close" peak = the peak of the whole connection.
  - "after close" used must be constant across polls (leak check).
  - Pool numbers need the Debug library (`MBEDTLS_MEMORY_DEBUG`). Release prints the stack and suite only.
- `https_client.c` (already present): FreeRTOS heap free, newlib heap top, stack high-water mark.
- `tools/mem/map_breakdown.py`: flash/RAM per module from the map file (totals match `arm-none-eabi-size`).
- `tools/tls_test/probe_server.sh <host>`: server characterisation with the device's exact offer, including a chain-algorithm check for F1 and **an interception warning**.

The default build is unchanged (Debug 195,540 B flash, same as before). Both `MM_MEM_STATS=1` builds compile and link without warnings in `tls_client.c` (Debug 196,252 B / Release 155,908 B).

**To measure on hardware:**
1. Add `MM_MEM_STATS=1` to the Debug configuration symbols.
2. Set `HTTPS_SERVER_ENDPOINT` to a real Frappe site, then rebuild, flash, and log about 10 polls.

### 3b. Real server (Frappe Cloud)
**This PC's results with openssl are not valid.** Avast Web/Mail Shield intercepts TLS: the issuer is `Avast Web/Mail Shield Root`, and the answer can differ by offer. The data below comes from the **SSL Labs API** for `www.frappe.cloud` (13.200.157.65, the `*.frappe.cloud` front end; a random `*.frappe.cloud` name resolves to the same address).

| Property | Frappe Cloud (`*.frappe.cloud`) | Device needs |
|---|---|---|
| TLS 1.2 suites | ECDHE-RSA-AES128/256-GCM, ECDHE-RSA-CHACHA20, DHE-RSA-AES-GCM; no server preference | ECDHE-RSA-AES128-GCM-SHA256 ✅ |
| Groups | x25519, secp256r1, x448, secp521r1, secp384r1 (server preference) | secp256r1 ✅ |
| Leaf | `*.frappe.cloud`, **RSA 2048**, SHA256withRSA, Let's Encrypt **YR2** | RSA ✅ |
| Chain sent (3) | leaf → YR2 (RSA 2048, SHA256withRSA) → Root YR cross-signed (RSA **4096**, SHA256withRSA) | all RSA/SHA-256, so F1 does not apply ✅ |
| Session tickets / resumption | tickets **not** supported; **session-ID resumption works** | tickets option is unnecessary |
| MFL | not negotiated (nginx) | IN buffer must stay 16 KB |
| SNI required | no (the default cert is the `*.frappe.cloud` wildcard) | SNI still needed for custom domains |

Not yet checked:
- **A custom-domain site.** Its certificate is issued per domain; if it is Let's Encrypt **ECDSA**, F1 applies.
- **A customer site behind a different Frappe Cloud region.**

Run on a PC without HTTPS interception (or with Avast HTTPS scanning turned off):
```
cd tools/tls_test
./probe_server.sh <site>.frappe.cloud
./probe_server.sh <custom.domain>
```
Or the plain commands:
```
openssl s_client -connect <site>:443 -servername <site> -tls1_2 -showcerts </dev/null
openssl s_client -connect <site>:443 -servername <site> -tls1_2 \
  -cipher ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256 -curves prime256v1 \
  -sigalgs "ECDSA+SHA256:RSA+SHA256" -sess_out s.pem </dev/null
openssl s_client -connect <site>:443 -servername <site> -tls1_2 -sess_in s.pem </dev/null   # "Reused," = resumption
```
In the output, read:
- `Cipher is`, `Server Temp Key` (curve), `Peer signature type` (ServerKeyExchange signature and hash);
- for every certificate: `Public Key Algorithm` / size, and `Signature Algorithm`;
- `issuer=`: it must **not** be an antivirus.

### 3c. Baseline

| Metric | Debug | Release | Source |
|---|---|---|---|
| Flash total (text + data) | 195,540 B | 155,428 B | measured, `arm-none-eabi-size` |
| of which Mbed TLS + crypto | 90,899 B | 66,333 B | measured, map file |
| of which TLS/HTTPS app code | 5,975 B | 4,187 B | measured, map file |
| Static RAM total (data + bss, incl. the 12,288 B main stack) | 118,872 B | 118,832 B | measured |
| of which TLS static RAM | 48,644 B | 48,652 B | measured (below; `s_session` is 124 B in Debug) |
| HTTPS task stack (from the FreeRTOS heap) | 8,192 B allocated | 8,192 B | config |
| HTTPS task stack, peak used | 2,284 B (571 words; 1,477 unused) | not measured | hardware, httpbin, Debug log level 1 |
| TLS pool peak (handshake) | 32,788 B of 40,960 | not measurable (no MEMORY_DEBUG) | hardware, httpbin RSA chain, Debug. Logged at a handshake failure in the key exchange, so it is close to the full-handshake peak. **Frappe: to measure with 3a.** |
| Pool held between polls | 104 B (boot) / up to 27 KB at a failure | — | hardware, Debug |
| Full handshake time | 1,690 ms | — | hardware, httpbin |

TLS static RAM in detail (Release):

| Item | Bytes |
|---|---|
| `s_pool` (Mbed TLS heap) | 40,960 |
| PSA key slots (8 × 600 B + headers) | 5,092 |
| PSA core / DRBG state | 436 |
| `s_ssl` 224 + `s_conf` 96 + `s_session` 132 + `s_io` 16 | 468 |
| HTTP buffers (`s_http_buf` 1,024, `s_json` 160, `chunk` 512) | 1,696 |
| **Total** | **48,652** |

Biggest flash users: PSA core 12.9 KB, TLS 12.5 KB, bignum/RSA 11.6 KB, AES/GCM 7.8 KB, X.509 7.0 KB, p256-m 4.0 KB, PK 3.5 KB (Release).

## 4. Proposed changes (Phase 3), ranked by RAM saved vs risk

| # | Change | RAM saved (estimate) | Risk | Library rebuild |
|---|---|---|---|---|
| 1 | **Right-size the TLS pool** to the measured Frappe peak + 15 % (measure first with 3a) | **~6–10 KB** static | Low. An allocation failure is a clean handshake error and is visible in the log. | no |
| 2 | **HTTPS task stack 2048 → 1024 words** (measured peak 571 words). Optionally shrink `configTOTAL_HEAP_SIZE` by the same amount. | **4 KB** | Low. The stack-overflow hook is on (`configCHECK_FOR_STACK_OVERFLOW 2`). Re-measure with the Frappe RSA chain first. | no |
| 3 | **F1: parse only the leaf certificate under VERIFY_NONE.** A guarded `AVON PATCH` in `ssl_parse_certificate_chain()`: when authmode is NONE, skip (do not parse) the certificates after the first one. | ~2–4 KB pool peak with the Frappe chain (RSA-2048 + RSA-4096 intermediates no longer parsed). **Fixes ECDSA chains (beeceptor, LE E-series).** | Medium: a vendored-source patch, the second one. It must be re-applied on any Mbed TLS update; it is documented in the README. | yes |
| 3b | If a custom domain uses an LE ECDSA leaf: also enable `PSA_WANT_ALG_SHA_384` (leaf signed ecdsa-with-SHA384) | — (+~3 KB flash) | Low | yes |
| 4 | `MBEDTLS_SSL_KEEP_PEER_CERTIFICATE` off in Debug (drop the fingerprint log) | Debug only: ~4–5 KB pool peak and the between-poll copy. Release: 0. | Low. It makes the Debug measurements match Release. | yes |
| 5 | `MBEDTLS_SSL_OUT_CONTENT_LEN` 2048 → 1024; remove the MFL option and its request | ~1 KB pool | Low (the request is ~350 B; check the longest token/endpoint) | yes |
| 6 | PSA key slots 8 → 5 or 6 (count the slots in use during a Frappe handshake first) | ~1.3–1.9 KB static | Medium: too few slots gives a handshake error | yes |
| 7 | Session tickets off (Frappe uses session IDs) | ~0.2 KB pool, ~1–2 KB flash | Low: session-ID resumption keeps working | yes |
| 8 | F3: one project macro `MM_TLS_AUTHMODE` in `conf_https.h` (VERIFY_NONE now, VERIFY_REQUIRED later) | 0 | None | no |
| 9 | F7: remove the temporary diagnostics (`tls_diag.c`, `--wrap`, boot self-test) | 0 RAM, ~1 KB Debug flash | None | no |
| 10 | F6: chunked-transfer decoding in `http_read_body` | 0 | Low | no |

**Total if 1–7 are all done (estimate):**
- Release: about **12–17 KB less static RAM**, and the pool peak drops by a further 3–5 KB, which item 1 then turns into static savings.
- Debug: more than Release, because of item 4.

All of 3–7 change the library, so they would go into **one** library rebuild (about 1 hour), committed one topic per commit as requested.

**Not recommended (no gain or unsafe):**
- `MBEDTLS_SSL_IN_CONTENT_LEN` < 16384 (nginx, no MFL);
- `MBEDTLS_SSL_VARIABLE_BUFFER_LENGTH`;
- `MBEDTLS_MPI_WINDOW_SIZE` (e = 65537);
- ECP window / fixed-point options (p256-m driver);
- keep-alive as a RAM measure.

Hardware acceleration was not investigated.

## 5. Needed from you before Phase 3
1. Approval of the change list (all of it, or which numbers).
2. One or two real customer hostnames: a `*.frappe.cloud` site and a custom domain, for `probe_server.sh` and for the hardware measurement.
3. A UART log of about 10 polls with `MM_MEM_STATS=1` against a Frappe site. This gives the real pool and stack peaks used to size items 1 and 2.
