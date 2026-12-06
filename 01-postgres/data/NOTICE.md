# Sample CSV and Parquet files: sources and licences

Copied unmodified from the projects below, pinned to the commit shown, and
redistributed under each project's licence (full texts in `licenses/`). The
SAS files have their own list in `sas7bdat/NOTICE.md`.

| Project | Licence | Licence text |
|---|---|---|
| allisonhorst/palmerpenguins | CC0-1.0 | `licenses/allisonhorst_palmerpenguins.txt` |
| apache/parquet-testing | Apache-2.0 (no NOTICE file upstream) | `licenses/apache_parquet-testing.txt` |
| duckdb/duckdb | MIT | `licenses/duckdb_duckdb.txt` |

## Files

| File | Source | Commit | Path | SHA-256 |
|---|---|---|---|---|
| `parquet/alltypes_plain.parquet` | apache/parquet-testing | `c2530e407a50` | `data/alltypes_plain.parquet` | `12a618d20a59ee0967fef45e7ec1ff6d451e724838edc1bbeac780ca15e8fcc4` |
| `parquet/alltypes_plain.snappy.parquet` | apache/parquet-testing | `c2530e407a50` | `data/alltypes_plain.snappy.parquet` | `9f8c5d74012498235eea4431035484dc61a76f8ad2b2b9cb5ac6972db43de591` |
| `parquet/alltypes_tiny_pages.parquet` | apache/parquet-testing | `c2530e407a50` | `data/alltypes_tiny_pages.parquet` | `f7a7678a53bfdb434d9a51f7f42a71365eae807b3f8e16bfcad67cd623748228` |
| `parquet/binary.parquet` | apache/parquet-testing | `c2530e407a50` | `data/binary.parquet` | `b48b756e48a13f58e1234a8588c507a06a7a9bcdfb63994c86fe19d22864be8b` |
| `parquet/datapage_v1-uncompressed-checksum.parquet` | apache/parquet-testing | `c2530e407a50` | `data/datapage_v1-uncompressed-checksum.parquet` | `b1d664eaba82d89b4107a2dc2b953ec33566b3bb4f902b79ed6ced7b9fff5664` |
| `parquet/delta_binary_packed.parquet` | apache/parquet-testing | `c2530e407a50` | `data/delta_binary_packed.parquet` | `d1c2173fe97255959e3d087b3fa5b7b5c27b2aac135337b2896772d7bbdc31b4` |
| `parquet/delta_byte_array.parquet` | apache/parquet-testing | `c2530e407a50` | `data/delta_byte_array.parquet` | `a400b789aef5cde88551f25cdd9bba8f0ff0fe01c48ddc5303c26edf119ee279` |
| `parquet/lineitem-top10000.gzip.parquet` | duckdb/duckdb | `c3285b74725a` | `data/parquet-testing/lineitem-top10000.gzip.parquet` | `b90d102aa05c4cde2609a1fef70153b12b2d86f2590922bc6734352d460fa573` |
| `parquet/lz4_raw_compressed_larger.parquet` | apache/parquet-testing | `c2530e407a50` | `data/lz4_raw_compressed_larger.parquet` | `2c65cd301a9d8b4b4ff408089113ed5a91a99aaeb70ecf587018f3c4f6c1d01e` |
| `parquet/nested_structs.rust.parquet` | apache/parquet-testing | `c2530e407a50` | `data/nested_structs.rust.parquet` | `48427178bfef9e6edd9018f2ef7b084077c00057234a780271a8220ca53b33da` |
| `parquet/nonnullable.impala.parquet` | apache/parquet-testing | `c2530e407a50` | `data/nonnullable.impala.parquet` | `e7927cde24c083e42a3d4b37ac962d34381f71c2d252169b627dd8459a5880e3` |
| `parquet/nullable.impala.parquet` | apache/parquet-testing | `c2530e407a50` | `data/nullable.impala.parquet` | `de9102a599d852be3af1d2af5d3498d8e019c329096a6f2d260f55ae2d6ed0ae` |
| `csv/penguins.csv` | allisonhorst/palmerpenguins | `8957207b78d6` | `inst/extdata/penguins.csv` | `f204db2c753b0937caac3cb35258562c14f073e4bbc76be24b4c51ce22767a93` |
| `csv/penguins_raw.csv` | allisonhorst/palmerpenguins | `8957207b78d6` | `inst/extdata/penguins_raw.csv` | `144f623143c9360fd77322a4f86acb06dc198814dbd2669724c63e6457b907bd` |
