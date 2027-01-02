# Example firmware public CA bundle

For a private-CA Gateway, including trust rotation and saved-endpoint recovery
limits, see [Private-CA Gateways and endpoint changes](../docs/private-ca-gateways.md).

The maintained board examples select `public-roots.pem` through ESP-IDF's existing
custom certificate bundle support. ESP-IDF still generates the compact bundle and
owns TLS verification. The component's `tls_cert_pem`, `use_cert_bundle`, and
caller-selected SDK bundle settings are unchanged.

The 146 public roots match the FULL bundle in ESP-IDF v5.5.7
(`90072eb93770b5edeea9fe97456a240fc71645fd`). The generator also accepts the
previous Tab5 SDK (`362a1776ec212788fda95f75b733bfdde3a0c394`).

| Input | SHA256 |
| --- | --- |
| v5.5.7 `cacrt_all.pem` | `909257516c3e376619363d830c41a72ae16469762c76f02fa26df38aa797a32d` |
| Previous Tab5 `cacrt_all.pem` | `50a6277ec69113f00c5fd45f09e8b97a4b3e32daa35d3a95ab30137a55386cef` |
| `cacrt_local.pem` | `98154a7a09134484dc889e725b95a030d423b7b09cb0b3d219ac3fcc8e07f29e` |

For older SDK inputs, the generator excludes AAA and G3 following
[Debian DSA-6572-1](https://lists.debian.org/debian-security-announce/2026/msg00487.html)
and C1 and C3 following [ESP-IDF's move to the deprecated bundle](https://github.com/espressif/esp-idf/commit/23a8b4396557938d3ee05e93881305d7993a3e75).

| Root | Certificate SHA256 |
| --- | --- |
| AAA Certificate Services | `d7a7a0fb5d7e2731d771e9484ebcdef71d5f0c3e0a2948782bc83ee0ea699ef4` |
| emSign ECC Root CA - G3 | `86a1ecba089c4a8d3bbe2734c612ba341d813e043cf9e8a862cd5c57a36bbe6b` |
| emSign Root CA - C1 | `125609aa301da0a249b97a8239cb6a34216f44dcac9f3954b14292f2e8c8608f` |
| emSign ECC Root CA - C3 | `bc4d809b15189d78db3e1d8cf4f9726a795da1643ca5f1358e1ddb0edc0d7eb3` |

The remaining certificates retain their DER, PEM bytes and ordering. Endpoints
relying exclusively on an excluded root lose trust after a firmware upgrade.
The generated `public-roots.pem` has SHA-256
`393c047b9875f07130e62485d5ea72808f58b0dc4d42fc31136f3b5bfb655242`.
The data retains its upstream Mozilla/curl
provenance; Mozilla's source root-store data is distributed under
[MPL 2.0](https://www.mozilla.org/MPL/2.0/).

Regenerate after reviewing the selected SDK's public root changes:

```sh
python3 scripts/update_certificate_bundle.py --idf-path "$IDF_PATH" --output certificates/public-roots.pem
```

The script only derives PEM data; ESP-IDF's `gen_crt_bundle.py` performs the normal
firmware bundle generation during the build. It does not download data or change
the SDK. Do not add deprecated roots back through the SDK default bundle.

Existing `sdkconfig` files take precedence over `sdkconfig.defaults`. For an
existing example checkout, select `MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_NONE`, enable
`MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE`, and set its path to
`../../certificates/public-roots.pem`, then rebuild and upgrade the device.
New example configurations use those settings by default.

External component consumers must update their own selected CA data or SDK; this
example configuration does not change their FULL, COMMON, custom or explicit PEM
trust. In particular, do not replace a COMMON subset with this FULL-derived file.
Keep private roots through `tls_cert_pem` where appropriate. If an application
needs public and private roots in its custom bundle, concatenate this public PEM
with its existing private roots and select the combined file using the SDK's
existing custom bundle path. An explicitly restored removed root changes the
application's trust policy and can restore affected certificate paths.
