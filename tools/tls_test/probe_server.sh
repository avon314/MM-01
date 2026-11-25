#!/bin/bash
# Characterise a TLS server for the TFW1/MM-01 client (docs/TLS_RAM_Audit.md, Phase 2).
# Run from Git Bash:   ./probe_server.sh <host> [port]
#
# IMPORTANT: an antivirus that scans HTTPS (e.g. Avast Web/Mail Shield) answers in place of
# the server, for some offers only. Every result marked "INTERCEPTED" describes the
# antivirus, not the server: disable HTTPS scanning or run on another machine.
set -u
H="${1:?usage: $0 <host> [port]}"; P="${2:-443}"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
DEV=(-cipher ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256 -curves prime256v1
     -sigalgs "ECDSA+SHA256:RSA+SHA256")   # no max_fragment_length since 2026-11-19
sc() { echo | timeout 20 openssl s_client -connect "$H:$P" -servername "$H" -tls1_2 "$@" 2>&1; }
mitm() { grep -qiE "avast|kaspersky|eset|bitdefender|fortinet|zscaler|for SSL/TLS scanning" "$1" &&
         echo "  !!! INTERCEPTED on this PC: $(grep -m1 -iE '^ *i:.*(avast|scanning|kaspersky|eset)' "$1")"; }

echo "=== 1. The device's exact offer (both suites, P-256 only, SHA-256 signatures, no MFL)"
sc "${DEV[@]}" -showcerts -sess_out "$T/sess.pem" > "$T/dev.txt"
grep -E "Cipher is|Server Temp Key|Peer signature type|Max Fragment Length|handshake has read|alert" "$T/dev.txt" \
  || echo "  (no output: handshake failed - the device would fail too)"
mitm "$T/dev.txt"

echo; echo "=== 2. Certificate chain sent for that offer"
echo "    The device parses EVERY certificate: each key must be RSA or EC P-256 and each"
echo "    signature RSA/ECDSA with SHA-256, or the handshake fails (see the audit, finding F1)."
awk -v d="$T" '/BEGIN CERT/{n++; f=d "/c" n ".pem"} f{print > f} /END CERT/{f=""}' "$T/dev.txt"
for f in "$T"/c*.pem; do
  [ -f "$f" ] || continue
  der=$(openssl x509 -in "$f" -outform der | wc -c)
  openssl x509 -in "$f" -noout -text > "$T/t.txt"
  printf -- "- %s\n    key: %s, %s   signed: %s   DER: %s B\n" \
    "$(openssl x509 -in "$f" -noout -subject)" \
    "$(grep -m1 'Public Key Algorithm' "$T/t.txt" | sed 's/.*: //')" \
    "$(grep -m1 -E 'NIST CURVE|Public-Key' "$T/t.txt" | sed 's/^ *//')" \
    "$(grep -m1 'Signature Algorithm' "$T/t.txt" | sed 's/.*: //')" "$der"
done

echo; echo "=== 3. Session resumption with the saved session (Reused = works)"
if [ -s "$T/sess.pem" ]; then sc "${DEV[@]}" -sess_in "$T/sess.pem" | grep -E "^(New|Reused),"; else echo "  (no session)"; fi

echo; echo "=== 4. Server's own preference (any TLS 1.2 suite)"
sc > "$T/any.txt"; grep -E "Cipher is|Server Temp Key|Peer signature type" "$T/any.txt"; mitm "$T/any.txt"

echo; echo "=== 5. Without SNI (which certificate does the server pick?)"
echo | timeout 20 openssl s_client -connect "$H:$P" -noservername -tls1_2 2>/dev/null | grep -m1 -E "^ *0 s:"
