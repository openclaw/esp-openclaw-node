# ESP-IDF source requirements

## Native Security2 setup

The Watch and M5Dial require clean ESP-IDF v5.5.7 at
[90072eb9](https://github.com/espressif/esp-idf/tree/90072eb93770b5edeea9fe97456a240fc71645fd).
The SDK generates exactly the requested number of salt bytes and retries a
draw that starts with zero. Use a fresh SDK checkout if a previous build
applied the v5.5.6 patch. Configuration and firmware packaging verify the
SDK revision and source hash without editing the checkout.

Run these checks from the repository root with the SDK selected.

```sh
python3 scripts/idf_srp_salt.py --idf-path "$IDF_PATH" --verify-only
python3 -m unittest discover -s scripts/tests -p test_idf_srp_salt.py -v
python3 scripts/tests/run_idf_srp_host_tests.py --idf-path "$IDF_PATH"
```

The host regression uses the SDK's SRP and MPI sources with its mbedTLS
submodule (`63df813d34273dbc53d61fd13d47d1c97efdfc6f`). It checks full-width
output, retry after each possible leading-zero prefix, and allocation cleanup
under ASan and UBSan. For a separate source cache, pass `--mbedtls-path` to
the host runner. BLE exchange still requires physical qualification.

## Tab5

The [Tab5 diagnostic build](../../examples/m5stack-tab5-room-node/README.md#nvs-diagnostic-build)
uses the same SDK commit in an isolated checkout. Only the NVS diagnostic
patch changes SDK source. Keep the flash and CSI drivers unmodified.
