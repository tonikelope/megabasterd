# Backup compatibility

Keep these synthetic fixtures unchanged. Run `ctest -R desktop.profile_backup --output-on-failure` in the desktop build directory before releasing.

- settings-v1.json covers legacy preferences including the shared freeze switch.
- settings-v1.zip.b64 covers the previous settings ZIP and SmartProxy options.
- profile-v1.mb2backup.b64 covers encrypted profile version 1 with the test password `test-password`.

Keep old readers and migrations when changing formats, database schemas or password derivation. Add a new frozen fixture for each new format. Never regenerate older samples with the current writer. Check restored values as well as successful decoding. Reject corrupted input before replacing profile data.
