# shared/sdk: the SDK table row format

`nx_sdk_row.h` is the row every -host library uses for the SDK API functions it implements (design
research sdk-hle-design-20261119, sections 2.2-2.5; sys-host CONTRACTS 4.9). One row per implemented function, written by
hand beside the implementation: never an extracted or generated list, never an address.

Modules keep their own copies under `include/` (`COPIES.tsv`; `tools/sync_shared.sh` writes and checks them, as for
shared/settings). A module's `tools/vendored.sha256` is updated in the same commit as its copy.
