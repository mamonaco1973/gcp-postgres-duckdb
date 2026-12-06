# sas_fdw test files: sources and licences

The files in `sas7bdat/` and the pandas files in `xpt/` are copied
unmodified from the open-source projects below, pinned to the commit shown,
and redistributed under each project's licence (full texts in `licenses/`).
They exercise sas_fdw's edge cases (encodings, compression, date formats,
missing values, broken files) for `make installcheck`; most hold only a few
rows. The lab's sample library is generated at boot instead (see
`01-postgres/scripts/make_library.sh`).

| Project | Licence | Licence text |
|---|---|---|
| pandas-dev/pandas | BSD-3-Clause | `licenses/pandas-dev_pandas.txt` |
| WizardMac/ReadStat | MIT | `licenses/WizardMac_ReadStat.txt` |
| tidyverse/haven | MIT | `licenses/tidyverse_haven.txt` |
| Roche/pyreadstat | Apache-2.0 (no NOTICE file upstream) | `licenses/Roche_pyreadstat.txt` |
| epam/parso | Apache-2.0 (no NOTICE file upstream) | `licenses/epam_parso.txt` |

Checked 2026-12-06 with ReadStat built from the pinned `dev` commit below:
38 of 40 files read. Expected failures: `corrupt.sas7bdat` (deliberately
corrupt) and `zero_variables.sas7bdat` (a dataset with no columns, which
ReadStat rejects). The four `compression_type_*` files need ReadStat `dev`
(moved-row support, 2026-08-12); the 1.1.8 release in Ubuntu fails on them.

## Files: sas7bdat/

| File | Source | Commit | Path | SHA-256 |
|---|---|---|---|---|
| `charset_lat1.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/sas7bdat/charset_lat1.sas7bdat` | `a68a706086c666aff6b7867a48196c2f479df0d429a6894e46dd75977e9fbee5` |
| `charset_sjis.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/sas7bdat/charset_sjis.sas7bdat` | `1e865e1261cc797ceeccee17f64b7e28e3fcb032ebc9c9aa704985ca9f510fb6` |
| `charset_utf8.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/sas7bdat/charset_utf8.sas7bdat` | `9b06cda12c67fad14112ce68ff999a2d7a0f1899f706ca16ab35763cb024ca0f` |
| `charset_wcyr.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/sas7bdat/charset_wcyr.sas7bdat` | `c92df28691b979fcbcca196353217e48e7fa79098526f9f5445ff24ecde6767d` |
| `charset_wlt1.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/sas7bdat/charset_wlt1.sas7bdat` | `044b4aeef3e7a08a05e46f6dcb7aa3754577b02975cbb6651cb8f3f3ba104d30` |
| `compression_type_0x02.sas7bdat` | WizardMac/ReadStat | `0fc1b47a6728` | `resources/compression_type_0x02.sas7bdat` | `b1e5031db1f7a68c5ff09f0349e16b5a095b7e3fa971a0c57112dc96584e2a94` |
| `compression_type_0x06.sas7bdat` | WizardMac/ReadStat | `0fc1b47a6728` | `resources/compression_type_0x06.sas7bdat` | `334896e55bed18a2bc483e2a3e864c14b114fee6e41430031086e5b71706b9a8` |
| `compression_type_0x09.sas7bdat` | WizardMac/ReadStat | `0fc1b47a6728` | `resources/compression_type_0x09.sas7bdat` | `514dfeb45cc7ec33c284637fb731a05b1d14ea4818d7f699119e3a6a9c9993ff` |
| `compression_type_0x0d.sas7bdat` | WizardMac/ReadStat | `0fc1b47a6728` | `resources/compression_type_0x0d.sas7bdat` | `1058fb5f6291ff6db698731734f8e437a06c229769af8ad478f1eff1630999c0` |
| `corrupt.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/corrupt.sas7bdat` | `7c0b554e98ff9a7fca12a04af1d127f22f339ab8af5b24020889e9010243464a` |
| `date_format_date.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/dates/sas7bdat/date_format_date.sas7bdat` | `b236e0008ab72cb9c46177bdc43cfa949a275db80fb6761f2ebe4d50125ef7e8` |
| `date_format_datetime.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/dates/sas7bdat/date_format_datetime.sas7bdat` | `28e5f7fb1bb1c8e6fee9803a2ec814b359b997da04f4f66299e39907ce624942` |
| `date_format_e8601da.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/dates/sas7bdat/date_format_e8601da.sas7bdat` | `edca4a953f3ca9ea003384aeb9f1a66434ed06b3d9c226f1197c3b10cba1fcff` |
| `date_format_mmddyy.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/dates/sas7bdat/date_format_mmddyy.sas7bdat` | `d89fa2f18d07f43878ccedafe216ad08be52435ac9adac294c93ecfb09bd8c59` |
| `date_format_time.sas7bdat` | epam/parso | `3c514e66264f` | `src/test/resources/dates/sas7bdat/date_format_time.sas7bdat` | `ee6d23c9459a105851f564cebd7ca79ed808e59ceb73186c627d35c25c4fe906` |
| `dates_null.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/dates_null.sas7bdat` | `c54ec8920241b21eb98343fc407c0e3566626ad1f6d700274ec56c7dcac1dba4` |
| `iris.sas7bdat` | tidyverse/haven | `49ac55952057` | `inst/examples/iris.sas7bdat` | `b25ae02490f8f8e384e4dab3011e26fc8d26b7f28da113d269153faa16e65dcf` |
| `many_columns.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/many_columns.sas7bdat` | `6b75206284de1ae57308db550bfab182d9799a7d7eb61a3cdc3c52432b0e892d` |
| `max_sas_date.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/max_sas_date.sas7bdat` | `3af6fed1223b7f871c7e2eff8db19d21f288ed0c7592100843ab77b12eef80b9` |
| `missing_test.sas7bdat` | Roche/pyreadstat | `59583c8441d1` | `test_data/missing_data/missing_test.sas7bdat` | `620f8eac41710b7ea4293a5ab4a0fb8d1fbc886fa5fa2d0d2165f45a7a10865c` |
| `sample.sas7bdat` | Roche/pyreadstat | `59583c8441d1` | `test_data/basic/sample.sas7bdat` | `007425379a0504f5c54a7c0bb8f9776670a2456d3692f37907d38e080ac4b07b` |
| `tagged-na.sas7bdat` | tidyverse/haven | `49ac55952057` | `tests/testthat/sas/tagged-na.sas7bdat` | `9867b33887a2636fa352c8c8a8f7c275c362ee39ee1509873446bf26707a75e9` |
| `test10.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test10.sas7bdat` | `e836e92da8533c04edd0b4b512f317b66342c468f21ab9745c3c3decfd7e6005` |
| `test11.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test11.sas7bdat` | `ea29ef7f9781f686bad8a332fef23df2e84d439866aa828aa07d741ed6557333` |
| `test12.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test12.sas7bdat` | `49ce62c331d1f134b77e68fa1b9c48ee5f706627eb2b0a37700a02ddc3b3214e` |
| `test13.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test13.sas7bdat` | `2b870a4734544093cd8bc7d895c722a27e5a0d819f6ce5ccfd442a50e46c5d49` |
| `test14.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test14.sas7bdat` | `439dd550ab32e6202f6865ba4e645552ee79d220bd090b88f11cae7b9b6e0921` |
| `test15.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test15.sas7bdat` | `3be2291fd311b1383516e54509cb68feeff82bdbe7ed95ba5e7781ae591d33f3` |
| `test16.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test16.sas7bdat` | `b7a81b245e400023c777fc524ba1a7c8a43b086f8c3d9a414eb42072b49e2de5` |
| `test1.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test1.sas7bdat` | `a9b3a0cfccb6fcce9d3797f95fc56f865c0aab8cb0d928efe08b5a3124a1cddc` |
| `test2.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test2.sas7bdat` | `51fa881137b3b18d3c7264d45b320a7aa51a362a45a2f1b3dfb6cf29fb417598` |
| `test3.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test3.sas7bdat` | `d9a5fa4d10553be26c384b7e8108813e24668f595f7d323a0a9fe945a75eb331` |
| `test4.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test4.sas7bdat` | `54bdcb3249c90f2cc55f9cb443061f19b474476d0823282b38729f574d118d68` |
| `test5.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test5.sas7bdat` | `7b203f28565259b7d3502568c610b4cde63fe12ee68829d8bc7369aaaba5fa28` |
| `test6.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test6.sas7bdat` | `bd2af1bde3211455d9f70c4ed21000312a9d338a05850ff414d23212bb95b0be` |
| `test7.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test7.sas7bdat` | `14580b77cd07bf882b84baa26a1d27975a1c683cbda4b5aa4a4c2b7fba274f1a` |
| `test8.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test8.sas7bdat` | `202f99efd6641cdf80a6ff746381dcc67cb060a16b713c559ac96f663e11bbf3` |
| `test9.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/test9.sas7bdat` | `7698d8c19171e76ef2d615e2e6b86b800317e785553ef551e5f07d9dd6053784` |
| `zero_rows.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/zero_rows.sas7bdat` | `eda97a8a78d8ee9bc89a022b02ae8ef32a7608c4ae3e91a686b21d8c59a0f614` |
| `zero_variables.sas7bdat` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/zero_variables.sas7bdat` | `6e455e9ab8f75f2418290e0f563ab8395785747060cc0f601d141c10b0f0ac3b` |

## Files: xpt/

| File | Source | Commit | Path | SHA-256 |
|---|---|---|---|---|
| `DRXFCD_G.xpt` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/DRXFCD_G.xpt` | `85baa08f9048e6fe37132268239ea00e13d409f4b187a783d821b3c9b7e4ba79` |
| `SSHSV1_A.xpt` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/SSHSV1_A.xpt` | `93c162e6cc0df62ef5791bf6581fcf0b4c635eee0a18d112c2b5b5f95a6e17c6` |
| `paxraw_d_short.xpt` | pandas-dev/pandas | `2bc7fa0b6e96` | `pandas/tests/io/sas/data/paxraw_d_short.xpt` | `35d00962342ee5ca6040d0cb3d5f0b2928983fa4f53011e15fac554f3110437e` |

Made for this repository (no upstream source):

- `two_datasets.xpt`: `SSHSV1_A.xpt` followed by `paxraw_d_short.xpt`
  without its 240-byte library header, i.e. one transport library holding
  two data sets (IMPORT must skip it). Derived from the pandas files above,
  same licence.
- `dates_v8.xpt`: a 4-row transport version 8 file written with
  `01-postgres/tools/sasconv.c` (long variable names, date, datetime and
  time formats, a label, missing values).
