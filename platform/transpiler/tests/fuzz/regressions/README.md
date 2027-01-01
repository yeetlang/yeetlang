# Fuzz regressions

Every file in this directory is replayed by `tests/test_fuzz.py` before it fuzzes:

- a name ending `.yeet` is handed to `yeetc check` (the front-end section) and must be accepted
  or rejected with a Yeet diagnostic — never a Python traceback or a hang;
- any other name is fed to the decoder harness (`../decoder_harness.yeet`) under ASan + UBSan.

When the fuzzer finds a crash it keeps the input and prints its path. Once the bug is fixed,
copy that file here (name it after the finding) so the exact input is replayed forever.
