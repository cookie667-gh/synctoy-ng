# SyncToy NG

SyncToy NG is a C++20 synchronization project. The current CLI scans a
directory, and the core library can encode and validate paired snapshots.

## Build and test

```sh
cmake -S . -B build
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

The build requires CMake 3.25 or newer and a C++20 compiler.

## Project documentation

Update the relevant documentation alongside changes to behavior, data formats,
or work package status. Record verified platforms and outstanding checks when
closing a work package.

- Snapshot codec, binary format, validation rules, and the status of work package 2b. [Snapshot format v1](docs/snapshot-format.md)
