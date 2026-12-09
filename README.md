# All NRO Store (v4.0.2)

All NRO Store is a homebrew store app for **Nintendo Switch 2 + kaiHEN**.

It reads the catalog from [theeteempire/sw2store-catalog](https://github.com/theeteempire/sw2store-catalog), shows install/update status, and verifies SHA-256 before installing `.nro` packages.

## Features

- Catalog sync from `sw2store-catalog` (manual sync + automatic background sync every hour).
- Install / update / delete homebrew packages from trusted catalog entries.`n- Suggest and add catalog repositories from sw2store-catalog discovery.
- SHA-256 verification before install.
- Local catalog fallback when network is unavailable.

## Catalog

Default catalog:

```text
https://raw.githubusercontent.com/theeteempire/sw2store-catalog/refs/heads/main/catalog.json
```

Catalog source and rules live in [sw2store-catalog](https://github.com/theeteempire/sw2store-catalog).

## Build

Requires devkitPro / Switch 2 homebrew toolchain.

```sh
export DEVKITPRO=/opt/devkitpro
make -j4
```

## License

See [LICENSE](LICENSE).

