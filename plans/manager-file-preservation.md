# Preserve local files during toolchain repair and modification (#20)

Linux repair deleted `notes.txt` and Wine repair deleted `bin/local.txt` in disposable fixture installations. Both installers publish a fresh tree populated only from the download, then discard the previous tree.

## Assumptions

Use the verified archive's regular file paths belonging to previously installed components as the ownership boundary, plus reserved manager metadata. Preserve unknown files and directories, including obsolete paths absent from a newer nightly. Refuse collisions with newly selected files, unsafe links, special files and read failures before publication. Keep explicit uninstall and the existing rollback, digest, ABI and marker contracts unchanged.

## Parallel work

Use same-volume hard links for local files so that writes through open handles survive replacement. If linking fails, abort before publishing. Concurrent directory changes, including editor saves by rename, require the user to pause edits during the operation.

- Linux owner: `native/installer/nifeinstall.cpp` and `tests/installation_manager_linux.py`. Merge local files into staging before exchange.
- Windows owner: `packaging/windows/manager_core.cpp` and `tests/windows_manager.py`. Apply the same rules before transaction replacement, accounting for case and reparse points.

Both owners test nested local files, repair, component removal and conflict rollback. The conductor builds `nifeinstall` and `packaging/windows/build_manager.py`, runs both fixture suites with temporary roots, and requests one integrated review.
