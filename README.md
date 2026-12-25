# Persephone

Small library for saving a state inside the executable itself for programs that want to be fully static and single executable (for portability)

> [!WARNING]  
> Persephone is in *early* stages of development. Currently works only on linux.

I made this library specifically single file executables that should be portable.
So basically if you dont want to save your state in some random ahh file in some random ahh path and want to be actually portable, so when you send ONLY the executable to someone
they still get the state. 

### Disadvantages

- You cant certify any file that uses persephone (because the signature is changing)
- Antivirus may flag the file for suspicious activity

## Usage

First, you need to compile nob.

```sh
cc nob.c -o nob
```

Now you need to build the watcher bytes.  
`-s` builds all the platform headers (you can also add `test` to be sure it works)

```sh
./nob -s
./nob test
```

That should generate headers in `watcher_bytes/`.
Then just copy `persephone.h` and the platform headers you need and include them.

In the file you want to have the implementation in define `PERSEPHONE_IMPLEMENTATION`.

See [example.c](./example.c) for usage example.

## How it works

It summons a watcher program which watches the program for exits.
The program talks to the watcher thru a socket.
Then when the program exits the watcher sees that, finds the executable of the program finds the `.persephone` section and writes the new state into it.

## References

- [nob.h](https://github.com/tsoding/nob.h)

## License

[MIT](./LICENSE)
